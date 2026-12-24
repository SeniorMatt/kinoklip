// SPDX-License-Identifier: GPL-3.0-or-later
// FcpxmlImport — FCPXML 1.9 to 1.14 as written by Final Cut Pro and DaVinci Resolve (spec 346).
// The element model follows Apple's published FCPXML reference; lanes and offsets were checked
// against OpenTimelineIO's fcpx_xml adapter (Apache-2.0).
//
// Every story element sits at "offset" in its parent's local time and shows its own local time
// from "start"; connected items ("lane") and nested storylines follow from that alone.
// Positions of Transform are percent of the frame height, y upwards, rotation anticlockwise.
#include "core/AudioTransitions.h"
#include "core/EffectRegistry.h"
#include "core/ParamKeys.h"
#include "export/ImportTransitions.h"
#include "export/TimelineBuilder.h"
#include "export/TimelineFile.h"

#include <QColor>
#include <QCoreApplication>
#include <QHash>
#include <QSet>
#include <QXmlStreamReader>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

namespace kk::timelinefile {

namespace {

constexpr double kFar = 1e15;
constexpr int kMaxDepth = 64; ///< compound clips inside compound clips
constexpr int kMaxPlacements = 200000; ///< a compound used over and over is not a timeline

QString said(const char* text)
{
    return QCoreApplication::translate("kk::TimelineFile", text);
}

struct Node
{
    QString tag;
    QHash<QString, QString> attrs;
    QString text;
    std::vector<std::unique_ptr<Node>> children;

    QString attr(const char* name) const { return attrs.value(QLatin1String(name)); }
    bool has(const char* name) const { return attrs.contains(QLatin1String(name)); }
    const Node* child(const char* name) const
    {
        for (const auto& c : children) {
            if (c->tag == QLatin1String(name))
                return c.get();
        }
        return nullptr;
    }
};

/// "1001/30000s", "5s" -> seconds.
double seconds(const QString& text, double fallback = 0.0)
{
    QString t = text.trimmed();
    if (t.endsWith(QLatin1Char('s')))
        t.chop(1);
    const int slash = int(t.indexOf(QLatin1Char('/')));
    bool ok = false, okDen = true;
    double v = (slash < 0 ? t : t.left(slash)).toDouble(&ok);
    if (slash >= 0) {
        const double den = t.mid(slash + 1).toDouble(&okDen);
        okDen = okDen && den != 0.0;
        if (okDen)
            v /= den;
    }
    return ok && okDen && std::isfinite(v) ? v : fallback;
}

/// Numbers of a value such as "12.5 -3" or "-6dB".
std::vector<double> numbers(const QString& text)
{
    std::vector<double> out;
    const QStringList parts = text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (QString part : parts) {
        if (part.endsWith(QLatin1String("dB"), Qt::CaseInsensitive))
            part.chop(2);
        bool ok = false;
        const double v = part.toDouble(&ok);
        if (ok && std::isfinite(v))
            out.push_back(v);
    }
    return out;
}

struct Format_
{
    double frameRate = 0.0;
    int width = 0;
    int height = 0;
};

struct Asset
{
    QString path;
    QString name;
    double start = 0.0;
    double duration = 0.0;
    bool hasVideo = true;
    bool hasAudio = false;
    Format_ format;
};

/// Where the children of a container sit.
struct Context
{
    double base = 0.0; ///< absolute seconds = base + offset
    double lo = -kFar, hi = kFar; ///< window of the container's own content
    int lane = 0;
    int depth = 0;
    const Node* owner = nullptr; ///< a <clip> whose adjustments act on its video / audio
    double ownerStart = 0.0; ///< owner's local time at absolute ownerAbs
    double ownerAbs = 0.0;
    int srcEnable = 0; ///< 0 all, 1 video only, 2 audio only
};

/// One story element's place.
struct Span
{
    double abs = 0.0; ///< absolute time of its untrimmed head
    double lo = 0.0, hi = 0.0; ///< visible part
    double start = 0.0; ///< local time at abs
    [[nodiscard]] double localHead() const { return start + (lo - abs); }
};

struct Transition
{
    int lane;
    double from, to;
    QString name;
    QVariantMap settings; ///< from its <param> elements
};

class FcpxmlReader
{
public:
    FcpxmlReader(const otio::ImportOptions& options, otio::TimelineImport& result)
        : m_options(options)
        , m_result(result)
        , m_builder(options, result)
    { }

