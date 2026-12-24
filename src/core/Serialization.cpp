// SPDX-License-Identifier: GPL-3.0-or-later
// JSON encoding of timelines, clips, parameter sets and the media pool.
#include "core/Serialization.h"

#include "core/ClipColors.h"
#include "core/EditOps.h"
#include "core/FileParams.h"
#include "core/Logging.h"
#include "core/MixerJson.h"
#include "core/Retime.h"
#include "core/SmartBins.h"
#include "core/ViewerGuides.h"
#include "media/MediaSource.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <optional>

namespace kk::serialization {

namespace {

// ---- Load-time limits ----
// A damaged or hand-edited file must not drive the renderer into absurd allocations or
// integer overflow (frames -> microseconds -> samples multiply by up to 48000), so loading
// rejects values far outside anything an edit can produce.
constexpr int kMaxDimension = 16384; ///< px; largest texture size GL 3.3 hardware supports
constexpr double kMinFps = 1.0;
constexpr double kMaxFps = 1000.0;
constexpr int64_t kMaxFrames = int64_t(1) << 32; ///< ~4.5 years at 30 fps
constexpr int64_t kMaxSourceUs = int64_t(1) << 50; ///< ~35 years
constexpr double kMaxSpeed = 1.0e6; ///< fit-to-fill of hours into a frame stays below this

/// Why @p c is unusable, or empty.
QString clipLimitError(const ClipData& c)
{
    if (c.start < -kMaxFrames || c.start > kMaxFrames || c.duration > kMaxFrames)
        return QStringLiteral("clip %1 position out of range").arg(c.id);
    if (!std::isfinite(c.speed) || std::abs(c.speed) > kMaxSpeed)
        return QStringLiteral("clip %1 speed out of range").arg(c.id);
    if (c.sourceInUs > kMaxSourceUs || c.sourceDurationUs < 0 || c.sourceDurationUs > kMaxSourceUs)
        return QStringLiteral("clip %1 source range out of range").arg(c.id);
    for (const AnimatedValue& v : c.retime.values) {
        for (const Keyframe& k : v.keys) {
            if (!std::isfinite(k.value) || std::abs(k.value) > double(kMaxSourceUs))
                return QStringLiteral("clip %1 retime curve out of range").arg(c.id);
        }
    }
    return {};
}

/// Transition lengths are clamped to [1, clip duration] (they are drawn and rendered
/// within the clip; anything else is meaningless).
void clampTransition(std::optional<TransitionData>& t, int64_t clipDuration)
{
    if (t)
        t->duration = std::clamp<int64_t>(t->duration, 1, std::max<int64_t>(1, clipDuration));
}

QString colorToString(const QColor& c)
{
    return c.name(QColor::HexArgb);
}

QColor colorFromString(const QString& text)
{
    return QColor::fromString(text);
}

QString kindToString(ClipKind kind)
{
    switch (kind) {
    case ClipKind::Media:
        return QStringLiteral("media");
    case ClipKind::Title:
        return QStringLiteral("title");
    case ClipKind::Solid:
        return QStringLiteral("solid");
    case ClipKind::Nested:
        return QStringLiteral("nested");
    case ClipKind::Adjustment:
        return QStringLiteral("adjustment");
    case ClipKind::Generator:
        return QStringLiteral("generator");
    case ClipKind::Subtitle:
        return QStringLiteral("subtitle");
    }
    return QStringLiteral("media");
}

ClipKind kindFromString(const QString& text)
{
    if (text == QLatin1String("title"))
        return ClipKind::Title;
    if (text == QLatin1String("solid"))
        return ClipKind::Solid;
    if (text == QLatin1String("nested"))
        return ClipKind::Nested;
    if (text == QLatin1String("adjustment"))
        return ClipKind::Adjustment;
    if (text == QLatin1String("generator"))
        return ClipKind::Generator;
    if (text == QLatin1String("subtitle"))
        return ClipKind::Subtitle;
    return ClipKind::Media;
}

QJsonObject transitionToJson(const TransitionData& t)
{
    QJsonObject o;
    o[QLatin1String("type")] = t.type;
    o[QLatin1String("duration")] = qint64(t.duration);
    // Centre (the default) is omitted, so files of earlier versions stay identical.
    if (t.alignment == TransitionAlignment::StartOnCut)
        o[QLatin1String("alignment")] = QStringLiteral("start");
    else if (t.alignment == TransitionAlignment::EndOnCut)
        o[QLatin1String("alignment")] = QStringLiteral("end");
    if (t.overlap != TransitionOverlap::Unset)
        o[QLatin1String("overlap")] = t.overlap == TransitionOverlap::On ? QStringLiteral("on")
            : t.overlap == TransitionOverlap::Off                        ? QStringLiteral("off")
                                                                         : QStringLiteral("none");
    if (t.params != ParamSet {})
        o[QLatin1String("params")] = paramSetToJson(t.params);
    if (t.composition)
        o[QLatin1String("composition")] = compositionToJson(*t.composition);
    return o;
}

TransitionData transitionFromJson(const QJsonObject& o)
{
    TransitionData t;
    t.type = o.value(QLatin1String("type")).toString(t.type);
    t.duration = o.value(QLatin1String("duration")).toInteger(t.duration);
    const QString alignment = o.value(QLatin1String("alignment")).toString();
    if (alignment == QLatin1String("start"))
        t.alignment = TransitionAlignment::StartOnCut;
    else if (alignment == QLatin1String("end"))
        t.alignment = TransitionAlignment::EndOnCut;
    const QString overlap = o.value(QLatin1String("overlap")).toString();
    t.overlap = overlap == QLatin1String("on")  ? TransitionOverlap::On
        : overlap == QLatin1String("off")       ? TransitionOverlap::Off
        : overlap == QLatin1String("none")      ? TransitionOverlap::Plain
                                                : TransitionOverlap::Unset;
    t.params = paramSetFromJson(o.value(QLatin1String("params")).toObject());
    if (o.contains(QLatin1String("composition")))
        t.composition = compositionFromJson(o.value(QLatin1String("composition")).toObject());
    return t;
}

QJsonObject trackToJson(const TrackData& track)
{
    QJsonObject o;
    o[QLatin1String("id")] = qint64(track.id);
    o[QLatin1String("name")] = track.name;
    o[QLatin1String("enabled")] = track.enabled;
    o[QLatin1String("locked")] = track.locked;
    o[QLatin1String("muted")] = track.muted;
    o[QLatin1String("solo")] = track.solo;
    o[QLatin1String("autoSelect")] = track.autoSelect;
    if (!track.syncLock) // omitted while on (the default; older projects have no field)
        o[QLatin1String("syncLock")] = false;
    o[QLatin1String("height")] = track.height;
    // Format 13: the mixer channel of audio tracks, omitted while it has the defaults.
    if (track.type == TrackType::Audio && track.mix != TrackMix {})
        o[QLatin1String("mix")] = trackMixToJson(track.mix);
    if (track.type == TrackType::Subtitle) {
        o[QLatin1String("subtitleStyle")] = paramSetToJson(track.subtitleStyle);
        if (!track.language.isEmpty())
            o[QLatin1String("language")] = track.language;
    }
    QJsonArray clips;
    for (const ClipData& c : track.clips)
        clips.append(clipToJson(c));
    o[QLatin1String("clips")] = clips;
    return o;
}

TrackData trackFromJson(const QJsonObject& o, TrackType type)
{
    TrackData t;
    t.type = type;
    t.id = quint64(o.value(QLatin1String("id")).toInteger());
    t.name = o.value(QLatin1String("name")).toString();
    t.enabled = o.value(QLatin1String("enabled")).toBool(true);
    t.locked = o.value(QLatin1String("locked")).toBool(false);
    t.muted = o.value(QLatin1String("muted")).toBool(false);
    t.solo = o.value(QLatin1String("solo")).toBool(false);
    t.autoSelect = o.value(QLatin1String("autoSelect")).toBool(true);
    t.syncLock = o.value(QLatin1String("syncLock")).toBool(true);
    t.height = o.value(QLatin1String("height")).toInt(0);
    if (type == TrackType::Audio) // formats 1 - 11 have no "mix": the defaults
        t.mix = trackMixFromJson(o.value(QLatin1String("mix")).toObject());
    if (type == TrackType::Subtitle) {
        t.subtitleStyle = paramSetFromJson(o.value(QLatin1String("subtitleStyle")).toObject());
        t.language = o.value(QLatin1String("language")).toString();
    }
    for (const QJsonValue& v : o.value(QLatin1String("clips")).toArray())
        t.clips.push_back(clipFromJson(v.toObject()));
    std::stable_sort(t.clips.begin(), t.clips.end(),
        [](const ClipData& a, const ClipData& b) { return a.start < b.start; });
    return t;
}

} // namespace

// ---- Parameters ----

QJsonValue variantToJson(const QVariant& value)
{
    switch (value.typeId()) {
    case QMetaType::Bool:
        return value.toBool();
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
        return value.toLongLong();
    case QMetaType::Double:
    case QMetaType::Float:
        return value.toDouble();
    case QMetaType::QColor:
        return QJsonObject {{QLatin1String("color"), colorToString(value.value<QColor>())}};
    case QMetaType::QVariantMap: // a File parameter in its stored form (core/FileParams.h)
        return QJsonObject::fromVariantMap(value.toMap());
    default:
        return value.toString();
    }
}

QVariant variantFromJson(const QJsonValue& json)
{
    if (json.isObject()) {
        const QJsonObject o = json.toObject();
        if (o.contains(QLatin1String("color")))
            return colorFromString(o.value(QLatin1String("color")).toString());
        if (o.contains(QLatin1String(fileparams::kFileKey)))
            return o.toVariantMap(); // decoded by fileparams::decodeAfterLoad()
        return {};
    }
    return json.toVariant();
}

QJsonValue keyHandleToJson(const KeyHandle& h)
{
    if (h.mode != KeyHandle::Mode::Free)
        return handleModeToString(h.mode);
    return QJsonObject {{QLatin1String("mode"), handleModeToString(h.mode)},
        {QLatin1String("dt"), h.dtFrames}, {QLatin1String("dv"), h.dv}};
}

KeyHandle keyHandleFromJson(const QJsonValue& json)
{
    KeyHandle h;
    if (json.isString()) {
        h.mode = handleModeFromString(json.toString());
    } else if (json.isObject()) {
        const QJsonObject o = json.toObject();
        h.mode = handleModeFromString(o.value(QLatin1String("mode")).toString());
        h.dtFrames = o.value(QLatin1String("dt")).toDouble();
        h.dv = o.value(QLatin1String("dv")).toDouble();
    }
    return h;
}

QJsonObject keyframeToJson(const Keyframe& k)
{
    // Defaults (linear handles, no hold) are omitted to keep files small and diffable.
    QJsonObject o {{QLatin1String("frame"), qint64(k.frame)}, {QLatin1String("value"), k.value}};
    if (k.in != KeyHandle {})
        o[QLatin1String("in")] = keyHandleToJson(k.in);
    if (k.out != KeyHandle {})
        o[QLatin1String("out")] = keyHandleToJson(k.out);
    if (k.hold)
        o[QLatin1String("hold")] = true;
    if (k.stepIn)
        o[QLatin1String("stepIn")] = true;
    return o;
}

Keyframe keyframeFromJson(const QJsonObject& o)
{
    Keyframe k;
    k.frame = o.value(QLatin1String("frame")).toInteger();
    k.value = o.value(QLatin1String("value")).toDouble();
    k.in = keyHandleFromJson(o.value(QLatin1String("in")));
    k.out = keyHandleFromJson(o.value(QLatin1String("out")));
    k.hold = o.value(QLatin1String("hold")).toBool();
    k.stepIn = o.value(QLatin1String("stepIn")).toBool();
    return k;
}

QJsonObject paramSetToJson(const ParamSet& params)
{
    QJsonObject values;
    for (auto it = params.values.cbegin(); it != params.values.cend(); ++it) {
        QJsonObject v;
        v[QLatin1String("base")] = it->base;
        if (it->isAnimated()) {
            QJsonArray keys;
            for (const Keyframe& k : it->keys)
                keys.append(keyframeToJson(k));
            v[QLatin1String("keys")] = keys;
            if (it->pre != Extrapolation::Constant)
                v[QLatin1String("pre")] = extrapolationToString(it->pre);
            if (it->post != Extrapolation::Constant)
                v[QLatin1String("post")] = extrapolationToString(it->post);
        }
        if (!it->modifiers.isEmpty()) {
            QJsonArray mods;
            for (const ParamModifier& m : it->modifiers) {
                QJsonObject o {{QLatin1String("kind"), modifierKindId(m.kind)},
                    {QLatin1String("id"), m.id}};
                if (!m.text.isEmpty())
                    o[QLatin1String("text")] = m.text;
                if (m.targetNode != 0) {
                    o[QLatin1String("node")] = qint64(m.targetNode);
                    o[QLatin1String("key")] = m.targetKey;
                }
                if (!m.enabled)
                    o[QLatin1String("enabled")] = false;
                mods.append(o);
            }
            v[QLatin1String("modifiers")] = mods;
        }
        values[it.key()] = v;
    }
    QJsonObject statics;
    for (auto it = params.statics.cbegin(); it != params.statics.cend(); ++it)
        statics[it.key()] = variantToJson(it.value());

    QJsonObject o;
    if (!values.isEmpty())
        o[QLatin1String("values")] = values;
    if (!statics.isEmpty())
        o[QLatin1String("statics")] = statics;
    return o;
}

ParamSet paramSetFromJson(const QJsonObject& json)
{
    ParamSet params;
    const QJsonObject values = json.value(QLatin1String("values")).toObject();
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        const QJsonObject v = it.value().toObject();
        AnimatedValue value(v.value(QLatin1String("base")).toDouble());
        const QJsonArray keys = v.value(QLatin1String("keys")).toArray();
        // Format version 1 stored one "interp" per key (the curve of the segment starting
        // there); it is detected per key and converted once all keys are known, because a v1
        // easeOut changes the *next* key's handle.
        QVector<Interp> legacy;
        bool hasLegacy = false;
        for (const QJsonValue& kv : keys) {
            const QJsonObject k = kv.toObject();
            value.putKey(keyframeFromJson(k));
            hasLegacy = hasLegacy || k.contains(QLatin1String("interp"));
        }
        if (hasLegacy) {
            // putKey() sorted the keys; map the legacy modes by frame.
            QMap<qint64, Interp> byFrame;
            for (const QJsonValue& kv : keys) {
                const QJsonObject k = kv.toObject();
                byFrame.insert(k.value(QLatin1String("frame")).toInteger(),
                    interpFromString(k.value(QLatin1String("interp")).toString()));
            }
            legacy.reserve(value.keys.size());
            for (const Keyframe& key : value.keys)
                legacy.append(byFrame.value(key.frame, Interp::Linear));
            migrateLegacyInterp(value, legacy);
        }
        value.pre = extrapolationFromString(v.value(QLatin1String("pre")).toString());
        value.post = extrapolationFromString(v.value(QLatin1String("post")).toString());
        for (const QJsonValue& mv : v.value(QLatin1String("modifiers")).toArray()) {
            const QJsonObject o = mv.toObject();
            ParamModifier m;
            if (!modifierKindFromId(o.value(QLatin1String("kind")).toString(), &m.kind))
                continue; // a modifier of a newer version: dropped, the value stays
            m.id = o.value(QLatin1String("id")).toString();
            m.text = o.value(QLatin1String("text")).toString();
            m.targetNode = quint64(o.value(QLatin1String("node")).toInteger());
            m.targetKey = o.value(QLatin1String("key")).toString();
            m.enabled = o.value(QLatin1String("enabled")).toBool(true);
            if (!m.id.isEmpty())
                value.modifiers.append(m);
        }
        params.values.insert(it.key(), value);
    }
    const QJsonObject statics = json.value(QLatin1String("statics")).toObject();
    for (auto it = statics.constBegin(); it != statics.constEnd(); ++it) {
        const QVariant v = variantFromJson(it.value());
        if (v.isValid())
            params.statics.insert(it.key(), v);
    }
    return params;
}

