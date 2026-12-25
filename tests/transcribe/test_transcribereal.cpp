// SPDX-License-Identifier: GPL-3.0-or-later
// A real transcription (spec 290): the tiny Whisper model on a short public-domain speech clip.
// Runs only when KK_WHISPER_MODEL (the ggml model file) and KK_WHISPER_CLIP (a speech .wav) are
// set; CI downloads both with pinned hashes (see dev-build.yml). Otherwise the test is skipped.
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/ScriptMatch.h"
#include "core/Timeline.h"
#include "transcribe/ApplySubtitles.h"
#include "transcribe/TranscribeService.h"
#include "transcribe/WhisperModels.h"

#include <QFileInfo>
#include <QStandardPaths>
#include <QTest>

using namespace kk;
using namespace kk::transcribe;

class TestTranscribeReal : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void speechClipBecomesSubtitles()
    {
        const QString model = qEnvironmentVariable("KK_WHISPER_MODEL");
        const QString clip = qEnvironmentVariable("KK_WHISPER_CLIP");
        if (model.isEmpty() || clip.isEmpty() || !QFileInfo::exists(model) || !QFileInfo::exists(clip))
            QSKIP("KK_WHISPER_MODEL / KK_WHISPER_CLIP not set.");
        if (!whisperAvailable())
            QSKIP("This build has no speech engine.");

        Project project;
        const ImportResult r = project.importMedia({clip});
        QVERIFY(!r.importedIds.isEmpty());
        const MediaItem* item = project.mediaPool()->item(r.importedIds.first());
        QVERIFY(item);
        const Rational fps = project.timeline()->data().fps;
        ClipData c;
        c.kind = ClipKind::Media;
        c.mediaId = item->id;
        c.name = item->name;
        c.start = 0;
        c.duration = usToFrames(item->info.durationUs, fps);
        c.sourceDurationUs = item->info.durationUs;
        project.beginEdit(QStringLiteral("Audio"));
        editops::overwriteClip(project.timeline()->mutableData(), TrackRef {TrackType::Audio, 0}, c);
        project.endEdit();

        Request req;
        req.timeline = project.timeline()->data();
        req.media = makeMediaPathMap(project.mediaPool()->state());
        req.firstFrame = 0;
        req.endFrame = project.timeline()->data().duration();
        req.options.modelPath = model;
        req.options.language = QStringLiteral("en");
        const Result res = runRequest(req, nullptr, {});
        QVERIFY2(res.ok, qPrintable(res.error));
        QVERIFY(!res.transcript.segments.isEmpty());

        QString all;
        int words = 0;
        for (const Segment& s : res.transcript.segments) {
            all += s.text + QLatin1Char(' ');
            words += int(s.words.size());
        }
        qInfo().noquote() << "Transcript:" << all.trimmed();
        const QString lower = all.toLower();
        // The clip is the 1961 inaugural address excerpt "ask not what your country can do for you".
        QVERIFY2(lower.contains(QStringLiteral("country")), qPrintable(all));
        QVERIFY2(lower.contains(QStringLiteral("ask")), qPrintable(all));
        QVERIFY(words > 10);

        // The same recording against its script (spec 390).
        script::Source source;
        source.mediaId = item->id;
        source.durationUs = item->info.durationUs;
        for (const Segment& s : res.transcript.segments) {
            for (const Word& w : s.words)
                source.words.append({w.text, w.startUs, w.endUs});
        }
        const QStringList lines {QStringLiteral("Ask not what your country can do for you."),
            QStringLiteral("Ask what you can do for your country."),
            QStringLiteral("The moon is made of green cheese.")};
        const auto takes = script::matchTakes(lines, {source});
        QVERIFY2(!takes[0].isEmpty(), qPrintable(all));
        QVERIFY2(!takes[1].isEmpty(), qPrintable(all));
        QVERIFY(takes[2].isEmpty());
        QVERIFY(takes[0][0].lastWord < takes[1][0].firstWord);

        const size_t before = project.timeline()->data().subtitleTracks.size();
        const quint64 first = addSubtitleTrackFromTranscript(
            &project, res.transcript, LayoutOptions {}, 0, QStringLiteral("Create Subtitles"));
        QVERIFY(first != 0);
        QCOMPARE(project.timeline()->data().subtitleTracks.size(), before + 1);
    }
};

QTEST_MAIN(TestTranscribeReal)
#include "test_transcribereal.moc"