    bool run(const Node& root)
    {
        readResources(root);
        std::vector<std::pair<const Node*, QString>> sequences;
        findSequences(root, QString(), sequences);
        if (sequences.empty()) {
            m_result.error = said("The file holds no timeline (no FCPXML sequence).");
            return false;
        }
        const Node& sequence = *sequences.front().first;
        const Format_ format = m_formats.value(sequence.attr("format"));
        if (format.frameRate > 0.0)
            m_builder.fps = otio::rateToRational(format.frameRate);
        m_width = format.width > 0 ? format.width : m_options.width;
        m_height = format.height > 0 ? format.height : m_options.height;
        const double tcStart = seconds(sequence.attr("tcStart"));
        if (const Node* spine = sequence.child("spine")) {
            // Spine offsets count from tcStart; some writers count them from zero.
            double first = kFar;
            for (const auto& c : spine->children) {
                if (c->has("offset"))
                    first = std::min(first, seconds(c->attr("offset")));
            }
            Context context;
            context.base = first >= tcStart - 1e-6 && first < kFar ? -tcStart : 0.0;
            walkChildren(*spine, context);
        }
        applyTransitions();
        for (PlacedItem& item : m_items)
            m_builder.addItem(std::move(item));
        if (sequences.size() > 1)
            m_builder.skip(said("%1 more timelines").arg(sequences.size() - 1));
        const bool ok = m_builder.finish(sequences.front().second, m_width, m_height,
            m_builder.frames(tcStart));
        return ok;
    }

private:
    // ---- Resources ----

    void readResources(const Node& root)
    {
        const Node* resources = root.child("resources");
        if (!resources)
            return;
        for (const auto& r : resources->children) {
            if (r->tag == QLatin1String("format")) {
                Format_ f;
                const double frame = seconds(r->attr("frameDuration"));
                f.frameRate = frame > 0.0 ? 1.0 / frame : 0.0;
                f.width = r->attr("width").toInt();
                f.height = r->attr("height").toInt();
                m_formats.insert(r->attr("id"), f);
            }
        }
        for (const auto& r : resources->children) {
            const QString id = r->attr("id");
            if (r->tag == QLatin1String("asset")) {
                Asset a;
                QString src = r->attr("src"); // 1.9 and older
                for (const auto& c : r->children) {
                    if (c->tag == QLatin1String("media-rep")
                        && (src.isEmpty() || c->attr("kind") == QLatin1String("original-media")))
                        src = c->attr("src");
                }
                a.path = localMediaPath(src, m_options.baseDir);
                a.name = r->attr("name");
                a.start = seconds(r->attr("start"));
                a.duration = seconds(r->attr("duration"));
                a.hasVideo = r->attr("hasVideo") == QLatin1String("1");
                a.hasAudio = r->attr("hasAudio") == QLatin1String("1");
                if (!a.hasVideo && !a.hasAudio)
                    a.hasVideo = true;
                a.format = m_formats.value(r->attr("format"));
                m_assets.insert(id, a);
            } else if (r->tag == QLatin1String("media")) {
                m_media.insert(id, r.get());
            } else if (r->tag == QLatin1String("effect")) {
                m_effects.insert(id, r->attr("name"));
            }
        }
    }

    /// Every <sequence> of a project (or a bare one), with the project's name.
    void findSequences(const Node& node, const QString& name,
        std::vector<std::pair<const Node*, QString>>& out) const
    {
        for (const auto& c : node.children) {
            if (c->tag == QLatin1String("sequence"))
                out.push_back({c.get(), name});
            else if (c->tag == QLatin1String("library") || c->tag == QLatin1String("event")
                || c->tag == QLatin1String("project"))
                findSequences(*c, c->attr("name"), out);
        }
    }

    // ---- Story elements ----

    static bool isStory(const QString& tag)
    {
        static const QSet<QString> tags {QStringLiteral("asset-clip"), QStringLiteral("clip"),
            QStringLiteral("video"), QStringLiteral("audio"), QStringLiteral("gap"),
            QStringLiteral("title"), QStringLiteral("ref-clip"), QStringLiteral("mc-clip"),
            QStringLiteral("sync-clip"), QStringLiteral("audition"), QStringLiteral("spine"),
            QStringLiteral("transition")};
        return tags.contains(tag);
    }

    void walkChildren(const Node& node, const Context& context)
    {
        for (const auto& c : node.children) {
            if (isStory(c->tag))
                walk(*c, context);
        }
    }

    Span spanOf(const Node& e, const Context& context, double defaultStart) const
    {
        Span s;
        s.abs = context.base + seconds(e.attr("offset"));
        s.start = seconds(e.attr("start"), defaultStart);
        const double duration = seconds(e.attr("duration"));
        // Connected items stick out of their parent; its own content is cut at its edges.
        const bool connected = e.attr("lane").toInt() != 0 && e.tag != QLatin1String("video")
            && e.tag != QLatin1String("audio");
        s.lo = connected ? s.abs : std::max(s.abs, context.lo);
        s.hi = connected ? s.abs + duration : std::min(s.abs + duration, context.hi);
        return s;
    }