// ---- Clips ----

namespace {

QJsonArray markersToJson(const QVector<Marker>& list)
{
    QJsonArray markers;
    for (const Marker& m : list) {
        QJsonObject o {{QLatin1String("frame"), qint64(m.frame)}, {QLatin1String("name"), m.name},
            {QLatin1String("color"), colorToString(m.color)}};
        if (!m.note.isEmpty())
            o[QLatin1String("note")] = m.note;
        if (m.duration > 1) // single-frame markers stay as format 12 wrote them
            o[QLatin1String("duration")] = qint64(m.duration);
        markers.append(o);
    }
    return markers;
}

/// Markers sorted by frame (files edited by hand may list them in any order).
QVector<Marker> markersFromJson(const QJsonArray& array)
{
    QVector<Marker> list;
    for (const QJsonValue& v : array) {
        const QJsonObject m = v.toObject();
        Marker marker;
        marker.frame = m.value(QLatin1String("frame")).toInteger();
        marker.name = m.value(QLatin1String("name")).toString();
        marker.note = m.value(QLatin1String("note")).toString();
        marker.duration = std::max<int64_t>(1, m.value(QLatin1String("duration")).toInteger(1));
        if (m.contains(QLatin1String("color")))
            marker.color = colorFromString(m.value(QLatin1String("color")).toString());
        list.append(marker);
    }
    std::stable_sort(list.begin(), list.end(),
        [](const Marker& a, const Marker& b) { return a.frame < b.frame; });
    return list;
}

QJsonArray maskPathToJson(const MaskPath& path)
{
    // Compact: one array per point, [x, y, inX, inY, outX, outY] plus 1 for a smooth point.
    QJsonArray points;
    for (const MaskPoint& p : path) {
        QJsonArray a {p.x, p.y, p.inX, p.inY, p.outX, p.outY};
        if (p.smooth || p.weight != 1.0)
            a.append(p.smooth ? 1 : 0);
        if (p.weight != 1.0)
            a.append(p.weight);
        points.append(a);
    }
    return points;
}

MaskPath maskPathFromJson(const QJsonArray& array)
{
    MaskPath path;
    path.reserve(array.size());
    for (const QJsonValue& v : array) {
        const QJsonArray a = v.toArray();
        if (a.size() < 2)
            continue;
        MaskPoint p;
        p.x = a.at(0).toDouble();
        p.y = a.at(1).toDouble();
        p.inX = a.at(2).toDouble();
        p.inY = a.at(3).toDouble();
        p.outX = a.at(4).toDouble();
        p.outY = a.at(5).toDouble();
        p.smooth = a.at(6).toInt() != 0;
        if (a.size() > 7)
            p.weight = a.at(7).toDouble(1.0);
        path.append(p);
    }
    return path;
}

QJsonObject maskToJson(const MaskData& m)
{
    QJsonObject o {{QLatin1String("id"), qint64(m.id)},
        {QLatin1String("shape"), maskShapeToString(m.shape)},
        {QLatin1String("mode"), maskModeToString(m.mode)}};
    if (!m.name.isEmpty())
        o[QLatin1String("name")] = m.name;
    if (!m.enabled)
        o[QLatin1String("enabled")] = false;
    if (m.invert)
        o[QLatin1String("invert")] = true;
    if (!m.closed)
        o[QLatin1String("closed")] = false;
    if (m.params != ParamSet {})
        o[QLatin1String("params")] = paramSetToJson(m.params);
    if (m.isPathShape())
        animatedPathToJson(m.path, o);
    return o;
}

MaskData maskFromJson(const QJsonObject& o)
{
    MaskData m;
    m.id = quint64(o.value(QLatin1String("id")).toInteger());
    m.name = o.value(QLatin1String("name")).toString();
    m.shape = maskShapeFromString(o.value(QLatin1String("shape")).toString());
    m.mode = maskModeFromString(o.value(QLatin1String("mode")).toString());
    m.enabled = o.value(QLatin1String("enabled")).toBool(true);
    m.invert = o.value(QLatin1String("invert")).toBool(false);
    m.closed = o.value(QLatin1String("closed")).toBool(true);
    m.params = paramSetFromJson(o.value(QLatin1String("params")).toObject());
    animatedPathFromJson(o, m.path);
    return m;
}

} // namespace

