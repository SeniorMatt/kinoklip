// SPDX-License-Identifier: GPL-3.0-or-later
// EdlImport — CMX3600 edit decision lists (spec 346): cuts, dissolves, wipes, M2 speed lines,
// freeze frames, clip names, locators and the marker lists Resolve writes. The comment forms
// follow OpenTimelineIO's cmx_3600 adapter (Apache-2.0).
#include "core/AudioTransitions.h"
#include "core/EffectRegistry.h"
#include "export/ImportTransitions.h"
#include "export/TimelineBuilder.h"
#include "export/TimelineFile.h"

#include <QColor>
#include <QCoreApplication>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringDecoder>

#include <algorithm>
#include <cmath>

namespace kk::timelinefile {

namespace {

QString said(const char* text)
{
    return QCoreApplication::translate("kk::TimelineFile", text);
}

/// "HH:MM:SS:FF" (';' before the frames = drop frame).
struct Timecode
{
    int h = 0, m = 0, s = 0, f = 0;

    [[nodiscard]] int64_t frames(int rate, bool drop) const
    {
        int64_t total = (int64_t(h) * 3600 + m * 60 + s) * rate + f;
        if (drop) {
            const int skipped = rate / 15; // 2 at 29.97, 4 at 59.94
            const int64_t minutes = int64_t(h) * 60 + m;
            total -= skipped * (minutes - minutes / 10);
        }
        return total;
    }
};

struct Line
{
    int number = 0;
    QString reel;
    QString channel;
    QString edit; ///< "C", "D", "W001", "K", ...
    int length = 0; ///< frames of a dissolve or wipe
    Timecode srcIn, srcOut, recIn, recOut;
};

struct Event
{
    std::vector<Line> lines; ///< one, or the outgoing cut and the incoming transition
    QString fromName, toName, file;
    QString m2Reel;
    std::optional<double> m2Speed; ///< frames per second
    bool freeze = false;
    bool disabled = false;
    int videoTrack = 0;
    std::vector<Marker> locators; ///< frame unset
    std::vector<std::optional<Timecode>> locatorTimes;
};

bool parseTimecode(const QString& text, Timecode* out)
{
    static const QRegularExpression re(
        QStringLiteral("^(\\d{1,2})[:;](\\d\\d)[:;](\\d\\d)[:;.](\\d\\d\\d?)$"));
    const QRegularExpressionMatch m = re.match(text);
    if (!m.hasMatch())
        return false;
    *out = {m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt(),
        m.captured(4).toInt()};
    return true;
}

bool parseLine(const QStringList& fields, Line* line)
{
    if (fields.size() < 8)
        return false;
    bool ok = false;
    line->number = fields[0].toInt(&ok);
    if (!ok)
        return false;
    // Reel names may hold spaces: the four timecodes are the last fields.
    const qsizetype n = fields.size();
    if (!parseTimecode(fields[n - 4], &line->srcIn) || !parseTimecode(fields[n - 3], &line->srcOut)
        || !parseTimecode(fields[n - 2], &line->recIn)
        || !parseTimecode(fields[n - 1], &line->recOut))
        return false;
    qsizetype i = n - 5;
    int length = 0;
    const int number = fields[i].toInt(&ok);
    if (ok) {
        length = number;
        --i;
    }
    if (i < 3)
        return false;
    line->edit = fields[i].toUpper();
    line->channel = fields[i - 1].toUpper();
    line->reel = fields.mid(1, i - 2).join(QLatin1Char(' '));
    line->length = length;
    return true;
}

QColor markerColor(const QString& name)
{
    QString color = name.toUpper();
    color.remove(QStringLiteral("RESOLVECOLOR"));
    if (color == QLatin1String("FUCHSIA") || color == QLatin1String("ROSE"))
        color = QStringLiteral("MAGENTA");
    return otio::markerColorFromOtio(color);
}

/// Reads one comment line of @p event; false if it says nothing Kinoklip reads.
bool readComment(const QString& line, Event& event, QString* report)
{
    static const QRegularExpression keyed(QStringLiteral("^\\*\\s*([A-Z_ ]+?)\\s*:\\s*(.*)$"),
        QRegularExpression::CaseInsensitiveOption);
    // "|C:ResolveColorBlue |M:Marker 1 |D:1" (Resolve's marker lists)
    if (line.contains(QLatin1String("|M:"))) {
        static const QRegularExpression resolve(
            QStringLiteral("^(.*?)\\s*\\|C:(\\S+)\\s*\\|M:(.*?)\\s*\\|D:(\\d+)"));
        const QRegularExpressionMatch m = resolve.match(line);
        if (!m.hasMatch())
            return false;
        Marker marker;
        marker.note = m.captured(1).trimmed();
        marker.name = m.captured(3);
        marker.duration = std::max(1, m.captured(4).toInt());
        if (const QColor c = markerColor(m.captured(2)); c.isValid())
            marker.color = c;
        event.locators.push_back(marker);
        event.locatorTimes.push_back({});
        return true;
    }
    const QString upper = line.toUpper();
    if (upper.startsWith(QLatin1String("M2"))) {
        const QStringList f = line.simplified().split(QLatin1Char(' '));
        bool ok = false;
        const double speed = f.size() >= 3 ? f[f.size() - 2].toDouble(&ok) : 0.0;
        if (!ok)
            return false;
        event.m2Reel = f.value(1);
        event.m2Speed = speed;
        return true;
    }
    if (upper.startsWith(QLatin1Char('*')) && upper.contains(QLatin1String("FREEZE FRAME"))) {
        event.freeze = true;
        return true;
    }
    if (upper.startsWith(QLatin1String("* CLIP DISABLED"))) {
        event.disabled = true;
        return true;
    }
    if (upper.startsWith(QLatin1String("* SPEED RAMP"))) {
        *report = said("speed ramp (written in the file as its average speed)");
        return true;
    }
    if (upper.startsWith(QLatin1String("SPLIT"))) {
        *report = said("split audio / video delay");
        return true;
    }
    if (upper.contains(QLatin1String("ASC_SOP")) || upper.contains(QLatin1String("ASC_SAT"))) {
        *report = said("color correction (ASC CDL)");
        return true;
    }
    const QRegularExpressionMatch m = keyed.match(line);
    if (!m.hasMatch())
        return false;
    const QString key = m.captured(1).toUpper();
    const QString value = m.captured(2).trimmed();
    if (key == QLatin1String("FROM CLIP NAME")) {
        event.fromName = value;
    } else if (key == QLatin1String("TO CLIP NAME")) {
        event.toName = value;
    } else if (key == QLatin1String("SOURCE FILE") || key == QLatin1String("FROM FILE")
        || key == QLatin1String("FROM CLIP")) {
        event.file = value;
    } else if (key == QLatin1String("VIDEO TRACK")) {
        event.videoTrack = std::clamp(value.mid(1).toInt() - 1, 0, 99);
    } else if (key == QLatin1String("LOC")) {
        // "01:00:01:14 RED     name"
        const QStringList f = value.simplified().split(QLatin1Char(' '));
        Timecode at;
        if (f.isEmpty() || !parseTimecode(f[0], &at))
            return false;
        Marker marker;
        const QColor c = markerColor(f.value(1));
        if (c.isValid())
            marker.color = c;
        marker.name = f.mid(c.isValid() ? 2 : 1).join(QLatin1Char(' '));
        event.locators.push_back(marker);
        event.locatorTimes.push_back(at);
    } else if (key == QLatin1String("COMMENT") && !event.locators.empty()) {
        event.locators.back().note = value;
    } else {
        return false;
    }
    return true;
}

/// The tracks a channel code names: {type, lane}.
std::vector<std::pair<TrackType, int>> tracksOf(const QString& channel, int videoTrack)
{
    std::vector<std::pair<TrackType, int>> out;
    const bool both = channel == QLatin1String("B");
    QStringList parts = channel.split(QLatin1Char('/'));
    for (const QString& p : std::as_const(parts)) {
        if (p == QLatin1String("V") || both)
            out.push_back({TrackType::Video, videoTrack});
        if (p == QLatin1String("A") || p == QLatin1String("A1") || both)
            out.push_back({TrackType::Audio, 0});
        else if (p == QLatin1String("AA")) {
            out.push_back({TrackType::Audio, 0});
            out.push_back({TrackType::Audio, 1});
        } else if (p.size() > 1 && p.startsWith(QLatin1Char('A'))) {
            out.push_back({TrackType::Audio, std::clamp(p.mid(1).toInt() - 1, 0, 99)});
        }
    }
    return out;
}

bool isBlack(const QString& reel)
{
    return reel.compare(QLatin1String("BL"), Qt::CaseInsensitive) == 0
        || reel.compare(QLatin1String("BLACK"), Qt::CaseInsensitive) == 0;
}

} // namespace

otio::TimelineImport readEdl(const QByteArray& bytes, const otio::ImportOptions& options)
{
    otio::TimelineImport result;
    QStringDecoder utf8(QStringDecoder::Utf8);
    QString text = utf8(bytes);
    if (utf8.hasError())
        text = QString::fromLatin1(bytes);

    TimelineBuilder builder(options, result);
    QString title;
    bool drop = false;
    std::vector<Event> events;
    static const QRegularExpression newline(QStringLiteral("[\\r\\n]+"));
    const QStringList rows = text.split(newline, Qt::SkipEmptyParts);
    for (const QString& raw : rows) {
        const QString row = raw.trimmed();
        if (row.isEmpty())
            continue;
        if (row.startsWith(QLatin1String("TITLE:"))) {
            title = row.mid(6).trimmed();
            continue;
        }
        if (row.startsWith(QLatin1String("FCM:"))) {
            drop = drop || (row.contains(QLatin1String("DROP"), Qt::CaseInsensitive)
                                  && !row.contains(QLatin1String("NON"), Qt::CaseInsensitive));
            continue;
        }
        Line line;
        if (row[0].isDigit()
            && parseLine(row.simplified().split(QLatin1Char(' ')), &line)) {
            // The second line of a transition repeats the event number.
            const bool second = !events.empty() && events.back().lines.size() == 1
                && events.back().lines.front().number == line.number && line.edit != "C"
                && events.back().lines.front().channel == line.channel;
            if (!second)
                events.emplace_back();
            events.back().lines.push_back(line);
            continue;
        }
        QString report;
        if (events.empty() || !readComment(row, events.back(), &report))
            builder.skip(row[0].isDigit() ? said("event line that could not be read")
                                          : said("comment line"));
        else if (!report.isEmpty())
            builder.skip(report);
    }
    if (events.empty()) {
        result.error = said("This is not an EDL: no events were found.");
        return result;
    }

    // ---- Frame rate: the file has none ----
    int highest = 0;
    int64_t firstRecordHour = 99;
    for (const Event& e : events) {
        for (const Line& l : e.lines) {
            highest = std::max({highest, l.srcIn.f, l.srcOut.f, l.recIn.f, l.recOut.f});
            firstRecordHour = std::min<int64_t>(firstRecordHour, l.recIn.h);
        }
    }
    int rate = int(std::lround(builder.fps.toDouble()));
    if (drop && rate != 30 && rate != 60) {
        rate = highest >= 30 ? 60 : 30;
        builder.fps = Rational {rate * 1000, 1001};
    } else if (highest >= rate) {
        for (const int standard : {24, 25, 30, 48, 50, 60, 100, 120}) {
            if (standard > highest) {
                rate = standard;
                break;
            }
        }
        rate = std::max(rate, highest + 1);
        builder.fps = Rational {rate, 1};
        builder.skip(said("frame rate not stored in an EDL (%1 fps assumed)").arg(rate));
    }
    const int64_t origin = Timecode {int(firstRecordHour), 0, 0, 0}.frames(rate, drop);

    // ---- Events ----
    const bool markerList = std::all_of(events.begin(), events.end(), [](const Event& e) {
        return !e.locators.empty() && e.fromName.isEmpty() && e.file.isEmpty()
            && e.lines.size() == 1;
    });
    // Source timecodes of a file start at its own hour (tapes, camera files): the whole hours
    // of the earliest use are the base while the file is not there to tell.
    QHash<QString, int> baseHour;
    const auto keyOf = [](const Event& e, const Line& l, bool incoming) {
        const QString name = incoming && !e.toName.isEmpty() ? e.toName : e.fromName;
        if (!e.file.isEmpty() && e.lines.size() == 1)
            return e.file;
        return name.isEmpty() ? l.reel : name;
    };
    for (const Event& e : events) {
        const Line& l = e.lines.back();
        const QString key = keyOf(e, l, e.lines.size() > 1);
        const auto it = baseHour.find(key);
        if (it == baseHour.end())
            baseHour.insert(key, l.srcIn.h);
        else
            *it = std::min(*it, l.srcIn.h);
    }

    std::vector<PlacedItem> items;
    quint64 links = 0;
    // A file that is not there must still be long enough for the dissolves that run past a cut.
    int handles = 0;
    for (const Event& e : events)
        handles = std::max(handles, e.lines.back().length);
    for (const Event& e : events) {
        const Line& line = e.lines.back(); // the incoming clip of a transition
        const bool transition = line.edit != QLatin1String("C");
        const int64_t recIn = line.recIn.frames(rate, drop) - origin;
        const int64_t recOut = line.recOut.frames(rate, drop) - origin;
        for (size_t i = 0; i < e.locators.size(); ++i) {
            Marker m = e.locators[i];
            m.frame = e.locatorTimes[i] ? e.locatorTimes[i]->frames(rate, drop) - origin : recIn;
            builder.addMarker(m);
        }
        if (markerList && recOut - recIn <= 1)
            continue;

        TransitionData wanted;
        if (transition && line.length > 0) {
            QString type = QStringLiteral("cross_dissolve");
            QVariantMap settings;
            if (line.edit.startsWith(QLatin1Char('W'))) {
                if (const auto known = transitionByWipeCode(line.edit.mid(1).toInt())) {
                    type = known->type;
                    settings = known->settings;
                } else {
                    type = QStringLiteral("wipe");
                    builder.skip(
                        said("wipe pattern %1 (imported as a plain wipe)").arg(line.edit));
                }
            } else if (line.edit != QLatin1String("D")) {
                builder.skip(said("key edit %1 (imported as a cut)").arg(line.edit));
                type.clear();
            }
            if (!type.isEmpty()) {
                wanted = EffectRegistry::instance().createTransition(type, line.length);
                applyTransitionSettings(wanted, settings);
                wanted.alignment = TransitionAlignment::StartOnCut;
            }
        }
        const bool hasTransition = transition && line.length > 0 && !wanted.type.isEmpty()
            && (line.edit == QLatin1String("D") || line.edit.startsWith(QLatin1Char('W')));

        const std::vector<std::pair<TrackType, int>> tracks = tracksOf(line.channel, e.videoTrack);
        if (tracks.empty()) {
            builder.skip(said("event on channel \"%1\"").arg(line.channel));
            continue;
        }
        if (isBlack(line.reel)) {
            // Black is a gap; a dissolve into it fades the clip before it out.
            if (hasTransition) {
                for (const auto& [type, lane] : tracks) {
                    for (auto it = items.rbegin(); it != items.rend(); ++it) {
                        if (it->type != type || it->lane != lane)
                            continue;
                        if (it->clip.end() == recIn) {
                            it->clip.duration += line.length;
                            TransitionData out = wanted;
                            if (type == TrackType::Audio)
                                out = EffectRegistry::instance().createTransition(
                                    audiotransitions::defaultId(), line.length);
                            out.alignment = TransitionAlignment::EndOnCut;
                            it->out = out;
                        }
                        break;
                    }
                }
            }
            continue;
        }

        ClipData clip;
        clip.name = transition && !e.toName.isEmpty() ? e.toName : e.fromName;
        if (clip.name.isEmpty())
            clip.name = line.reel;
        clip.enabled = !e.disabled;
        clip.start = recIn;
        clip.duration = recOut - recIn;
        if (e.freeze) {
            clip.speed = 0.0;
        } else if (e.m2Speed) {
            clip.speed = *e.m2Speed / builder.fps.toDouble();
            if (std::abs(clip.speed - 1.0) < 0.002)
                clip.speed = 1.0;
        } else {
            const int64_t length
                = line.srcOut.frames(rate, drop) - line.srcIn.frames(rate, drop);
            if (std::abs(length - clip.duration) > 1)
                builder.skip(said("speed change without an M2 line (imported at 100 %)"));
        }
        const QString key = keyOf(e, line, transition);
        const int hour = baseHour.value(key);
        const double base = Timecode {hour, 0, 0, 0}.frames(rate, drop) / builder.fps.toDouble();
        const double source = line.srcIn.frames(rate, drop) / builder.fps.toDouble();

        const QString file = e.lines.size() == 1 ? e.file : QString();
        otio::MediaRef ref;
        ref.path = localMediaPath(file.isEmpty() ? clip.name : file, options.baseDir);
        ref.name = clip.name;
        ref.frameRate = builder.fps;
        const double used = (source - base)
            + (std::abs(clip.speed) * clip.duration + handles) / builder.fps.toDouble();
        ref.durationUs = int64_t(std::llround(used * 1e6));
        clip.mediaId = QStringLiteral("file:") + ref.path;
        // A found file says its own start timecode; otherwise times count from the hour.
        clip.sourceInUs = int64_t(std::llround(source * 1e6));
        if (hour > 0 && !QFileInfo::exists(ref.path))
            builder.skip(said("source timecodes of missing files (counted from the full hour)"));

        const quint64 link = tracks.size() > 1 ? ++links : 0;
        for (const auto& [type, lane] : tracks) {
            PlacedItem item {type, lane, clip, link, {}, {}};
            if (hasTransition) {
                item.in = type == TrackType::Audio ? EffectRegistry::instance().createTransition(
                                                         audiotransitions::defaultId(), line.length)
                                                   : wanted;
                item.in->alignment = TransitionAlignment::StartOnCut;
            }
            builder.addMedia(clip.mediaId, ref, type, int64_t(std::llround(base * 1e6)));
            items.push_back(std::move(item));
        }
    }
    for (PlacedItem& item : items)
        builder.addItem(std::move(item));
    result.ok = builder.finish(title, 0, 0, origin);
    return result;
}

} // namespace kk::timelinefile