    void walk(const Node& e, const Context& context)
    {
        if (context.depth > kMaxDepth || m_items.size() > size_t(kMaxPlacements))
            return;
        const int lane = context.lane + e.attr("lane").toInt();
        if (e.tag == QLatin1String("spine")) {
            Context inner = context;
            inner.base = context.base + seconds(e.attr("offset"));
            inner.lane = lane;
            walkChildren(e, inner);
        } else if (e.tag == QLatin1String("transition")) {
            const double from = context.base + seconds(e.attr("offset"));
            QVariantMap settings;
            transitionParams(e, &settings, 0);
            m_transitions.push_back({context.lane, from, from + seconds(e.attr("duration")),
                e.attr("name"), settings});
        } else if (e.tag == QLatin1String("audition")) {
            for (const auto& c : e.children) {
                if (isStory(c->tag)) {
                    if (e.children.size() > 1)
                        m_builder.skip(said("alternative takes of an audition"));
                    walk(*c, context);
                    break;
                }
            }
        } else if (e.tag == QLatin1String("gap")) {
            const Span s = spanOf(e, context, 0.0);
            gapMarkers(e, s);
            noteOthers(e);
            walkChildren(e, inside(e, context, s, lane));
        } else if (e.tag == QLatin1String("clip") || e.tag == QLatin1String("sync-clip")) {
            const Span s = spanOf(e, context, 0.0);
            Context inner = inside(e, context, s, lane);
            inner.owner = &e;
            inner.ownerAbs = s.abs;
            inner.ownerStart = s.start;
            inner.lo = s.lo;
            inner.hi = s.hi;
            noteOthers(e);
            walkChildren(e, inner);
        } else if (e.tag == QLatin1String("asset-clip") || e.tag == QLatin1String("video")
            || e.tag == QLatin1String("audio")) {
            const auto asset = m_assets.constFind(e.attr("ref"));
            if (asset == m_assets.constEnd()) {
                const QString effect = m_effects.value(e.attr("ref"), e.attr("name"));
                m_builder.skip(said("generator \"%1\"").arg(effect));
                walkChildren(e, inside(e, context, spanOf(e, context, 0.0), lane));
                return;
            }
            const Span s = spanOf(e, context, asset->start);
            noteOthers(e);
            mediaClip(e, *asset, context, s, lane);
            Context inner = inside(e, context, s, lane);
            inner.owner = nullptr;
            walkChildren(e, inner);
        } else if (e.tag == QLatin1String("title")) {
            const Span s = spanOf(e, context, 0.0);
            noteOthers(e);
            titleClip(e, s, lane);
            walkChildren(e, inside(e, context, s, lane));
        } else if (e.tag == QLatin1String("ref-clip")) {
            compound(e, context, lane);
        } else if (e.tag == QLatin1String("mc-clip")) {
            multicam(e, context, lane);
        }
    }

    /// The context of the items inside @p e.
    static Context inside(const Node& e, const Context& context, const Span& s, int lane)
    {
        Context inner = context;
        inner.base = s.abs - s.start;
        inner.lo = -kFar;
        inner.hi = kFar;
        inner.lane = lane;
        const QString enable = e.attr("srcEnable");
        if (enable == QLatin1String("video"))
            inner.srcEnable = 1;
        else if (enable == QLatin1String("audio"))
            inner.srcEnable = 2;
        return inner;
    }

    void compound(const Node& e, const Context& context, int lane)
    {
        const Node* media = m_media.value(e.attr("ref"));
        const Node* sequence = media ? media->child("sequence") : nullptr;
        const Node* spine = sequence ? sequence->child("spine") : nullptr;
        if (!spine) {
            m_builder.skip(said("compound clip without its content"));
            return;
        }
        const Span s = spanOf(e, context, 0.0);
        m_builder.skip(said("compound clips (their clips were put into the timeline)"));
        for (const auto& c : e.children) {
            if (c->tag.startsWith(QLatin1String("adjust-"))
                || c->tag.startsWith(QLatin1String("filter-")) || c->tag == QLatin1String("timeMap"))
                m_builder.skip(said("settings of a compound clip as a whole"));
        }
        Context inner = inside(e, context, s, lane);
        inner.lo = s.lo;
        inner.hi = s.hi;
        inner.depth = context.depth + 1;
        inner.owner = nullptr;
        walkChildren(*spine, inner);
        walkChildren(e, inside(e, context, s, lane)); // connected to the compound clip
    }