void animatedPathToJson(const AnimatedPath& path, QJsonObject& o)
{
    if (!path.isAnimated()) {
        o[QLatin1String("points")] = maskPathToJson(path.shapes.value(0));
        return;
    }
    // Shape keys: the keyframe (frame + easing) with the points of that key.
    QJsonArray keys;
    for (qsizetype i = 0; i < path.timing.keys.size(); ++i) {
        QJsonObject k = keyframeToJson(path.timing.keys[i]);
        k.remove(QLatin1String("value")); // the index; implied by the order
        k[QLatin1String("points")] = maskPathToJson(path.shapes.value(i));
        keys.append(k);
    }
    o[QLatin1String("shapeKeys")] = keys;
}

void animatedPathFromJson(const QJsonObject& o, AnimatedPath& path)
{
    const QJsonArray keys = o.value(QLatin1String("shapeKeys")).toArray();
    if (keys.isEmpty()) {
        path.shapes = {maskPathFromJson(o.value(QLatin1String("points")).toArray())};
    } else {
        path.shapes.clear();
        for (const QJsonValue& v : keys) {
            const QJsonObject ko = v.toObject();
            Keyframe k = keyframeFromJson(ko);
            if (path.timing.hasKeyAt(k.frame))
                continue; // duplicate frame in a hand-edited file: first one wins
            k.value = double(path.shapes.size());
            path.shapes.append(maskPathFromJson(ko.value(QLatin1String("points")).toArray()));
            path.timing.putKey(k);
        }
        path.normalize(); // sorts the shapes into frame order
    }
}

QJsonObject colorManagementToJson(const cm::ColorManagement& m)
{
    return {{QLatin1String("managed"), m.managed}, {QLatin1String("timeline"), m.timeline},
        {QLatin1String("output"), m.output}, {QLatin1String("toneMapping"), m.toneMapping}};
}

cm::ColorManagement colorManagementFromJson(const QJsonObject& o)
{
    cm::ColorManagement m;
    m.managed = o.value(QLatin1String("managed")).toBool(false);
    m.timeline = o.value(QLatin1String("timeline")).toString(m.timeline);
    m.output = o.value(QLatin1String("output")).toString(m.output);
    m.toneMapping = o.value(QLatin1String("toneMapping")).toBool(true);
    return m;
}

QJsonObject attributesToJson(const ClipAttributes& a)
{
    // Only what differs from the default is written (most items have no attributes).
    const ClipAttributes d;
    QJsonObject o;
    if (a.pixelAspect.isValid()) {
        o[QLatin1String("pixelAspect")] = QJsonArray {a.pixelAspect.num, a.pixelAspect.den};
    }
    if (a.levels != d.levels)
        o[QLatin1String("levels")] = dataLevelsToString(a.levels);
    if (a.fieldOrder != d.fieldOrder)
        o[QLatin1String("fieldOrder")] = fieldOrderToString(a.fieldOrder);
    if (a.deinterlace)
        o[QLatin1String("deinterlace")] = true;
    if (a.rotation != 0)
        o[QLatin1String("rotation")] = a.rotation;
    if (a.frameRate.isValid())
        o[QLatin1String("frameRate")] = QJsonArray {a.frameRate.num, a.frameRate.den};
    if (a.alphaMode != d.alphaMode)
        o[QLatin1String("alphaMode")] = alphaModeToString(a.alphaMode);
    if (!a.inputLut.isEmpty())
        o[QLatin1String("inputLut")] = a.inputLut;
    if (!(a.cameraRaw == d.cameraRaw)) {
        const CameraRaw& r = a.cameraRaw;
        o[QLatin1String("cameraRaw")] = QJsonObject {
            {QLatin1String("clip"), r.decode == RawDecode::Clip},
            {QLatin1String("whiteBalance"), int(r.whiteBalance)},
            {QLatin1String("temperature"), r.temperature}, {QLatin1String("tint"), r.tint},
            {QLatin1String("exposure"), r.exposure}, {QLatin1String("highlights"), r.highlights},
            {QLatin1String("shadows"), r.shadows},
            {QLatin1String("highlightRecovery"), r.highlightRecovery},
            {QLatin1String("sharpness"), r.sharpness}, {QLatin1String("quality"), int(r.quality)}};
    }
    if (a.superScale != d.superScale)
        o[QLatin1String("superScale")] = a.superScale;
    if (a.superScaleSharpness != d.superScaleSharpness)
        o[QLatin1String("superScaleSharpness")] = a.superScaleSharpness;
    if (!a.inputColorSpace.isEmpty())
        o[QLatin1String("inputColorSpace")] = a.inputColorSpace;
    if (a.channelFormat != d.channelFormat) {
        o[QLatin1String("channelFormat")] = channelFormatToString(a.channelFormat);
        o[QLatin1String("left")] = a.left;
        o[QLatin1String("right")] = a.right;
    }
    if (a.audioTracks != 0)
        o[QLatin1String("audioTracks")] = QString::number(a.audioTracks);
    if (a.overrideTimecode)
        o[QLatin1String("startTimecode")] = qint64(a.startTimecodeFrames);
    return o;
}

ClipAttributes attributesFromJson(const QJsonObject& o)
{
    ClipAttributes a;
    const QJsonArray par = o.value(QLatin1String("pixelAspect")).toArray();
    if (par.size() == 2) {
        const Rational r {par[0].toInt(), par[1].toInt()};
        if (r.isValid())
            a.pixelAspect = r;
    }
    a.levels = dataLevelsFromString(o.value(QLatin1String("levels")).toString());
    a.fieldOrder = fieldOrderFromString(o.value(QLatin1String("fieldOrder")).toString());
    a.deinterlace = o.value(QLatin1String("deinterlace")).toBool(false);
    a.rotation = normalizedRotation(o.value(QLatin1String("rotation")).toInt(0));
    const QJsonArray rate = o.value(QLatin1String("frameRate")).toArray();
    if (rate.size() == 2) {
        const Rational r {rate[0].toInt(), rate[1].toInt()};
        if (r.isValid())
            a.frameRate = r;
    }
    a.alphaMode = alphaModeFromString(o.value(QLatin1String("alphaMode")).toString());
    a.inputLut = o.value(QLatin1String("inputLut")).toString();
    if (o.contains(QLatin1String("cameraRaw"))) {
        const QJsonObject j = o.value(QLatin1String("cameraRaw")).toObject();
        auto number = [&j](const char* key, int lo, int hi, int fallback) {
            return std::clamp(j.value(QLatin1String(key)).toInt(fallback), lo, hi);
        };
        CameraRaw& r = a.cameraRaw;
        r.decode = j.value(QLatin1String("clip")).toBool() ? RawDecode::Clip : RawDecode::Metadata;
        r.whiteBalance = RawWhiteBalance(number("whiteBalance", 0, int(RawWhiteBalance::Custom), 0));
        r.temperature = number("temperature", 2000, 25000, r.temperature);
        r.tint = number("tint", -150, 150, 0);
        r.exposure = std::clamp(j.value(QLatin1String("exposure")).toDouble(), -5.0, 5.0);
        r.highlights = number("highlights", -100, 100, 0);
        r.shadows = number("shadows", -100, 100, 0);
        r.highlightRecovery = j.value(QLatin1String("highlightRecovery")).toBool();
        r.sharpness = number("sharpness", 0, 100, 0);
        r.quality = RawQuality(number("quality", 0, int(RawQuality::Half), 0));
    }
    a.superScale = std::clamp(o.value(QLatin1String("superScale")).toInt(0), 0, 4);
    a.superScaleSharpness = std::clamp(o.value(QLatin1String("superScaleSharpness")).toInt(1), 0, 2);
    a.inputColorSpace = o.value(QLatin1String("inputColorSpace")).toString();
    a.channelFormat = channelFormatFromString(o.value(QLatin1String("channelFormat")).toString());
    a.left = o.value(QLatin1String("left")).toInt(0);
    a.right = o.value(QLatin1String("right")).toInt(1);
    a.audioTracks = o.value(QLatin1String("audioTracks")).toString().toULongLong();
    if (o.contains(QLatin1String("startTimecode"))) {
        a.overrideTimecode = true;
        a.startTimecodeFrames
            = std::max<int64_t>(0, o.value(QLatin1String("startTimecode")).toInteger());
    }
    return a;
}

