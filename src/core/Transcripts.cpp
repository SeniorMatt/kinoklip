// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Transcripts.h"

#include <QJsonObject>

#include <algorithm>
#include <cstdlib>

namespace kk::transcripts {

bool isStale(const MediaTranscript& t, qint64 modifiedMs, int64_t durationUs)
{
    // Two seconds: the time resolution of the coarsest file systems (FAT).
    if (t.fileModifiedMs > 0 && modifiedMs > 0 && std::llabs(t.fileModifiedMs - modifiedMs) > 2000)
        return true;
    return t.mediaDurationUs > 0 && durationUs > 0
        && std::llabs(t.mediaDurationUs - durationUs) > 100'000;
}

QJsonArray toJson(const QVector<MediaTranscript>& list)
{
    QJsonArray out;
    for (const MediaTranscript& t : list) {
        // Words as [startUs, endUs, "text"]: a long interview has tens of thousands.
        QJsonArray words;
        for (const TranscriptWord& w : t.words)
            words.append(QJsonArray {qint64(w.startUs), qint64(w.endUs), w.text});
        out.append(QJsonObject {{QLatin1String("stream"), t.audioStream},
            {QLatin1String("language"), t.language},
            {QLatin1String("modified"), t.fileModifiedMs},
            {QLatin1String("duration"), qint64(t.mediaDurationUs)},
            {QLatin1String("words"), words}});
    }
    return out;
}

QVector<MediaTranscript> fromJson(const QJsonArray& array)
{
    QVector<MediaTranscript> list;
    for (const QJsonValue& v : array) {
        const QJsonObject o = v.toObject();
        MediaTranscript t;
        t.audioStream = std::max(0, o.value(QLatin1String("stream")).toInt());
        t.language = o.value(QLatin1String("language")).toString();
        t.fileModifiedMs = o.value(QLatin1String("modified")).toInteger(0);
        t.mediaDurationUs = o.value(QLatin1String("duration")).toInteger(0);
        const QJsonArray words = o.value(QLatin1String("words")).toArray();
        t.words.reserve(words.size());
        for (const QJsonValue& wv : words) {
            const QJsonArray a = wv.toArray();
            if (a.size() < 3)
                continue;
            TranscriptWord w {a[2].toString(), a[0].toInteger(), a[1].toInteger()};
            if (!w.text.isEmpty() && w.endUs >= w.startUs)
                t.words.append(w);
        }
        std::stable_sort(t.words.begin(), t.words.end(),
            [](const TranscriptWord& a, const TranscriptWord& b) { return a.startUs < b.startUs; });
        list.append(t);
    }
    return list;
}

} // namespace kk::transcripts