    void multicam(const Node& e, const Context& context, int lane)
    {
        const Node* media = m_media.value(e.attr("ref"));
        const Node* cams = media ? media->child("multicam") : nullptr;
        if (!cams) {
            m_builder.skip(said("multicam clip without its angles"));
            return;
        }
        const Span s = spanOf(e, context, 0.0);
        m_builder.skip(said("multicam clips (the chosen angles were put into the timeline)"));
        for (const auto& source : e.children) {
            if (source->tag != QLatin1String("mc-source"))
                continue;
            for (const auto& angle : cams->children) {
                if (angle->attr("angleID") != source->attr("angleID"))
                    continue;
                Context inner = inside(e, context, s, lane);
                inner.lo = s.lo;
                inner.hi = s.hi;
                inner.depth = context.depth + 1;
                inner.owner = nullptr;
                const QString enable = source->attr("srcEnable");
                if (enable == QLatin1String("none"))
                    continue;
                inner.srcEnable = enable == QLatin1String("video") ? 1
                    : enable == QLatin1String("audio")            ? 2
                                                                  : 0;
                walkChildren(*angle, inner);
            }
        }
        walkChildren(e, inside(e, context, s, lane));
    }

    /// Reports what a story element holds that nothing here reads.
    void noteOthers(const Node& e)
    {
        static const QSet<QString> read {QStringLiteral("adjust-transform"),
            QStringLiteral("adjust-crop"), QStringLiteral("adjust-blend"),
            QStringLiteral("adjust-volume"), QStringLiteral("adjust-conform"),
            QStringLiteral("timeMap"), QStringLiteral("marker"), QStringLiteral("chapter-marker"),
            QStringLiteral("text"), QStringLiteral("text-style-def"), QStringLiteral("mc-source")};
        for (const auto& c : e.children) {
            const QString& tag = c->tag;
            if (isStory(tag) || read.contains(tag))
                continue;
            if (tag.startsWith(QLatin1String("filter-"))) {
                m_builder.skip(said("effect \"%1\"")
                                   .arg(m_effects.value(c->attr("ref"), c->attr("name"))));
            } else if (tag == QLatin1String("audio-channel-source")
                || tag == QLatin1String("audio-role-source")) {
                if (!c->children.empty())
                    m_builder.skip(said("per-channel audio settings"));
            } else if (tag != QLatin1String("note") || !c->text.trimmed().isEmpty()) {
                m_builder.skip(said("\"%1\" information").arg(tag));
            }
        }
        if (const Node* conform = e.child("adjust-conform")) {
            const QString type = conform->attr("type");
            if (!type.isEmpty() && type != QLatin1String("fit"))
                m_builder.skip(said("spatial conform \"%1\" (imported as fit)").arg(type));
        }
    }

    static Marker markerOf(const Node& m, int64_t frame, int64_t duration)
    {
        Marker marker;
        marker.frame = frame;
        marker.duration = std::max<int64_t>(1, duration);
        marker.name = m.attr("value");
        marker.note = m.attr("note");
        if (m.has("completed"))
            marker.color = m.attr("completed") == QLatin1String("1") ? QColor(0x4c, 0xb8, 0x4c)
                                                                     : QColor(0xe0, 0x4a, 0x4a);
        return marker;
    }

    void gapMarkers(const Node& gap, const Span& s)
    {
        for (const auto& m : gap.children) {
            if (m->tag != QLatin1String("marker") && m->tag != QLatin1String("chapter-marker"))
                continue;
            m_builder.addMarker(
                markerOf(*m, m_builder.frames(s.abs + seconds(m->attr("start")) - s.start),
                    m_builder.frames(seconds(m->attr("duration")))));
        }
    }

    void clipMarkers(const Node& e, ClipData& clip, double localHead)
    {
        for (const auto& m : e.children) {
            if (m->tag != QLatin1String("marker") && m->tag != QLatin1String("chapter-marker"))
                continue;
            const int64_t frame = m_builder.frames(seconds(m->attr("start")) - localHead);
            if (frame < 0 || frame >= clip.duration) {
                m_builder.skip(said("marker outside the used part of its clip"));
                continue;
            }
            clip.markers.push_back(
                markerOf(*m, frame, m_builder.frames(seconds(m->attr("duration")))));
        }
        std::sort(clip.markers.begin(), clip.markers.end(),
            [](const Marker& a, const Marker& b) { return a.frame < b.frame; });
    }

    /// Timeline frames of the visible part of @p s.
    bool place(const Span& s, ClipData& clip) const
    {
        clip.start = m_builder.frames(s.lo);
        clip.duration = m_builder.frames(s.hi) - clip.start;
        return clip.duration >= 1 && clip.start >= 0;
    }