namespace {

QJsonObject remixToJson(const RemixPart& r)
{
    QJsonObject o {{QLatin1String("group"), qint64(r.group)}, {QLatin1String("bar"), r.firstBar},
        {QLatin1String("bars"), r.barCount}};
    if (r.barsUs.isEmpty())
        return o;
    QJsonArray lines;
    for (qint64 us : r.barsUs)
        lines.append(us);
    // The features as bytes (0 ... 1 and a loudness: three decimals are enough to compare bars).
    QByteArray bytes(r.features.size() * 2, '\0');
    for (qsizetype i = 0; i < r.features.size(); ++i) {
        const auto v = quint16(std::clamp(r.features[i] * 4000.0f, 0.0f, 65535.0f));
        bytes[i * 2] = char(v & 0xff);
        bytes[i * 2 + 1] = char(v >> 8);
    }
    o[QLatin1String("lines")] = lines;
    o[QLatin1String("features")] = QString::fromLatin1(bytes.toBase64());
    o[QLatin1String("bpm")] = r.bpm;
    o[QLatin1String("sourceInUs")] = r.sourceInUs;
    o[QLatin1String("sourceEndUs")] = r.sourceEndUs;
    o[QLatin1String("variant")] = r.variant;
    return o;
}

RemixPart remixFromJson(const QJsonObject& o)
{
    RemixPart r;
    r.group = quint64(o.value(QLatin1String("group")).toInteger());
    r.firstBar = o.value(QLatin1String("bar")).toInt();
    r.barCount = o.value(QLatin1String("bars")).toInt();
    for (const QJsonValue& v : o.value(QLatin1String("lines")).toArray())
        r.barsUs.append(v.toInteger());
    const QByteArray bytes
        = QByteArray::fromBase64(o.value(QLatin1String("features")).toString().toLatin1());
    for (qsizetype i = 0; i + 1 < bytes.size(); i += 2) {
        r.features.append(
            float(quint8(bytes[i]) | (quint16(quint8(bytes[i + 1])) << 8)) / 4000.0f);
    }
    r.bpm = o.value(QLatin1String("bpm")).toDouble();
    r.sourceInUs = o.value(QLatin1String("sourceInUs")).toInteger();
    r.sourceEndUs = o.value(QLatin1String("sourceEndUs")).toInteger();
    r.variant = o.value(QLatin1String("variant")).toInt();
    return r;
}

} // namespace

QJsonObject clipToJson(const ClipData& clip)
{
    QJsonObject o;
    o[QLatin1String("id")] = qint64(clip.id);
    o[QLatin1String("kind")] = kindToString(clip.kind);
    if (!clip.mediaId.isEmpty())
        o[QLatin1String("mediaId")] = clip.mediaId;
    if (clip.nestedUid != 0)
        o[QLatin1String("nestedUid")] = qint64(clip.nestedUid);
    if (clip.multicamAngle >= 0)
        o[QLatin1String("multicamAngle")] = clip.multicamAngle;
    o[QLatin1String("name")] = clip.name;
    if (clip.label.isValid())
        o[QLatin1String("label")] = colorToString(clip.label);
    o[QLatin1String("start")] = qint64(clip.start);
    o[QLatin1String("duration")] = qint64(clip.duration);
    o[QLatin1String("sourceInUs")] = qint64(clip.sourceInUs);
    o[QLatin1String("sourceDurationUs")] = qint64(clip.sourceDurationUs);
    if (clip.sourceTimecodeUs != 0)
        o[QLatin1String("sourceTimecodeUs")] = qint64(clip.sourceTimecodeUs);
    if (clip.burnIn)
        o[QLatin1String("burnIn")] = burnInToJson(*clip.burnIn);
    if (clip.sourceStartUs > 0)
        o[QLatin1String("sourceStartUs")] = qint64(clip.sourceStartUs);
    if (retime::isRetimed(clip) || clip.retime != ParamSet {}
        || clip.retimeProcess != RetimeProcess::ProjectDefault || !clip.pitchCorrection) {
        QJsonObject r;
        r[QLatin1String("speed")] = clip.speed;
        if (clip.retime != ParamSet {})
            r[QLatin1String("curve")] = paramSetToJson(clip.retime);
        if (clip.retimeProcess != RetimeProcess::ProjectDefault)
            r[QLatin1String("process")] = retime::processToString(clip.retimeProcess);
        r[QLatin1String("pitchCorrection")] = clip.pitchCorrection;
        o[QLatin1String("retime")] = r;
    }
    if (clip.loop)
        o[QLatin1String("loop")] = true;
    if (clip.remix) // optional key: an older build plays the pieces as ordinary clips
        o[QLatin1String("remix")] = remixToJson(*clip.remix);
    o[QLatin1String("enabled")] = clip.enabled;
    if (clip.linkGroup != 0)
        o[QLatin1String("linkGroup")] = qint64(clip.linkGroup);
    if (clip.audioStream >= 0)
        o[QLatin1String("audioStream")] = clip.audioStream;
    if (!clip.presetIds.isEmpty())
        {
        o[QLatin1String("presetIds")] = QJsonArray::fromStringList(clip.presetIds);
        if (!clip.presetLinks.isEmpty())
            o[QLatin1String("presetLinks")] = clip.presetLinks;
    }
    if (clip.cacheOutput)
        o[QLatin1String("cacheOutput")] = true;
    if (clip.fadeInFrames > 0)
        o[QLatin1String("fadeIn")] = qint64(clip.fadeInFrames);
    if (clip.fadeOutFrames > 0)
        o[QLatin1String("fadeOut")] = qint64(clip.fadeOutFrames);
    if (clip.fadeInFrames > 0 && clip.fadeInCurve != 0.0)
        o[QLatin1String("fadeInCurve")] = clip.fadeInCurve;
    if (clip.fadeOutFrames > 0 && clip.fadeOutCurve != 0.0)
        o[QLatin1String("fadeOutCurve")] = clip.fadeOutCurve;
    if (!clip.attributes.isDefault())
        o[QLatin1String("attributes")] = attributesToJson(clip.attributes);
    if (clip.audioMapping) { // optional key: an older build follows the item's routing
        QJsonObject m;
        m[QLatin1String("channelFormat")] = channelFormatToString(clip.audioMapping->channelFormat);
        m[QLatin1String("left")] = clip.audioMapping->left;
        m[QLatin1String("right")] = clip.audioMapping->right;
        o[QLatin1String("audioMapping")] = m;
    }
    if (clip.transform != ParamSet {})
        o[QLatin1String("transform")] = paramSetToJson(clip.transform);
    if (clip.audio != ParamSet {})
        o[QLatin1String("audio")] = paramSetToJson(clip.audio);
    if (clip.title != ParamSet {})
        o[QLatin1String("title")] = paramSetToJson(clip.title);
    // Title layers (spec section 68): `title` stays the first layer, so older readers still
    // see a one-text title; the extra layers and the first layer's place are new keys.
    if (!clip.titleLayers.isEmpty()) {
        QJsonArray layers;
        for (const TitleLayer& l : clip.titleLayers) {
            QJsonObject lo {{QLatin1String("id"), qint64(l.id)},
                {QLatin1String("kind"),
                    l.kind == TitleLayerKind::Shape ? QLatin1String("shape")
                                                    : QLatin1String("text")},
                {QLatin1String("params"), paramSetToJson(l.params)}};
            if (!l.name.isEmpty())
                lo[QLatin1String("name")] = l.name;
            if (!l.visible)
                lo[QLatin1String("visible")] = false;
            layers.append(lo);
        }
        o[QLatin1String("layers")] = layers;
    }
    if (clip.titleBase != TitleBaseLayer {}) {
        QJsonObject bo {{QLatin1String("slot"), clip.titleBase.slot}};
        if (!clip.titleBase.name.isEmpty())
            bo[QLatin1String("name")] = clip.titleBase.name;
        if (!clip.titleBase.visible)
            bo[QLatin1String("visible")] = false;
        o[QLatin1String("baseLayer")] = bo;
    }
    if (clip.solidColor.isValid())
        o[QLatin1String("solidColor")] = colorToString(clip.solidColor);
    if (!clip.generator.isEmpty())
        o[QLatin1String("generator")] = clip.generator;
    if (!clip.effects.isEmpty()) {
        QJsonArray effects;
        for (const EffectInstance& fx : clip.effects) {
            QJsonObject fo {{QLatin1String("id"), qint64(fx.id)},
                {QLatin1String("type"), fx.type}, {QLatin1String("enabled"), fx.enabled},
                {QLatin1String("params"), paramSetToJson(fx.params)}};
            if (fx.mask) // a Mask effect's shape (issue 48); absent for every other effect
                fo[QLatin1String("mask")] = maskToJson(*fx.mask);
            effects.append(fo);
        }
        o[QLatin1String("effects")] = effects;
    }
    if (!clip.masks.isEmpty()) {
        QJsonArray masks;
        for (const MaskData& m : clip.masks)
            masks.append(maskToJson(m));
        o[QLatin1String("masks")] = masks;
    }
    if (clip.transitionIn)
        o[QLatin1String("transitionIn")] = transitionToJson(*clip.transitionIn);
    if (clip.transitionOut)
        o[QLatin1String("transitionOut")] = transitionToJson(*clip.transitionOut);
    if (!clip.markers.isEmpty())
        o[QLatin1String("markers")] = markersToJson(clip.markers);
    if (clip.composition)
        o[QLatin1String("composition")] = compositionToJson(*clip.composition);
    if (!clip.grade.isEmpty() || !clip.grade.motion.isDefault()) // format 16; omitted when ungraded (older files identical)
        o[QLatin1String("grade")] = gradeToJson(clip.grade);
    if (!clip.gradeVersions.isEmpty()) { // local grade versions; omitted for a clip with one
        QJsonArray versions;
        for (qsizetype i = 0; i < clip.gradeVersions.size(); ++i) {
            const GradeVersion& v = clip.gradeVersions[i];
            // The version in use is saved as the clip's grade, not twice.
            versions.append(QJsonObject {{QLatin1String("name"), v.name},
                {QLatin1String("grade"),
                    i == clip.gradeVersion ? QJsonObject {} : gradeToJson(v.grade)}});
        }
        o[QLatin1String("gradeVersions")] = versions;
        o[QLatin1String("gradeVersion")] = clip.gradeVersion;
    }
    // Format 25: groups and remote versions; omitted when unused.
    if (clip.group != 0)
        o[QLatin1String("group")] = qint64(clip.group);
    if (clip.gradeRemote)
        o[QLatin1String("gradeRemote")] = true;
    if (!clip.gradeStash.isEmpty())
        o[QLatin1String("gradeStash")] = gradeToJson(clip.gradeStash);
    if (!clip.stabilization.isDefault()) // spec 58; omitted when never used (older files identical)
        o[QLatin1String("stabilization")] = stabilize::toJson(clip.stabilization);
    return o;
}

