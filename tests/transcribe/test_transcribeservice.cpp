// SPDX-License-Identifier: GPL-3.0-or-later
// Subtitles from Audio (spec 290): the audio is mixed and resampled to 16 kHz mono, handed to the
// engine (a fake here), can be cancelled, and the result becomes one undo step that is saved with
// the project, word times included.
#include "core/CaptionAnimation.h"
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Subtitles.h"
#include "core/Timeline.h"
#include "media/WavWriter.h"
#include "transcribe/ApplySubtitles.h"
#include "transcribe/AudioPrep.h"
#include "transcribe/TranscribeService.h"

#include <QSignalSpy>
#include <QThread>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>

#include <cmath>
#include <memory>

using namespace kk;
using namespace kk::transcribe;

namespace {

/// What the fake engine saw and what it answers.
struct FakeState
{
    size_t samples = 0;
    int calls = 0;
    BackendOptions options;
    bool blockUntilCancelled = false;
    bool fail = false;
    Transcript answer;
};

class FakeBackend : public Backend
{
public:
    explicit FakeBackend(FakeState* s)
        : m_s(s)
    {
    }
    bool transcribe(const std::vector<float>& pcm, const BackendOptions& options,
        const std::atomic<bool>* cancel, const std::function<void(double)>& progress,
        Transcript* out, QString* error) override
    {
        m_s->samples = pcm.size();
        m_s->options = options;
        ++m_s->calls;
        if (progress)
            progress(0.5);
        if (m_s->blockUntilCancelled) {
            while (!(cancel && cancel->load()))
                QThread::msleep(5);
            return false;
        }
        if (m_s->fail) {
            *error = QStringLiteral("fake failure");
            return false;
        }
        *out = m_s->answer;
        return true;
    }

private:
    FakeState* m_s;
};

Transcript twoLines()
{
    Transcript tr;
    tr.language = QStringLiteral("en");
    Segment a;
    a.startUs = 100'000;
    a.endUs = 900'000;
    a.text = QStringLiteral("Hello world");
    a.words = {{"Hello", 100'000, 500'000}, {"world", 500'000, 900'000}};
    Segment b;
    b.startUs = 5'000'000;
    b.endUs = 5'800'000;
    b.text = QStringLiteral("Second line");
    b.words = {{"Second", 5'000'000, 5'400'000}, {"line", 5'400'000, 5'800'000}};
    tr.segments = {a, b};
    return tr;
}

struct Fixture
{
    Project project;
    QTemporaryDir dir;
    FakeState state;

    explicit Fixture(Rational fps = {25, 1}) { project.timeline()->mutableData().fps = fps; }

    BackendFactory factory()
    {
        return [this] { return std::unique_ptr<Backend>(new FakeBackend(&state)); };
    }

    /// A tone of @p seconds in the pool and on A1 at frame 0. Returns its length in frames.
    int64_t placeAudio(double seconds, double amplitude = 0.4)
    {
        const QString path = dir.filePath(QStringLiteral("speech.wav"));
        media::WavWriter w;
        if (!w.open(path, 48000, 1, 16))
            return 0;
        std::vector<float> block(48000);
        const int whole = int(std::ceil(seconds));
        for (int s = 0; s < whole; ++s) {
            for (int i = 0; i < 48000; ++i)
                block[size_t(i)] = float(amplitude * std::sin(2.0 * M_PI * 440.0 * i / 48000.0));
            w.write(block.data(), 48000);
        }
        w.close();
        const ImportResult r = project.importMedia({path});
        if (r.importedIds.isEmpty())
            return 0;
        const MediaItem* item = project.mediaPool()->item(r.importedIds.first());
        ClipData clip;
        clip.kind = ClipKind::Media;
        clip.mediaId = item->id;
        clip.name = item->name;
        clip.start = 0;
        clip.duration = usToFrames(int64_t(seconds * 1e6), project.timeline()->data().fps);
        clip.sourceDurationUs = item->info.durationUs;
        project.beginEdit(QStringLiteral("Audio"));
        editops::overwriteClip(
            project.timeline()->mutableData(), TrackRef {TrackType::Audio, 0}, clip);
        project.endEdit();
        return clip.duration;
    }