    void mediaClip(const Node& e, const Asset& asset, const Context& context, const Span& s,
        int lane)
    {
        if (s.hi - s.lo <= 1e-9)
            return;
        ClipData clip;
        if (!place(s, clip)) {
            m_builder.skip(said("clip shorter than one frame or before the start"));
            return;
        }
        clip.name = e.attr("name").isEmpty() ? asset.name : e.attr("name");
        clip.enabled = e.attr("enabled") != QLatin1String("0");
        // The settings and markers may sit on the <clip> around a <video> / <audio>.
        const bool component = context.owner
            && (e.tag == QLatin1String("video") || e.tag == QLatin1String("audio"));
        const Node& settings = component ? *context.owner : e;
        const double headOwner
            = component ? context.ownerStart + (s.lo - context.ownerAbs) : s.localHead();
        if (component) {
            clip.enabled = clip.enabled && settings.attr("enabled") != QLatin1String("0");
            if (!settings.attr("name").isEmpty())
                clip.name = settings.attr("name");
        }
        clipMarkers(settings, clip, headOwner);

        // ---- Source position and speed ----
        double sourceHead = s.localHead() - asset.start;
        double used = sourceHead + (s.hi - s.lo);
        if (const Node* map = (component ? *context.owner : e).child("timeMap")) {
            used = retime(*map, clip, asset, component ? headOwner : s.localHead(), s.hi - s.lo,
                &sourceHead);
        }
        if (sourceHead < -1e-6)
            m_builder.skip(said("clip that starts before its media"));
        clip.sourceInUs = std::max<int64_t>(0, int64_t(std::llround(sourceHead * 1e6)));

        const QString key = asset.path.isEmpty() ? QStringLiteral("name:") + asset.name
                                                 : QStringLiteral("file:") + asset.path;
        otio::MediaRef ref;
        ref.path = asset.path;
        ref.name = asset.name.isEmpty() ? clip.name : asset.name;
        ref.durationUs = int64_t(std::llround(std::max(asset.duration, used) * 1e6));
        ref.frameRate = asset.format.frameRate > 0.0
            ? otio::rateToRational(asset.format.frameRate)
            : m_builder.fps;
        clip.mediaId = key;

        QString enable = e.attr("srcEnable");
        if (e.tag == QLatin1String("video"))
            enable = QStringLiteral("video");
        else if (e.tag == QLatin1String("audio"))
            enable = QStringLiteral("audio");
        const bool video = asset.hasVideo && enable != QLatin1String("audio")
            && context.srcEnable != 2;
        const bool audio = asset.hasAudio && enable != QLatin1String("video")
            && context.srcEnable != 1;
        const quint64 link = video && audio ? ++m_links : 0;
        if (video) {
            PlacedItem item {TrackType::Video, lane, clip, link, {}, {}};
            picture(settings, item.clip, headOwner,
                asset.format.height > 0 ? asset.format.height : m_height);
            m_builder.addMedia(key, ref, TrackType::Video);
            m_items.push_back(std::move(item));
        }
        if (audio) {
            PlacedItem item {TrackType::Audio, lane, clip, link, {}, {}};
            item.clip.markers = video ? QVector<Marker> {} : clip.markers;
            volume(settings, item.clip, headOwner);
            m_builder.addMedia(key, ref, TrackType::Audio);
            m_items.push_back(std::move(item));
        }
    }

    // ---- Speed ----

    /// Applies a <timeMap> (time = the clip's local time, value = media time) to @p clip and
    /// returns the furthest source second used.
    double retime(const Node& map, ClipData& clip, const Asset& asset, double localHead,
        double length, double* sourceHead)
    {
        std::vector<std::pair<double, double>> points;
        bool smooth = false;
        for (const auto& p : map.children) {
            if (p->tag != QLatin1String("timept"))
                continue;
            points.push_back({seconds(p->attr("time")), seconds(p->attr("value"))});
            smooth = smooth || p->attr("interp").startsWith(QLatin1String("smooth"));
        }
        std::sort(points.begin(), points.end());
        if (points.size() < 2)
            return *sourceHead + length;
        double lowest = points.front().second;
        for (const auto& p : points)
            lowest = std::min(lowest, p.second);
        if (lowest >= asset.start - 1e-6) {
            for (auto& p : points)
                p.second -= asset.start;
        }
        const auto at = [&points](double t) {
            size_t i = 1;
            while (i + 1 < points.size() && points[i].first < t)
                ++i;
            const auto& [t0, v0] = points[i - 1];
            const auto& [t1, v1] = points[i];
            return t1 - t0 < 1e-9 ? v0 : v0 + (v1 - v0) * (t - t0) / (t1 - t0);
        };
        *sourceHead = at(localHead);
        const double fps = m_builder.fps.toDouble();
        std::vector<double> times {localHead};
        for (const auto& p : points) {
            if (p.first > localHead + 0.5 / fps && p.first < localHead + length - 0.5 / fps)
                times.push_back(p.first);
        }
        times.push_back(localHead + length);
        double furthest = 0.0;
        for (double t : times)
            furthest = std::max(furthest, at(t));
        if (times.size() == 2) {
            clip.speed = (at(times[1]) - at(times[0])) / length;
            if (std::abs(clip.speed - 1.0) < 1e-6)
                clip.speed = 1.0;
        } else {
            AnimatedValue& curve = clip.retime.animated(keys::RetimeFrame, 0.0);
            for (double t : times)
                curve.setKey(m_builder.frames(t - localHead), at(t) * fps, Interp::Linear);
            if (smooth)
                m_builder.skip(said("smooth speed ramps (imported with straight segments)"));
        }
        return furthest;
    }