ClipData clipFromJson(const QJsonObject& o)
{
    ClipData c;
    c.id = quint64(o.value(QLatin1String("id")).toInteger());
    c.kind = kindFromString(o.value(QLatin1String("kind")).toString());
    c.mediaId = o.value(QLatin1String("mediaId")).toString();
    c.nestedUid = quint64(o.value(QLatin1String("nestedUid")).toInteger());
    c.multicamAngle = std::max(-1, o.value(QLatin1String("multicamAngle")).toInt(-1));
    c.name = o.value(QLatin1String("name")).toString();
    if (o.contains(QLatin1String("label")))
        c.label = colorFromString(o.value(QLatin1String("label")).toString());
    c.start = o.value(QLatin1String("start")).toInteger();
    c.duration = o.value(QLatin1String("duration")).toInteger();
    c.sourceInUs = o.value(QLatin1String("sourceInUs")).toInteger();
    c.sourceDurationUs = o.value(QLatin1String("sourceDurationUs")).toInteger();
    c.sourceTimecodeUs = o.value(QLatin1String("sourceTimecodeUs")).toInteger();
    if (o.contains(QLatin1String("burnIn")))
        c.burnIn = burnInFromJson(o.value(QLatin1String("burnIn")).toObject());
    c.sourceStartUs = std::max<qint64>(0, o.value(QLatin1String("sourceStartUs")).toInteger());
    if (o.contains(QLatin1String("retime"))) {
        const QJsonObject r = o.value(QLatin1String("retime")).toObject();
        c.speed = r.value(QLatin1String("speed")).toDouble(1.0);
        c.retime = paramSetFromJson(r.value(QLatin1String("curve")).toObject());
        c.retimeProcess = retime::processFromString(r.value(QLatin1String("process")).toString());
        c.pitchCorrection = r.value(QLatin1String("pitchCorrection")).toBool(true);
    } else {
        // Format <= 3: one constant speed (= one segment). Those versions resampled the audio
        // of retimed clips (pitch followed the speed): keep that sound.
        c.speed = o.value(QLatin1String("speed")).toDouble(1.0);
        c.pitchCorrection = c.speed == 1.0;
    }
    c.loop = o.value(QLatin1String("loop")).toBool(false);
    if (o.contains(QLatin1String("remix")))
        c.remix = remixFromJson(o.value(QLatin1String("remix")).toObject());
    c.enabled = o.value(QLatin1String("enabled")).toBool(true);
    c.linkGroup = quint64(o.value(QLatin1String("linkGroup")).toInteger());
    c.audioStream = o.value(QLatin1String("audioStream")).toInt(-1);
    for (const QJsonValue& id : o.value(QLatin1String("presetIds")).toArray()) {
        if (id.isString() && !c.presetIds.contains(id.toString()))
            c.presetIds.append(id.toString());
    }
    c.presetLinks = o.value(QLatin1String("presetLinks")).toObject();
    c.cacheOutput = o.value(QLatin1String("cacheOutput")).toBool(false);
    c.fadeInFrames = std::max<int64_t>(0, o.value(QLatin1String("fadeIn")).toInteger());
    c.fadeOutFrames = std::max<int64_t>(0, o.value(QLatin1String("fadeOut")).toInteger());
    c.fadeInCurve = std::clamp(o.value(QLatin1String("fadeInCurve")).toDouble(0.0), -1.0, 1.0);
    c.fadeOutCurve = std::clamp(o.value(QLatin1String("fadeOutCurve")).toDouble(0.0), -1.0, 1.0);
    if (o.contains(QLatin1String("attributes")))
        c.attributes = attributesFromJson(o.value(QLatin1String("attributes")).toObject());
    if (o.contains(QLatin1String("audioMapping"))) {
        const QJsonObject m = o.value(QLatin1String("audioMapping")).toObject();
        c.audioMapping = AudioMapping {
            channelFormatFromString(m.value(QLatin1String("channelFormat")).toString()),
            m.value(QLatin1String("left")).toInt(0), m.value(QLatin1String("right")).toInt(1)};
    }
    c.transform = paramSetFromJson(o.value(QLatin1String("transform")).toObject());
    c.audio = paramSetFromJson(o.value(QLatin1String("audio")).toObject());
    c.title = paramSetFromJson(o.value(QLatin1String("title")).toObject());
    for (const QJsonValue& v : o.value(QLatin1String("layers")).toArray()) {
        const QJsonObject lo = v.toObject();
        TitleLayer l;
        l.id = quint64(lo.value(QLatin1String("id")).toInteger());
        if (l.id == 0) // 0 is the first layer; a broken id gets a free one
            l.id = c.titleLayers.size() + 1000;
        l.kind = lo.value(QLatin1String("kind")).toString() == QLatin1String("shape")
            ? TitleLayerKind::Shape
            : TitleLayerKind::Text;
        l.name = lo.value(QLatin1String("name")).toString();
        l.visible = lo.value(QLatin1String("visible")).toBool(true);
        l.params = paramSetFromJson(lo.value(QLatin1String("params")).toObject());
        c.titleLayers.append(l);
    }
    if (o.contains(QLatin1String("baseLayer"))) {
        const QJsonObject bo = o.value(QLatin1String("baseLayer")).toObject();
        c.titleBase.slot = std::clamp(
            int(bo.value(QLatin1String("slot")).toInt()), 0, int(c.titleLayers.size()));
        c.titleBase.name = bo.value(QLatin1String("name")).toString();
        c.titleBase.visible = bo.value(QLatin1String("visible")).toBool(true);
    }
    if (o.contains(QLatin1String("solidColor")))
        c.solidColor = colorFromString(o.value(QLatin1String("solidColor")).toString());
    c.generator = o.value(QLatin1String("generator")).toString();
    for (const QJsonValue& v : o.value(QLatin1String("effects")).toArray()) {
        const QJsonObject fo = v.toObject();
        EffectInstance fx;
        fx.id = quint64(fo.value(QLatin1String("id")).toInteger());
        fx.type = fo.value(QLatin1String("type")).toString();
        fx.enabled = fo.value(QLatin1String("enabled")).toBool(true);
        fx.params = paramSetFromJson(fo.value(QLatin1String("params")).toObject());
        if (fo.contains(QLatin1String("mask"))) {
            fx.mask = maskFromJson(fo.value(QLatin1String("mask")).toObject());
            fx.mask->id = fx.id;
        }
        c.effects.append(fx);
    }
    for (const QJsonValue& v : o.value(QLatin1String("masks")).toArray())
        c.masks.append(maskFromJson(v.toObject()));
    if (o.contains(QLatin1String("transitionIn")))
        c.transitionIn = transitionFromJson(o.value(QLatin1String("transitionIn")).toObject());
    if (o.contains(QLatin1String("transitionOut")))
        c.transitionOut = transitionFromJson(o.value(QLatin1String("transitionOut")).toObject());
    c.markers = markersFromJson(o.value(QLatin1String("markers")).toArray());
    if (o.contains(QLatin1String("composition")))
        c.composition = compositionFromJson(o.value(QLatin1String("composition")).toObject());
    // Format 16: Color page grade (absent = ungraded, what every older clip is).
    if (o.contains(QLatin1String("grade")))
        c.grade = gradeFromJson(o.value(QLatin1String("grade")).toObject());
    for (const QJsonValue& v : o.value(QLatin1String("gradeVersions")).toArray()) {
        const QJsonObject vo = v.toObject();
        c.gradeVersions.append(
            {vo.value(QLatin1String("name")).toString(),
                gradeFromJson(vo.value(QLatin1String("grade")).toObject())});
    }
    if (!c.gradeVersions.isEmpty()) {
        c.gradeVersion = std::clamp(
            o.value(QLatin1String("gradeVersion")).toInt(0), 0, int(c.gradeVersions.size()) - 1);
        c.gradeVersions[c.gradeVersion].grade = c.grade;
    }
    c.group = quint64(std::max<qint64>(0, o.value(QLatin1String("group")).toInteger(0)));
    c.gradeRemote = o.value(QLatin1String("gradeRemote")).toBool(false);
    if (o.contains(QLatin1String("gradeStash")))
        c.gradeStash = gradeFromJson(o.value(QLatin1String("gradeStash")).toObject());
    if (o.contains(QLatin1String("stabilization")))
        c.stabilization = stabilize::fromJson(o.value(QLatin1String("stabilization")).toObject());
    return c;
}

// ---- Timeline ----