    Request request(int64_t first, int64_t end)
    {
        Request r;
        r.timeline = project.timeline()->data();
        r.media = makeMediaPathMap(project.mediaPool()->state());
        r.firstFrame = first;
        r.endFrame = end;
        r.factory = factory();
        r.options.language = QStringLiteral("en");
        return r;
    }
};

} // namespace

class TestTranscribeService : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void resamplerKeepsLengthAndLevel()
    {
        Resampler48to16 r;
        std::vector<float> in(2 * 48000), out;
        for (int i = 0; i < 48000; ++i) {
            const float v = float(0.5 * std::sin(2.0 * M_PI * 1000.0 * i / 48000.0));
            in[size_t(2 * i)] = v;
            in[size_t(2 * i + 1)] = v;
        }
        r.push(in.data(), 48000, out);
        r.finish(out);
        QVERIFY(std::abs(int(out.size()) - 16000) <= 64);
        double sum = 0;
        for (size_t i = 2000; i < 14000; ++i)
            sum += double(out[i]) * out[i];
        const double rms = std::sqrt(sum / 12000.0);
        QVERIFY2(std::abs(rms - 0.5 / std::sqrt(2.0)) < 0.03, qPrintable(QString::number(rms)));
    }

    void resamplerRemovesWhatCannotBeRepresented()
    {
        Resampler48to16 r;
        std::vector<float> in(2 * 48000), out;
        for (int i = 0; i < 48000; ++i) { // 15 kHz is above the new Nyquist limit of 8 kHz
            const float v = float(0.5 * std::sin(2.0 * M_PI * 15000.0 * i / 48000.0));
            in[size_t(2 * i)] = v;
            in[size_t(2 * i + 1)] = v;
        }
        r.push(in.data(), 48000, out);
        double peak = 0;
        for (size_t i = 2000; i < out.size(); ++i)
            peak = std::max(peak, double(std::abs(out[i])));
        QVERIFY2(peak < 0.05, qPrintable(QString::number(peak)));
    }

    void wholeTimelineIsHandedOverAt16kHz()
    {
        Fixture f;
        const int64_t frames = f.placeAudio(3.0);
        QVERIFY(frames > 0);
        f.state.answer = twoLines();
        const Result res = runRequest(f.request(0, frames), nullptr, {});
        QVERIFY2(res.ok, qPrintable(res.error));
        QCOMPARE(f.state.calls, 1);
        QVERIFY(std::abs(int(f.state.samples) - 3 * 16000) <= 800);
        QCOMPARE(f.state.options.language, QStringLiteral("en"));
        QCOMPARE(res.transcript.segments.size(), 2);
    }

    void inOutRangeIsAllThatIsHeard()
    {
        Fixture f;
        f.placeAudio(4.0);
        f.state.answer = twoLines();
        const Result res = runRequest(f.request(25, 50), nullptr, {}); // 1 s at 25 fps
        QVERIFY2(res.ok, qPrintable(res.error));
        QVERIFY(std::abs(int(f.state.samples) - 16000) <= 400);
    }

    void rangeLengthFollowsTheFrameRate()
    {
        for (const Rational fps : {Rational {24, 1}, Rational {30000, 1001}, Rational {60, 1}}) {
            Fixture f(fps);
            const int64_t frames = f.placeAudio(4.0);
            QVERIFY(frames > 0);
            f.state.answer = twoLines();
            const int64_t oneSecond = usToFrames(1'000'000, fps);
            const Result res = runRequest(f.request(oneSecond, 3 * oneSecond), nullptr, {});
            QVERIFY2(res.ok, qPrintable(res.error));
            const double expected = 2.0 * 16000;
            QVERIFY2(std::abs(double(f.state.samples) - expected) < 16000.0 * 0.1,
                qPrintable(QStringLiteral("%1 fps: %2 samples").arg(fps.toDouble()).arg(f.state.samples)));
        }
    }

    void onlyTheChosenAudioTracksAreHeard()
    {
        Fixture f;
        f.placeAudio(2.0);
        f.project.beginEdit(QStringLiteral("Track"));
        editops::addTrack(f.project.timeline()->mutableData(), TrackType::Audio);
        f.project.endEdit();
        const TimelineData onlyA2 = onlyAudioTracks(f.project.timeline()->data(), QSet<int> {1});
        QVERIFY(onlyA2.audioTracks[0].clips.empty());
        const TimelineData onlyA1 = onlyAudioTracks(f.project.timeline()->data(), QSet<int> {0});
        QVERIFY(!onlyA1.audioTracks[0].clips.empty());
        Request r = f.request(0, 50);
        r.audioTracks = {1};
        f.state.answer = twoLines();
        const Result res = runRequest(r, nullptr, {});
        QVERIFY(!res.ok); // nothing on A2: nothing to listen to
        QCOMPARE(f.state.calls, 0);
        QVERIFY(!res.error.isEmpty());
    }

    void soloAndMuteDoNotOverrideTheTrackChoice()
    {
        Fixture f;
        f.placeAudio(2.0);
        f.project.beginEdit(QStringLiteral("Track"));
        editops::addTrack(f.project.timeline()->mutableData(), TrackType::Audio);
        f.project.timeline()->mutableData().audioTracks[0].solo = true;
        f.project.timeline()->mutableData().audioTracks[1].muted = true;
        f.project.endEdit();
        const TimelineData onlyA2 = onlyAudioTracks(f.project.timeline()->data(), QSet<int> {1});
        QVERIFY(!onlyA2.audioTracks[0].solo);
        QVERIFY(!onlyA2.audioTracks[1].muted);
        // All tracks: the mix is left as the user set it.
        const TimelineData all = onlyAudioTracks(f.project.timeline()->data(), QSet<int> {});
        QVERIFY(all.audioTracks[0].solo && all.audioTracks[1].muted);
    }

    void soundTagsAreNotSubtitles()
    {
        Transcript tr;
        for (const char* t : {"[Music]", "(applause)", "\u266a \u266a", "Hello there", "(he said) hi"}) {
            Segment s;
            s.text = QString::fromUtf8(t);
            tr.segments.append(s);
        }
        dropNonSpeech(&tr);
        QCOMPARE(tr.segments.size(), 2);
        QCOMPARE(tr.segments[0].text, QStringLiteral("Hello there"));
        QCOMPARE(tr.segments[1].text, QStringLiteral("(he said) hi"));
    }

    void silenceAndEmptyTimelinesAreReported()
    {
        Fixture f;
        Result res = runRequest(f.request(0, 50), nullptr, {});
        QVERIFY(!res.ok && !res.cancelled && !res.error.isEmpty());
        f.placeAudio(2.0, 0.0);
        res = runRequest(f.request(0, 50), nullptr, {});
        QVERIFY(!res.ok && !res.cancelled && !res.error.isEmpty());
        QCOMPARE(f.state.calls, 0);
    }

    void engineFailureIsReported()
    {
        Fixture f;
        f.placeAudio(2.0);
        f.state.fail = true;
        const Result res = runRequest(f.request(0, 50), nullptr, {});
        QVERIFY(!res.ok && !res.cancelled);
        QCOMPARE(res.error, QStringLiteral("fake failure"));
    }

    void progressGoesForwardToOne()
    {
        Fixture f;
        f.placeAudio(2.0);
        f.state.answer = twoLines();
        QVector<double> seen;
        const Result res = runRequest(f.request(0, 50), nullptr, [&](double v) { seen << v; });
        QVERIFY(res.ok);
        QVERIFY(!seen.isEmpty());
        for (int i = 1; i < seen.size(); ++i)
            QVERIFY(seen[i] >= seen[i - 1] - 1e-9);
        QCOMPARE(seen.last(), 1.0);
    }

    void cancelStopsTheService()
    {
        Fixture f;
        f.placeAudio(2.0);
        f.state.blockUntilCancelled = true;
        TranscribeService service;
        QSignalSpy done(&service, &TranscribeService::finished);
        QVERIFY(service.start(f.request(0, 50)));
        QVERIFY(service.running());
        QVERIFY(!service.start(f.request(0, 50))); // one job at a time
        QTRY_COMPARE_WITH_TIMEOUT(f.state.calls, 1, 20000);
        service.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 20000);
        const Result res = done.first().first().value<Result>();
        QVERIFY(res.cancelled);
        QVERIFY(!res.ok);
        QVERIFY(res.transcript.segments.isEmpty());
        QVERIFY(!service.running());
    }

    void serviceFinishesWithTheTranscript()
    {
        Fixture f;
        f.placeAudio(2.0);
        f.state.answer = twoLines();
        TranscribeService service;
        QSignalSpy done(&service, &TranscribeService::finished);
        QVERIFY(service.start(f.request(0, 50)));
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 20000);
        const Result res = done.first().first().value<Result>();
        QVERIFY2(res.ok, qPrintable(res.error));
        QCOMPARE(res.transcript.segments.size(), 2);
    }

    void trackIsOneUndoStep()
    {
        Fixture f;
        f.placeAudio(8.0);
        const int before = f.project.undoStack()->count();
        const size_t tracksBefore = f.project.timeline()->data().subtitleTracks.size();
        int index = -1;
        const quint64 first = addSubtitleTrackFromTranscript(
            &f.project, twoLines(), LayoutOptions {}, 0, QStringLiteral("Create Subtitles"), &index);
        QVERIFY(first != 0);
        QCOMPARE(f.project.undoStack()->count(), before + 1);
        const TimelineData& d = f.project.timeline()->data();
        QCOMPARE(d.subtitleTracks.size(), tracksBefore + 1);
        QCOMPARE(d.subtitleTracks[size_t(index)].clips.size(), size_t(2));
        QCOMPARE(d.subtitleTracks[size_t(index)].language, QStringLiteral("en"));
        f.project.undoStack()->undo();
        QCOMPARE(f.project.timeline()->data().subtitleTracks.size(), tracksBefore);
        f.project.undoStack()->redo();
        QCOMPARE(f.project.timeline()->data().subtitleTracks.size(), tracksBefore + 1);
    }

    void emptyTranscriptChangesNothing()
    {
        Fixture f;
        f.placeAudio(2.0);
        const int before = f.project.undoStack()->count();
        QCOMPARE(addSubtitleTrackFromTranscript(
                     &f.project, Transcript {}, LayoutOptions {}, 0, QStringLiteral("x")),
            quint64(0));
        QCOMPARE(f.project.undoStack()->count(), before);
    }

    void captionsStartAtTheRangeStart()
    {
        Fixture f;
        f.placeAudio(8.0);
        int index = -1;
        QVERIFY(addSubtitleTrackFromTranscript(
            &f.project, twoLines(), LayoutOptions {}, 50, QStringLiteral("x"), &index));
        const TrackData& t = f.project.timeline()->data().subtitleTracks[size_t(index)];
        QVERIFY(t.clips[0].start >= 50);
        QVERIFY(t.clips[0].start <= 50 + 3); // 0.1 s into the range at 25 fps
    }

    void wordTimesSurviveSaveAndLoad()
    {
        QString path;
        QString text;
        {
            Fixture f;
            f.placeAudio(8.0);
            int index = -1;
            QVERIFY(addSubtitleTrackFromTranscript(
                &f.project, twoLines(), LayoutOptions {}, 0, QStringLiteral("x"), &index));
            const ClipData& c = f.project.timeline()->data().subtitleTracks[size_t(index)].clips[0];
            text = c.title.staticValue(subtitles::WordTimes).toString();
            QVERIFY(!text.isEmpty());
            path = f.dir.filePath(QStringLiteral("film.kkproj"));
            QVERIFY(f.project.save(path));
            QTemporaryDir keep;
            QVERIFY(keep.isValid());
            const QString copy = keep.filePath(QStringLiteral("film.kkproj"));
            QVERIFY(QFile::copy(path, copy));
            keep.setAutoRemove(false);
            path = copy;
        }
        Project loaded;
        QString error;
        QVERIFY2(loaded.load(path, &error), qPrintable(error));
        const auto& tracks = loaded.timeline()->data().subtitleTracks;
        QVERIFY(!tracks.empty());
        const TrackData& t = tracks.back();
        QCOMPARE(t.language, QStringLiteral("en"));
        QCOMPARE(t.clips.size(), size_t(2));
        QCOMPARE(t.clips[0].title.staticValue(subtitles::WordTimes).toString(), text);
        QCOMPARE(subtitles::captionText(t.clips[0]), QStringLiteral("Hello world"));
    }

    void projectsWithoutSubtitleTracksStillLoad()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("old.kkproj"));
        {
            Project p;
            QVERIFY(p.save(path));
        }
        Project loaded;
        QString error;
        QVERIFY2(loaded.load(path, &error), qPrintable(error));
        QVERIFY(loaded.timeline()->data().subtitleTracks.empty());
    }
};

QTEST_MAIN(TestTranscribeService)
#include "test_transcribeservice.moc"