    // ---- Transform, crop, opacity, volume ----

    static Interp interpOf(const Node& key)
    {
        const QString interp = key.attr("interp");
        if (interp == QLatin1String("ease"))
            return Interp::EaseInOut;
        if (interp == QLatin1String("easeIn"))
            return Interp::EaseIn;
        if (interp == QLatin1String("easeOut"))
            return Interp::EaseOut;
        return Interp::Linear;
    }

    static const Node* param(const Node& of, const char* name)
    {
        for (const auto& c : of.children) {
            if (c->tag == QLatin1String("param")
                && c->attr("name").compare(QLatin1String(name), Qt::CaseInsensitive) == 0)
                return c.get();
        }
        return nullptr;
    }

    /// One parameter of an adjust-* element: its constant (attribute @p name, part @p index),
    /// or the keyframes of its <param>, converted by @p scale.
    void animate(ParamSet& set, const QString& key, const Node& adjust, const char* name,
        size_t index, double scale, double fallback, double localHead)
    {
        const std::vector<double> constant = numbers(adjust.attr(name));
        const Node* p = param(adjust, name);
        const Node* animation = p ? p->child("keyframeAnimation") : nullptr;
        double value = fallback;
        if (index < constant.size())
            value = constant[index] * scale;
        else if (p && p->has("value")) {
            const std::vector<double> v = numbers(p->attr("value"));
            if (!v.empty())
                value = v[std::min(index, v.size() - 1)] * scale;
        }
        if (animation) {
            AnimatedValue& target = set.animated(key, value);
            for (const auto& k : animation->children) {
                if (k->tag != QLatin1String("keyframe"))
                    continue;
                const std::vector<double> v = numbers(k->attr("value"));
                if (!v.empty())
                    target.setKey(m_builder.frames(seconds(k->attr("time")) - localHead),
                        v[std::min(index, v.size() - 1)] * scale, interpOf(*k));
            }
        } else if (std::abs(value - fallback) > 1e-9) {
            set.setBase(key, value);
        }
    }

    void picture(const Node& e, ClipData& clip, double localHead, int sourceHeight)
    {
        const double unit = m_height / 100.0;
        if (const Node* t = e.child("adjust-transform"); t && t->attr("enabled") != "0") {
            ParamSet& set = clip.transform;
            animate(set, keys::PosX, *t, "position", 0, unit, 0.0, localHead);
            animate(set, keys::PosY, *t, "position", 1, -unit, 0.0, localHead);
            animate(set, keys::AnchorX, *t, "anchor", 0, unit, 0.0, localHead);
            animate(set, keys::AnchorY, *t, "anchor", 1, -unit, 0.0, localHead);
            animate(set, keys::Rotation, *t, "rotation", 0, -1.0, 0.0, localHead);
            const std::vector<double> scale = numbers(t->attr("scale"));
            const double signX = !scale.empty() && scale[0] < 0 ? -1.0 : 1.0;
            const double signY = scale.size() > 1 && scale[1] < 0 ? -1.0 : 1.0;
            animate(set, keys::ZoomX, *t, "scale", 0, signX, 1.0, localHead);
            animate(set, keys::ZoomY, *t, "scale", 1, signY, 1.0, localHead);
            if (signX < 0)
                set.setStatic(keys::FlipH, true);
            if (signY < 0)
                set.setStatic(keys::FlipV, true);
            if (scale.size() > 1 && std::abs(scale[0] - scale[1]) > 1e-6)
                set.setStatic(keys::ZoomLinked, false);
        }
        if (const Node* c = e.child("adjust-crop"); c && c->attr("enabled") != "0") {
            const QString mode = c->attr("mode");
            const Node* rect = c->child(mode == QLatin1String("trim") ? "trim-rect" : "crop-rect");
            if (mode == QLatin1String("pan")) {
                m_builder.skip(said("pan crop (Ken Burns)"));
            } else if (rect) {
                const double px = sourceHeight / 100.0;
                animate(clip.transform, keys::CropL, *rect, "left", 0, px, 0.0, localHead);
                animate(clip.transform, keys::CropR, *rect, "right", 0, px, 0.0, localHead);
                animate(clip.transform, keys::CropT, *rect, "top", 0, px, 0.0, localHead);
                animate(clip.transform, keys::CropB, *rect, "bottom", 0, px, 0.0, localHead);
            }
        }
        if (const Node* b = e.child("adjust-blend")) {
            animate(clip.transform, keys::Opacity, *b, "amount", 0, 100.0, 100.0, localHead);
            const QString mode = b->attr("mode");
            if (!mode.isEmpty() && mode != QLatin1String("0"))
                m_builder.skip(said("blend modes"));
        }
    }