QJsonObject timelineToJson(const TimelineData& data)
{
    QJsonObject o;
    if (data.uid != 0)
        o[QLatin1String("uid")] = qint64(data.uid);
    if (data.compound)
        o[QLatin1String("compound")] = true;
    if (data.multicam)
        o[QLatin1String("multicam")] = true;
    if (data.fusion) {
        o[QLatin1String("fusion")] = true;
        if (data.fusionComposition)
            o[QLatin1String("fusionComposition")] = compositionToJson(*data.fusionComposition);
    }
    if (!data.useProjectSettings)
        o[QLatin1String("useProjectSettings")] = false;
    o[QLatin1String("name")] = data.name;
    o[QLatin1String("fps")]
        = QJsonObject {{QLatin1String("num"), data.fps.num}, {QLatin1String("den"), data.fps.den}};
    if (data.startTimecode != 0) // format 17; omitted at 00:00:00:00
        o[QLatin1String("startTimecode")] = qint64(data.startTimecode);
    o[QLatin1String("width")] = data.width;
    o[QLatin1String("height")] = data.height;
    if (data.retimeProcess != RetimeProcess::Nearest)
        o[QLatin1String("retimeProcess")] = retime::processToString(data.retimeProcess);
    if (data.toneMap.agx) // format 22
        o[QLatin1String("toneMap")] = toneMapToJson(data.toneMap);
    if (!(data.colorManagement == cm::ColorManagement {}))
        o[QLatin1String("colorManagement")] = colorManagementToJson(data.colorManagement);
    o[QLatin1String("markIn")] = qint64(data.markIn);
    o[QLatin1String("markOut")] = qint64(data.markOut);
    o[QLatin1String("nextId")] = qint64(data.nextId);
    o[QLatin1String("markers")] = markersToJson(data.markers);
    if (!data.adrCues.empty()) {
        QJsonArray cues;
        for (const AdrCue& c : data.adrCues) {
            QJsonArray takes;
            for (const AdrTake& t : c.takes) {
                takes.append(QJsonObject {{QLatin1String("mediaId"), t.mediaId},
                    {QLatin1String("trackId"), qint64(t.trackId)},
                    {QLatin1String("sourceInUs"), qint64(t.sourceInUs)}});
            }
            cues.append(QJsonObject {{QLatin1String("id"), qint64(c.id)},
                {QLatin1String("in"), qint64(c.in)}, {QLatin1String("out"), qint64(c.out)},
                {QLatin1String("character"), c.character}, {QLatin1String("text"), c.text},
                {QLatin1String("takes"), takes}, {QLatin1String("chosen"), c.chosen}});
        }
        o[QLatin1String("adrCues")] = cues;
    }
    QJsonArray video;
    for (const TrackData& t : data.videoTracks)
        video.append(trackToJson(t));
    o[QLatin1String("videoTracks")] = video;
    QJsonArray audio;
    for (const TrackData& t : data.audioTracks)
        audio.append(trackToJson(t));
    o[QLatin1String("audioTracks")] = audio;
    if (!data.subtitleTracks.empty()) { // format 7; omitted when empty (older files identical)
        QJsonArray subtitle;
        for (const TrackData& t : data.subtitleTracks)
            subtitle.append(trackToJson(t));
        o[QLatin1String("subtitleTracks")] = subtitle;
    }
    if (data.mixer != MixerData {}) // format 12; omitted when default (older files identical)
        o[QLatin1String("mixer")] = mixerToJson(data.mixer);
    if (!data.guides.empty()) // format 14; omitted when none (older files identical)
        o[QLatin1String("guides")] = guides::toJson(data.guides);
    if (!data.grade.isEmpty()) // format 16; omitted when ungraded
        o[QLatin1String("grade")] = gradeToJson(data.grade);
    if (!data.gradeGroups.isEmpty()) { // format 25; omitted without groups
        QJsonArray groups;
        for (const GradeGroup& g : data.gradeGroups) {
            QJsonObject group {{QLatin1String("id"), qint64(g.id)}, {QLatin1String("name"), g.name}};
            if (!g.pre.isEmpty())
                group[QLatin1String("pre")] = gradeToJson(g.pre);
            if (!g.post.isEmpty())
                group[QLatin1String("post")] = gradeToJson(g.post);
            groups.append(group);
        }
        o[QLatin1String("gradeGroups")] = groups;
    }
    // Output Blanking: an optional number, omitted while Off (no format bump: an older build
    // ignores it and shows the full picture).
    if (data.burnIn != BurnInSettings {})
        o[QLatin1String("burnIn")] = burnInToJson(data.burnIn);
    if (data.outputBlanking > 0.0)
        o[QLatin1String("outputBlanking")] = data.outputBlanking;
    // Output Sizing (Color page): an optional parameter set, omitted while empty (no format
    // bump: an older build ignores it).
    if (data.outputSizing != ParamSet {})
        o[QLatin1String("outputSizing")] = paramSetToJson(data.outputSizing);
    return o;
}

bool timelineFromJson(
    const QJsonObject& o, TimelineData& out, QString* error, QStringList* repairs)
{
    TimelineData data;
    data.uid = quint64(o.value(QLatin1String("uid")).toInteger());
    data.compound = o.value(QLatin1String("compound")).toBool(false);
    // A multicam timeline is always a compound one too (never counted as a regular timeline).
    data.multicam = o.value(QLatin1String("multicam")).toBool(false);
    data.fusion = o.value(QLatin1String("fusion")).toBool(false) && !data.multicam;
    data.compound = data.compound || data.multicam || data.fusion;
    if (data.fusion && o.contains(QLatin1String("fusionComposition")))
        data.fusionComposition
            = compositionFromJson(o.value(QLatin1String("fusionComposition")).toObject());
    data.useProjectSettings = o.value(QLatin1String("useProjectSettings")).toBool(true);
    data.name = o.value(QLatin1String("name")).toString();
    const QJsonObject fps = o.value(QLatin1String("fps")).toObject();
    data.fps = Rational {
        fps.value(QLatin1String("num")).toInt(25), fps.value(QLatin1String("den")).toInt(1)};
    data.startTimecode
        = std::clamp<int64_t>(o.value(QLatin1String("startTimecode")).toInteger(0), 0, kMaxFrames);
    data.width = o.value(QLatin1String("width")).toInt(1920);
    data.height = o.value(QLatin1String("height")).toInt(1080);
    data.retimeProcess = retime::processFromString(
        o.value(QLatin1String("retimeProcess")).toString(), RetimeProcess::Nearest);
    if (data.retimeProcess == RetimeProcess::ProjectDefault)
        data.retimeProcess = RetimeProcess::Nearest;
    data.toneMap = toneMapFromJson(o.value(QLatin1String("toneMap")).toObject());
    data.colorManagement
        = colorManagementFromJson(o.value(QLatin1String("colorManagement")).toObject());
    auto fail = [error](const QString& why) {
        if (error)
            *error = QStringLiteral("invalid timeline: %1").arg(why);
        return false;
    };
    if (data.width > kMaxDimension || data.height > kMaxDimension)
        return fail(
            QStringLiteral("resolution %1x%2 is too large").arg(data.width).arg(data.height));
    if (data.fps.isValid() && (data.fps.toDouble() < kMinFps || data.fps.toDouble() > kMaxFps))
        return fail(QStringLiteral("frame rate %1 is out of range").arg(data.fps.toDouble()));
    data.markIn = o.value(QLatin1String("markIn")).toInteger(-1);
    data.markOut = o.value(QLatin1String("markOut")).toInteger(-1);
    data.nextId = quint64(o.value(QLatin1String("nextId")).toInteger(1));
    data.markers = markersFromJson(o.value(QLatin1String("markers")).toArray());
    for (const QJsonValue& v : o.value(QLatin1String("adrCues")).toArray()) {
        const QJsonObject c = v.toObject();
        AdrCue cue;
        cue.id = quint64(c.value(QLatin1String("id")).toInteger());
        cue.in = std::max<qint64>(0, c.value(QLatin1String("in")).toInteger());
        cue.out = std::max<qint64>(cue.in + 1, c.value(QLatin1String("out")).toInteger());
        cue.character = c.value(QLatin1String("character")).toString();
        cue.text = c.value(QLatin1String("text")).toString();
        for (const QJsonValue& tv : c.value(QLatin1String("takes")).toArray()) {
            const QJsonObject t = tv.toObject();
            cue.takes.push_back({t.value(QLatin1String("mediaId")).toString(),
                quint64(t.value(QLatin1String("trackId")).toInteger()),
                t.value(QLatin1String("sourceInUs")).toInteger()});
        }
        cue.chosen = std::clamp(c.value(QLatin1String("chosen")).toInt(-1), -1,
            int(cue.takes.size()) - 1);
        data.adrCues.push_back(std::move(cue));
    }
    for (const QJsonValue& v : o.value(QLatin1String("videoTracks")).toArray())
        data.videoTracks.push_back(trackFromJson(v.toObject(), TrackType::Video));
    for (const QJsonValue& v : o.value(QLatin1String("audioTracks")).toArray())
        data.audioTracks.push_back(trackFromJson(v.toObject(), TrackType::Audio));
    for (const QJsonValue& v : o.value(QLatin1String("subtitleTracks")).toArray())
        data.subtitleTracks.push_back(trackFromJson(v.toObject(), TrackType::Subtitle));
    // Format 13: buses and the output bus (absent = the main bus only); routes to buses that
    // do not exist are dropped.
    data.mixer = mixerFromJson(o.value(QLatin1String("mixer")).toObject());
    repairRoutes(data.mixer, data.audioTracks);
    // Format 14: viewer guides (absent = none, what every older timeline has).
    data.guides = guides::fromJson(o.value(QLatin1String("guides")).toArray());
    data.burnIn = burnInFromJson(o.value(QLatin1String("burnIn")).toObject());
    data.outputBlanking = std::clamp(o.value(QLatin1String("outputBlanking")).toDouble(0.0), 0.0, 10.0);
    if (o.contains(QLatin1String("outputSizing")))
        data.outputSizing = paramSetFromJson(o.value(QLatin1String("outputSizing")).toObject());
    // Format 16: the timeline grade (absent = ungraded).
    if (o.contains(QLatin1String("grade")))
        data.grade = gradeFromJson(o.value(QLatin1String("grade")).toObject());
    for (const QJsonValue& v : o.value(QLatin1String("gradeGroups")).toArray()) {
        const QJsonObject go = v.toObject();
        GradeGroup g;
        g.id = quint64(std::max<qint64>(0, go.value(QLatin1String("id")).toInteger(0)));
        g.name = go.value(QLatin1String("name")).toString();
        if (go.contains(QLatin1String("pre")))
            g.pre = gradeFromJson(go.value(QLatin1String("pre")).toObject());
        if (go.contains(QLatin1String("post")))
            g.post = gradeFromJson(go.value(QLatin1String("post")).toObject());
        if (g.id != 0)
            data.gradeGroups.append(g);
    }

    QStringList notes;
    for (TrackType type : {TrackType::Video, TrackType::Audio, TrackType::Subtitle}) {
        for (TrackData& track : data.tracks(type)) {
            // A clip with absurd values cannot be shown: it is dropped, the project still opens.
            const auto bad = std::remove_if(track.clips.begin(), track.clips.end(),
                [&](const ClipData& c) {
                    const QString why = clipLimitError(c);
                    if (!why.isEmpty())
                        notes.append(QCoreApplication::translate(
                            "TimelineRepair", "A clip was removed: %1.").arg(why));
                    return !why.isEmpty();
                });
            track.clips.erase(bad, track.clips.end());
            for (ClipData& c : track.clips) {
                clampTransition(c.transitionIn, c.duration);
                clampTransition(c.transitionOut, c.duration);
                editops::clampFades(c); // a fade longer than its clip (hand-edited, old bug)
            }
        }
    }

    // Never refuse a readable timeline: repair what breaks the invariants (EditOps.h) and say so.
    editops::repairTimeline(data, &notes);
    QString why;
    if (!editops::checkInvariants(data, &why)) { // not reachable unless repairTimeline() has a gap
        if (error)
            *error = QStringLiteral("invalid timeline: %1").arg(why);
        return false;
    }
    if (!notes.isEmpty()) {
        qCWarning(lcCore).noquote() << "timeline" << data.name << "repaired on load:"
                                    << notes.join(QLatin1Char(' '));
        if (repairs)
            *repairs += notes;
    }
    out = std::move(data);
    return true;
}

// ---- Media ----

QJsonObject mediaInfoToJson(const media::MediaInfo& info)
{
    QJsonObject o {
        {QLatin1String("valid"), info.valid},
        {QLatin1String("error"), info.error},
        {QLatin1String("hasVideo"), info.hasVideo},
        {QLatin1String("hasAudio"), info.hasAudio},
        {QLatin1String("isStillImage"), info.isStillImage},
        {QLatin1String("width"), info.width},
        {QLatin1String("height"), info.height},
        {QLatin1String("rotation"), info.rotation},
        {QLatin1String("frameRate"),
            QJsonObject {{QLatin1String("num"), info.frameRate.num},
                {QLatin1String("den"), info.frameRate.den}}},
        {QLatin1String("durationUs"), qint64(info.durationUs)},
        {QLatin1String("audioChannels"), info.audioChannels},
        {QLatin1String("audioSampleRate"), info.audioSampleRate},
        {QLatin1String("videoCodec"), info.videoCodec},
        {QLatin1String("audioCodec"), info.audioCodec},
        {QLatin1String("container"), info.container},
    };
    // The shape on screen, when it is not the stored one (non-square pixels, turned phone video).
    if (info.displayWidth > 0 && info.displayHeight > 0
        && (info.displayWidth != info.width || info.displayHeight != info.height)) {
        o.insert(QLatin1String("displayWidth"), info.displayWidth);
        o.insert(QLatin1String("displayHeight"), info.displayHeight);
    }
    if (!info.startTimecode.isEmpty())
        o[QLatin1String("timecode")] = info.startTimecode;
    if (info.audioStreams.size() > 1) { // one stream is what projects without the list mean
        QJsonArray streams;
        for (const media::AudioStreamInfo& s : info.audioStreams) {
            QJsonObject so {{QLatin1String("codec"), s.codec},
                {QLatin1String("channels"), s.channels},
                {QLatin1String("sampleRate"), s.sampleRate}};
            if (!s.title.isEmpty())
                so[QLatin1String("title")] = s.title;
            if (!s.language.isEmpty())
                so[QLatin1String("language")] = s.language;
            streams.append(so);
        }
        o[QLatin1String("audioStreams")] = streams;
    }
    return o;
}

media::MediaInfo mediaInfoFromJson(const QJsonObject& o)
{
    media::MediaInfo info;
    info.valid = o.value(QLatin1String("valid")).toBool();
    info.error = o.value(QLatin1String("error")).toString();
    info.hasVideo = o.value(QLatin1String("hasVideo")).toBool();
    info.hasAudio = o.value(QLatin1String("hasAudio")).toBool();
    info.isStillImage = o.value(QLatin1String("isStillImage")).toBool();
    info.width = o.value(QLatin1String("width")).toInt();
    info.height = o.value(QLatin1String("height")).toInt();
    info.rotation = o.value(QLatin1String("rotation")).toInt();
    info.displayWidth = o.value(QLatin1String("displayWidth")).toInt();
    info.displayHeight = o.value(QLatin1String("displayHeight")).toInt();
    const QJsonObject fr = o.value(QLatin1String("frameRate")).toObject();
    info.frameRate = Rational {
        fr.value(QLatin1String("num")).toInt(0), fr.value(QLatin1String("den")).toInt(1)};
    info.durationUs = o.value(QLatin1String("durationUs")).toInteger();
    info.audioChannels = o.value(QLatin1String("audioChannels")).toInt();
    info.audioSampleRate = o.value(QLatin1String("audioSampleRate")).toInt();
    info.videoCodec = o.value(QLatin1String("videoCodec")).toString();
    info.audioCodec = o.value(QLatin1String("audioCodec")).toString();
    info.container = o.value(QLatin1String("container")).toString();
    info.startTimecode = o.value(QLatin1String("timecode")).toString();
    for (const QJsonValue& v : o.value(QLatin1String("audioStreams")).toArray()) {
        const QJsonObject so = v.toObject();
        media::AudioStreamInfo s;
        s.codec = so.value(QLatin1String("codec")).toString();
        s.channels = so.value(QLatin1String("channels")).toInt();
        s.sampleRate = so.value(QLatin1String("sampleRate")).toInt();
        s.title = so.value(QLatin1String("title")).toString();
        s.language = so.value(QLatin1String("language")).toString();
        info.audioStreams.append(s);
    }
    return info;
}

namespace {

QJsonObject metadataToJson(const MediaMetadata& m)
{
    QJsonObject o;
    auto text = [&o](const char* key, const QString& value) {
        if (!value.isEmpty())
            o[QLatin1String(key)] = value;
    };
    text("description", m.description);
    text("comments", m.comments);
    if (!m.keywords.isEmpty())
        o[QLatin1String("keywords")] = QJsonArray::fromStringList(m.keywords);
    text("scene", m.scene);
    text("shot", m.shot);
    text("take", m.take);
    text("camera", m.camera);
    text("angle", m.angle);
    if (m.goodTake)
        o[QLatin1String("goodTake")] = true;
    if (m.rating > 0)
        o[QLatin1String("rating")] = m.rating;
    return o;
}

MediaMetadata metadataFromJson(const QJsonObject& o)
{
    MediaMetadata m;
    m.description = o.value(QLatin1String("description")).toString();
    m.comments = o.value(QLatin1String("comments")).toString();
    for (const QJsonValue& k : o.value(QLatin1String("keywords")).toArray()) {
        if (const QString t = k.toString().trimmed();
            !t.isEmpty() && !m.keywords.contains(t, Qt::CaseInsensitive))
            m.keywords.append(t);
    }
    m.scene = o.value(QLatin1String("scene")).toString();
    m.shot = o.value(QLatin1String("shot")).toString();
    m.take = o.value(QLatin1String("take")).toString();
    m.camera = o.value(QLatin1String("camera")).toString();
    m.angle = o.value(QLatin1String("angle")).toString();
    m.goodTake = o.value(QLatin1String("goodTake")).toBool(false);
    m.rating = std::clamp(o.value(QLatin1String("rating")).toInt(0), 0, 5);
    return m;
}

QJsonObject creditToJson(const OnlineCredit& c)
{
    return {{QLatin1String("service"), c.service}, {QLatin1String("title"), c.title},
        {QLatin1String("author"), c.author}, {QLatin1String("authorUrl"), c.authorUrl},
        {QLatin1String("sourceUrl"), c.sourceUrl}, {QLatin1String("licenceId"), c.licenceId},
        {QLatin1String("licence"), c.licence}, {QLatin1String("licenceUrl"), c.licenceUrl},
        {QLatin1String("downloaded"), c.downloadedMs}};
}

OnlineCredit creditFromJson(const QJsonObject& o)
{
    auto text = [&o](const char* key) { return o.value(QLatin1String(key)).toString(); };
    OnlineCredit c;
    c.service = text("service");
    c.title = text("title");
    c.author = text("author");
    c.authorUrl = text("authorUrl");
    c.sourceUrl = text("sourceUrl");
    c.licenceId = text("licenceId");
    c.licence = text("licence");
    c.licenceUrl = text("licenceUrl");
    c.downloadedMs = o.value(QLatin1String("downloaded")).toInteger(0);
    return c;
}

/// Format 9 fields of an item (all optional: absent = default).
void writeItemExtras(const MediaItem& m, QJsonObject& o)
{
    if (!m.clipColor.isEmpty())
        o[QLatin1String("clipColor")] = m.clipColor;
    if (m.flags != 0)
        o[QLatin1String("flags")] = QJsonArray::fromStringList(flagIds(m.flags));
    if (!m.metadata.isEmpty())
        o[QLatin1String("metadata")] = metadataToJson(m.metadata);
    if (!m.online.isEmpty())
        o[QLatin1String("online")] = creditToJson(m.online);
    if (m.addedMs > 0)
        o[QLatin1String("added")] = m.addedMs;
    if (m.fileModifiedMs > 0)
        o[QLatin1String("modified")] = m.fileModifiedMs;
    if (!m.transcripts.isEmpty())
        o[QLatin1String("transcripts")] = transcripts::toJson(m.transcripts);
}

void readItemExtras(const QJsonObject& o, MediaItem& m)
{
    m.clipColor = o.value(QLatin1String("clipColor")).toString();
    if (!findClipColor(m.clipColor))
        m.clipColor.clear();
    QStringList flags;
    for (const QJsonValue& f : o.value(QLatin1String("flags")).toArray())
        flags.append(f.toString());
    m.flags = flagsFromIds(flags);
    m.metadata = metadataFromJson(o.value(QLatin1String("metadata")).toObject());
    m.online = creditFromJson(o.value(QLatin1String("online")).toObject());
    m.addedMs = o.value(QLatin1String("added")).toInteger(0);
    m.fileModifiedMs = o.value(QLatin1String("modified")).toInteger(0);
    m.transcripts = transcripts::fromJson(o.value(QLatin1String("transcripts")).toArray());
}

QJsonObject smartBinToJson(const SmartBin& b)
{
    QJsonArray rules;
    for (const SmartRule& r : b.rules) {
        rules.append(QJsonObject {{QLatin1String("field"), smartbins::fieldId(r.field)},
            {QLatin1String("op"), smartbins::operatorId(r.op)}, {QLatin1String("value"), r.value}});
    }
    return QJsonObject {{QLatin1String("id"), b.id}, {QLatin1String("name"), b.name},
        {QLatin1String("match"), b.matchAll ? QStringLiteral("all") : QStringLiteral("any")},
        {QLatin1String("rules"), rules}};
}

SmartBin smartBinFromJson(const QJsonObject& o)
{
    SmartBin b;
    b.id = o.value(QLatin1String("id")).toString();
    b.name = o.value(QLatin1String("name")).toString();
    b.matchAll = o.value(QLatin1String("match")).toString() != QLatin1String("any");
    for (const QJsonValue& v : o.value(QLatin1String("rules")).toArray()) {
        const QJsonObject r = v.toObject();
        SmartRule rule;
        // Rules with an unknown field or operator (a newer version) are dropped.
        if (!smartbins::fieldFromId(r.value(QLatin1String("field")).toString(), &rule.field)
            || !smartbins::operatorFromId(r.value(QLatin1String("op")).toString(), &rule.op))
            continue;
        rule.value = r.value(QLatin1String("value")).toString();
        b.rules.append(rule);
    }
    return b;
}

} // namespace