    void volume(const Node& e, ClipData& clip, double localHead)
    {
        const Node* v = e.child("adjust-volume");
        if (!v)
            return;
        animate(clip.audio, keys::VolumeDb, *v, "amount", 0, 1.0, 0.0, localHead);
        if (const Node* p = param(*v, "amount")) {
            if (const Node* in = p->child("fadeIn"))
                clip.fadeInFrames = std::clamp<int64_t>(
                    m_builder.frames(seconds(in->attr("duration"))), 0, clip.duration);
            if (const Node* out = p->child("fadeOut"))
                clip.fadeOutFrames = std::clamp<int64_t>(
                    m_builder.frames(seconds(out->attr("duration"))), 0, clip.duration);
        }
    }

    // ---- Titles ----

    void titleClip(const Node& e, const Span& s, int lane)
    {
        if (s.hi - s.lo <= 1e-9)
            return;
        ClipData clip;
        clip.kind = ClipKind::Title;
        if (!place(s, clip)) {
            m_builder.skip(said("clip shorter than one frame or before the start"));
            return;
        }
        clip.name = e.attr("name");
        clip.enabled = e.attr("enabled") != QLatin1String("0");
        QHash<QString, const Node*> styles;
        for (const auto& d : e.children) {
            if (d->tag == QLatin1String("text-style-def"))
                styles.insert(d->attr("id"), d->child("text-style"));
        }
        QStringList lines;
        const Node* style = nullptr;
        for (const auto& t : e.children) {
            if (t->tag != QLatin1String("text"))
                continue;
            QString line;
            for (const auto& run : t->children) {
                line += run->text;
                const Node* runStyle = styles.value(run->attr("ref"));
                if (!style)
                    style = runStyle;
                else if (runStyle && runStyle != style)
                    m_builder.skip(said("mixed text styles in a title (the first one is used)"));
            }
            lines << (line.isEmpty() ? t->text.trimmed() : line);
        }
        clip.title.setStatic(keys::Text, lines.join(QLatin1Char('\n')));
        if (style) {
            if (style->has("font"))
                clip.title.setStatic(keys::Font, style->attr("font"));
            const double size = style->attr("fontSize").toDouble();
            if (size > 0.0)
                clip.title.setBase(keys::Size, size * m_height / 1080.0);
            const std::vector<double> rgb = numbers(style->attr("fontColor"));
            if (rgb.size() >= 3) {
                const auto unit = [](double v) { return float(std::clamp(v, 0.0, 1.0)); };
                clip.title.setStatic(keys::Color,
                    QColor::fromRgbF(unit(rgb[0]), unit(rgb[1]), unit(rgb[2]),
                        rgb.size() > 3 ? unit(rgb[3]) : 1.0f));
            }
            if (style->attr("bold") == QLatin1String("1"))
                clip.title.setStatic(keys::Bold, true);
            if (style->attr("italic") == QLatin1String("1"))
                clip.title.setStatic(keys::Italic, true);
            const QString align = style->attr("alignment");
            if (align == QLatin1String("left") || align == QLatin1String("right"))
                clip.title.setStatic(keys::Align, align);
        }
        m_builder.skip(said("title templates (imported as plain text titles)"));
        clipMarkers(e, clip, s.localHead());
        PlacedItem item {TrackType::Video, lane, clip, 0, {}, {}};
        picture(e, item.clip, s.localHead(), m_height);
        m_items.push_back(std::move(item));
    }

    // ---- Transitions ----

    /// The settings a transition writes as <param name="..." value="..."> below it (in its
    /// video filter), under Kinoklip's parameter keys.
    static void transitionParams(const Node& node, QVariantMap* out, int depth)
    {
        static const QHash<QString, QString> keys {{QStringLiteral("direction"),
                                                       QStringLiteral("direction")},
            {QStringLiteral("border"), QStringLiteral("border")},
            {QStringLiteral("borderwidth"), QStringLiteral("border")},
            {QStringLiteral("softness"), QStringLiteral("softness")},
            {QStringLiteral("edgesoftness"), QStringLiteral("softness")},
            {QStringLiteral("feather"), QStringLiteral("feather")},
            {QStringLiteral("angle"), QStringLiteral("angle")},
            {QStringLiteral("reverse"), QStringLiteral("reverse")}};
        for (const auto& c : node.children) {
            if (c->tag == QLatin1String("filter-audio") || depth > 8)
                continue;
            if (c->tag == QLatin1String("param") && c->has("value")) {
                const QString key
                    = keys.value(c->attr("name").toLower().remove(QLatin1Char(' ')));
                if (!key.isEmpty())
                    out->insert(key, c->attr("value"));
            }
            transitionParams(*c, out, depth + 1);
        }
    }