QJsonObject mediaPoolToJson(const MediaPoolState& state, const QDir& projectDir)
{
    QJsonArray bins;
    for (const Bin& b : state.bins) {
        QJsonObject bin {{QLatin1String("id"), b.id}, {QLatin1String("name"), b.name},
            {QLatin1String("parentId"), b.parentId}};
        if (!b.folder.isEmpty()) { // a bin linked to a folder (optional keys)
            bin[QLatin1String("folder")] = b.folder;
            bin[QLatin1String("folderRelative")] = projectDir.relativeFilePath(b.folder);
            bin[QLatin1String("linkId")] = b.linkId;
            if (!b.excluded.isEmpty())
                bin[QLatin1String("excluded")] = QJsonArray::fromStringList(b.excluded);
        }
        bins.append(bin);
    }
    QJsonArray items;
    for (const MediaItem& m : state.items) {
        if (m.isTimeline()) {
            // Timeline / compound clip items: no file, the info is derived from the timeline.
            QJsonObject o {{QLatin1String("id"), m.id},
                {QLatin1String("kind"),
                    m.kind == MediaItemKind::MulticamClip       ? QStringLiteral("multicam")
                        : m.kind == MediaItemKind::FusionClip   ? QStringLiteral("fusion")
                        : m.kind == MediaItemKind::CompoundClip ? QStringLiteral("compound")
                                                                : QStringLiteral("timeline")},
                {QLatin1String("timelineUid"), qint64(m.timelineUid)},
                {QLatin1String("name"), m.name}, {QLatin1String("binId"), m.binId},
                {QLatin1String("info"), mediaInfoToJson(m.info)}};
            writeItemExtras(m, o);
            items.append(o);
            continue;
        }
        QJsonObject item {{QLatin1String("id"), m.id}, {QLatin1String("path"), m.path},
            {QLatin1String("relativePath"), projectDir.relativeFilePath(m.path)},
            {QLatin1String("name"), m.name}, {QLatin1String("binId"), m.binId},
            {QLatin1String("info"), mediaInfoToJson(m.info)}};
        if (!m.attributes.isDefault())
            item[QLatin1String("attributes")] = attributesToJson(m.attributes);
        if (m.isSubclip()) {
            item[QLatin1String("subInUs")] = qint64(m.subInUs);
            item[QLatin1String("subOutUs")] = qint64(m.subOutUs);
        }
        if (m.isSubtitle()) {
            // Format 7: the captions travel with the project ([startUs, endUs, text]).
            item[QLatin1String("kind")] = QStringLiteral("subtitle");
            QJsonArray cues;
            for (const SubtitleCue& c : m.cues)
                cues.append(QJsonArray {qint64(c.startUs), qint64(c.endUs), c.text});
            item[QLatin1String("cues")] = cues;
        }
        if (m.linkSize > 0) {
            if (!m.linkSource.isEmpty() && m.linkSource != m.path) {
                item[QLatin1String("linkSource")] = m.linkSource;
                item[QLatin1String("linkSourceRelative")]
                    = projectDir.relativeFilePath(m.linkSource);
            }
            item[QLatin1String("linkSize")] = m.linkSize;
            item[QLatin1String("linkModified")] = m.linkModifiedMs;
        }
        writeItemExtras(m, item);
        items.append(item);
    }
    QJsonObject pool {{QLatin1String("bins"), bins}, {QLatin1String("items"), items}};
    if (!state.smartBins.isEmpty()) {
        QJsonArray smart;
        for (const SmartBin& b : state.smartBins)
            smart.append(smartBinToJson(b));
        pool[QLatin1String("smartBins")] = smart;
    }
    return pool;
}

MediaPoolState mediaPoolFromJson(const QJsonObject& json, const QDir& projectDir)
{
    MediaPoolState state;
    for (const QJsonValue& v : json.value(QLatin1String("bins")).toArray()) {
        const QJsonObject b = v.toObject();
        Bin bin {b.value(QLatin1String("id")).toString(), b.value(QLatin1String("name")).toString(),
            b.value(QLatin1String("parentId")).toString()};
        bin.folder = b.value(QLatin1String("folder")).toString();
        if (!bin.folder.isEmpty()) {
            // A project folder that was moved takes a linked folder inside it along.
            const QString relative = b.value(QLatin1String("folderRelative")).toString();
            if (!QFileInfo(bin.folder).isDir() && !relative.isEmpty()
                && QFileInfo(projectDir.absoluteFilePath(relative)).isDir())
                bin.folder = QDir::cleanPath(projectDir.absoluteFilePath(relative));
            bin.linkId = b.value(QLatin1String("linkId")).toString();
            for (const QJsonValue& e : b.value(QLatin1String("excluded")).toArray())
                bin.excluded.append(e.toString());
        }
        state.bins.append(bin);
    }
    for (const QJsonValue& v : json.value(QLatin1String("items")).toArray()) {
        const QJsonObject o = v.toObject();
        MediaItem m;
        m.id = o.value(QLatin1String("id")).toString();
        const QString kind = o.value(QLatin1String("kind")).toString();
        if (kind == QLatin1String("timeline") || kind == QLatin1String("compound")
            || kind == QLatin1String("multicam") || kind == QLatin1String("fusion")) {
            m.kind = kind == QLatin1String("multicam") ? MediaItemKind::MulticamClip
                : kind == QLatin1String("fusion")      ? MediaItemKind::FusionClip
                : kind == QLatin1String("compound")    ? MediaItemKind::CompoundClip
                                                       : MediaItemKind::Timeline;
            m.timelineUid = quint64(o.value(QLatin1String("timelineUid")).toInteger());
            m.name = o.value(QLatin1String("name")).toString();
            m.binId = o.value(QLatin1String("binId")).toString();
            m.info = mediaInfoFromJson(o.value(QLatin1String("info")).toObject());
            readItemExtras(o, m);
            state.items.append(m);
            continue;
        }
        m.path = o.value(QLatin1String("path")).toString();
        const QString relative = o.value(QLatin1String("relativePath")).toString();
        // media::mediaExists(): media inside a single-file project ("film.kinoklip/media/a.mp4")
        // exist although no file has that path.
        if (!media::mediaExists(m.path) && !relative.isEmpty()) {
            const QString candidate = projectDir.absoluteFilePath(relative);
            if (QFileInfo::exists(candidate))
                m.path = QFileInfo(candidate).absoluteFilePath();
        }
        // Moved media: same file name next to the project file (project folder copied or
        // media collected into it). One stat per offline item, so loading stays cheap.
        if (!media::mediaExists(m.path) && !m.path.isEmpty()) {
            const QString candidate = projectDir.filePath(QFileInfo(m.path).fileName());
            if (QFileInfo(candidate).isFile())
                m.path = QFileInfo(candidate).absoluteFilePath();
        }
        m.name = o.value(QLatin1String("name")).toString();
        m.binId = o.value(QLatin1String("binId")).toString();
        m.info = mediaInfoFromJson(o.value(QLatin1String("info")).toObject());
        m.info.path = m.path;
        if (o.contains(QLatin1String("attributes")))
            m.attributes = attributesFromJson(o.value(QLatin1String("attributes")).toObject());
        m.subInUs = std::max<qint64>(0, o.value(QLatin1String("subInUs")).toInteger());
        m.subOutUs = std::max<qint64>(0, o.value(QLatin1String("subOutUs")).toInteger());
        if (kind == QLatin1String("subtitle")) {
            m.kind = MediaItemKind::Subtitle;
            for (const QJsonValue& cv : o.value(QLatin1String("cues")).toArray()) {
                const QJsonArray a = cv.toArray();
                if (a.size() >= 3)
                    m.cues.append({a[0].toInteger(), a[1].toInteger(), a[2].toString()});
            }
        }
        m.linkSize = o.value(QLatin1String("linkSize")).toInteger(0);
        m.linkModifiedMs = o.value(QLatin1String("linkModified")).toInteger(0);
        if (m.linkSize > 0) {
            m.linkSource = o.value(QLatin1String("linkSource")).toString();
            const QString source = o.value(QLatin1String("linkSourceRelative")).toString();
            if (m.linkSource.isEmpty())
                m.linkSource = m.path;
            else if (!QFileInfo::exists(m.linkSource) && !source.isEmpty()
                && QFileInfo::exists(projectDir.absoluteFilePath(source)))
                m.linkSource = QDir::cleanPath(projectDir.absoluteFilePath(source));
        }
        readItemExtras(o, m);
        state.items.append(m);
    }
    for (const QJsonValue& v : json.value(QLatin1String("smartBins")).toArray())
        state.smartBins.append(smartBinFromJson(v.toObject()));
    return state;
}

} // namespace kk::serialization