    void applyTransitions()
    {
        for (const Transition& t : m_transitions) {
            const int64_t from = m_builder.frames(t.from);
            const int64_t to = m_builder.frames(t.to);
            if (to - from < 1)
                continue;
            QString video = QStringLiteral("cross_dissolve");
            QVariantMap settings;
            if (const auto known = transitionByName(t.name)) {
                video = known->type;
                settings = known->settings;
            } else if (t.name.contains(QLatin1String("dip"), Qt::CaseInsensitive)
                || t.name.contains(QLatin1String("fade to"), Qt::CaseInsensitive)) {
                video = QStringLiteral("dip_to_color");
            } else if (!t.name.isEmpty()
                && !t.name.contains(QLatin1String("dissolve"), Qt::CaseInsensitive)) {
                m_builder.skip(
                    said("transition \"%1\" (imported as a cross dissolve)").arg(t.name));
            }
            settings.insert(t.settings); // what the file says wins over what the name says
            bool used = false;
            for (const TrackType type : {TrackType::Video, TrackType::Audio}) {
                // The clip that starts inside the transition, else the one that ends in it.
                PlacedItem* in = nullptr;
                PlacedItem* out = nullptr;
                for (PlacedItem& item : m_items) {
                    if (item.type != type || item.lane != t.lane)
                        continue;
                    if (item.clip.start >= from && item.clip.start <= to)
                        in = &item;
                    else if (item.clip.end() >= from && item.clip.end() <= to)
                        out = &item;
                }
                PlacedItem* target = in ? in : out;
                if (!target)
                    continue;
                TransitionData data = EffectRegistry::instance().createTransition(
                    type == TrackType::Audio ? audiotransitions::defaultId() : video, to - from);
                if (type == TrackType::Video)
                    applyTransitionSettings(data, settings);
                const int64_t cut = in ? in->clip.start : out->clip.end();
                data.alignment = cut <= from ? TransitionAlignment::StartOnCut
                    : cut >= to            ? TransitionAlignment::EndOnCut
                                           : TransitionAlignment::Centre;
                (in ? target->in : target->out) = data;
                used = true;
            }
            if (!used)
                m_builder.skip(said("transition that does not fit between its clips"));
        }
    }

    const otio::ImportOptions& m_options;
    otio::TimelineImport& m_result;
    TimelineBuilder m_builder;
    QHash<QString, Format_> m_formats;
    QHash<QString, Asset> m_assets;
    QHash<QString, const Node*> m_media;
    QHash<QString, QString> m_effects;
    std::vector<PlacedItem> m_items;
    std::vector<Transition> m_transitions;
    quint64 m_links = 0;
    int m_width = 1920;
    int m_height = 1080;
};

/// The XML as a tree; false with @p error set.
bool readTree(const QByteArray& xml, Node& root, QString* error)
{
    QXmlStreamReader reader(xml);
    std::vector<Node*> stack {&root};
    while (!reader.atEnd()) {
        switch (reader.readNext()) {
        case QXmlStreamReader::StartElement: {
            if (stack.size() > 200) {
                *error = QStringLiteral("nested too deeply");
                return false;
            }
            auto node = std::make_unique<Node>();
            node->tag = reader.name().toString();
            for (const QXmlStreamAttribute& a : reader.attributes())
                node->attrs.insert(a.name().toString(), a.value().toString());
            Node* raw = node.get();
            stack.back()->children.push_back(std::move(node));
            stack.push_back(raw);
            break;
        }
        case QXmlStreamReader::EndElement:
            stack.pop_back();
            break;
        case QXmlStreamReader::Characters:
            if (!reader.isWhitespace()
                || stack.back()->tag == QLatin1String("text-style"))
                stack.back()->text += reader.text();
            break;
        default:
            break;
        }
    }
    if (reader.hasError()) {
        *error = QStringLiteral("%1 (line %2)").arg(reader.errorString()).arg(reader.lineNumber());
        return false;
    }
    return true;
}

} // namespace

otio::TimelineImport readFcpxml(const QByteArray& xml, const otio::ImportOptions& options)
{
    otio::TimelineImport result;
    Node document;
    QString error;
    if (!readTree(xml, document, &error)) {
        result.error = said("Not an XML file: %1").arg(error);
        return result;
    }
    const Node* root = document.child("fcpxml");
    if (!root) {
        // FCP7's XML (<xmeml>) is another format.
        result.error = said("This is not an FCPXML file. Export FCPXML (1.9 or newer) or "
                          "OpenTimelineIO from the other editor.");
        return result;
    }
    FcpxmlReader reader(options, result);
    result.ok = reader.run(*root);
    return result;
}

} // namespace kk::timelinefile
