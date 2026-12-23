// SPDX-License-Identifier: GPL-3.0-or-later
// Resumable renders (spec 338): a chunked render equals a plain one; stopped, taken back and
// continued renders join without a missing or doubled frame; leftovers are only ever ours.
#include "ExportTestUtil.h"
#include "export/ExportFFmpeg.h"
#include "export/ExportJob.h"
#include "export/RenderParts.h"
#include "export/RenderQueue.h"
#include "render/Compositor.h"

#include <QSignalSpy>

using namespace kk;
using namespace kk::test;
using kk::exporter::RenderParts;

namespace {

constexpr int64_t kFrames = 250; // 10 s at 25 fps: chunks of 2 s
constexpr int64_t kChange = 150; // the solid clip over the picture starts here

/// The end of a packet. (Its start changes on the way into an MP4: start codes become lengths.)
QByteArray tail(const AVPacket* packet)
{
    const int n = std::min(packet->size, 8);
    return QByteArray(reinterpret_cast<const char*>(packet->data) + packet->size - n, n);
}

/// The packets a stopped render keeps next to its output.
QList<QByteArray> keptPackets(const QString& outputPath)
{
    QList<QByteArray> out;
    RenderParts parts;
    QString error;
    if (!parts.open(outputPath)
        || !parts.forEachPacket(
            [&](AVPacket* packet, int64_t) {
                out << tail(packet);
                return true;
            },
            &error))
        return {};
    return out;
}

struct VideoStream
{
    QList<QByteArray> packets; ///< tail() of every packet, decode order
    QList<qint64> pts; ///< in frames
    QList<qint64> dts;
    QList<QByteArray> pictures; ///< the planes of every decoded picture, display order
};

VideoStream readVideo(const QString& path, double fps = 25.0)
{
    VideoStream out;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.toUtf8().constData(), nullptr, nullptr) < 0)
        return out;
    avformat_find_stream_info(fmt, nullptr);
    const int index = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (index >= 0) {
        const AVStream* stream = fmt->streams[index];
        const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
        AVCodecContext* ctx = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(ctx, stream->codecpar);
        avcodec_open2(ctx, codec, nullptr);
        AVPacket* packet = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        const auto receive = [&] {
            while (avcodec_receive_frame(ctx, frame) >= 0) {
                QByteArray planes;
                for (int plane = 0; plane < 3; ++plane) {
                    const int width = plane ? frame->width / 2 : frame->width;
                    const int height = plane ? frame->height / 2 : frame->height;
                    for (int y = 0; y < height; ++y)
                        planes.append(reinterpret_cast<const char*>(
                                          frame->data[plane] + y * frame->linesize[plane]),
                            width);
                }
                out.pictures << planes;
            }
        };
        const double unit = av_q2d(stream->time_base) * fps;
        while (av_read_frame(fmt, packet) >= 0) {
            if (packet->stream_index == index) {
                out.packets << tail(packet);
                out.pts << std::llround(double(packet->pts) * unit);
                out.dts << std::llround(double(packet->dts) * unit);
                avcodec_send_packet(ctx, packet);
                receive();
            }
            av_packet_unref(packet);
        }
        avcodec_send_packet(ctx, nullptr);
        receive();
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&ctx);
    }
    avformat_close_input(&fmt);
    return out;
}

/// The first of the first @p count pictures that is not the same picture in both, or empty.
/// x264 on some machines does not write the very same bytes twice, so this allows for a
/// slightly different encoding; another frame of the clip is far beyond it.
QString pictureDifference(const VideoStream& a, const VideoStream& b, int64_t count)
{
    if (a.pictures.size() < count || b.pictures.size() < count)
        return QStringLiteral("%1 and %2 pictures").arg(a.pictures.size()).arg(b.pictures.size());
    for (int64_t i = 0; i < count; ++i) {
        const QByteArray &x = a.pictures[i], &y = b.pictures[i];
        if (x.size() != y.size())
            return QStringLiteral("picture %1 has another size").arg(i);
        int64_t sum = 0;
        for (qsizetype k = 0; k < x.size(); ++k)
            sum += std::abs(int(uchar(x[k])) - int(uchar(y[k])));
        const double mean = double(sum) / double(std::max<qsizetype>(1, x.size()));
        if (mean > 1.0)
            return QStringLiteral("picture %1 differs by %2 levels").arg(i).arg(mean);
    }
    return {};
}

/// Every frame exactly once, decode timestamps strictly increasing.
QString checkTimestamps(const VideoStream& v, int64_t frames)
{
    if (v.pts.size() != frames || v.pictures.size() != frames)
        return QStringLiteral("%1 packets, %2 pictures").arg(v.pts.size()).arg(v.pictures.size());
    QList<qint64> sorted = v.pts;
    std::sort(sorted.begin(), sorted.end());
    for (int64_t i = 0; i < frames; ++i) {
        if (sorted[i] - sorted[0] != i)
            return QStringLiteral("frame %1 missing or doubled").arg(i);
        if (i > 0 && v.dts[i] <= v.dts[i - 1])
            return QStringLiteral("dts goes back at packet %1").arg(i);
    }
    return {};
}

double soundAt(const QString& path, double seconds)
{
    media::AudioDecoder decoder;
    if (!decoder.open(path))
        return -1;
    std::vector<float> buffer(9600 * 2);
    decoder.read(int64_t(seconds * 48000), buffer.data(), 9600);
    double sum = 0;
    for (float v : buffer)
        sum += double(v) * v;
    return std::sqrt(sum / double(buffer.size()));
}

} // namespace

class TestRenderRewind : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::unique_ptr<Project> m_project;
    std::unique_ptr<Compositor> m_compositor;
    std::shared_ptr<const MediaPathMap> m_media;
    QString m_mediaId;
    QString m_skip;

    /// The media over V1 and A1, a solid clip of @p color on V2 from kChange to the end.
    std::shared_ptr<const TimelineData> timeline(
        const QColor& color, int64_t frames = kFrames, int64_t soundFrames = -1) const
    {
        TimelineData tl = emptyTimeline(kProjectWidth, kProjectHeight);
        addClip(tl, TrackType::Video, 0, mediaClip(tl, m_mediaId, 0, frames, 0, 10'000'000));
        addClip(tl, TrackType::Video, 1, solidClip(tl, color, kChange, frames - kChange));
        addClip(tl, TrackType::Audio, 0,
            mediaClip(tl, m_mediaId, 0, soundFrames < 0 ? frames : soundFrames, 0, 10'000'000));
        return snap(tl);
    }

    ExportSettings settings(const QString& name, const QString& codec = QStringLiteral("h264")) const
    {
        ExportSettings s;
        s.video.codec = codec;
        s.video.encoder = EncoderBackend::Software;
        s.video.speed = QStringLiteral("fast");
        s.outputPath = m_dir.filePath(name);
        return s;
    }

    /// Renders resumably; stops after @p stopAt frames if that is >= 0.
    ExportResult render(const ExportSettings& s, std::shared_ptr<const TimelineData> tl,
        int64_t stopAt = -1, int64_t keepBefore = -1, bool resumable = true)
    {
        ExportJob job(s, std::move(tl), m_media);
        job.setCompositor(m_compositor.get());
        job.setResumable(resumable);
        job.setKeepBefore(keepBefore);
        return job.run([&](const ExportProgress& p) {
            if (stopAt >= 0 && p.framesDone >= stopAt)
                job.cancel();
        });
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        if (!ensureFixtures(&m_skip))
            QSKIP(qPrintable(m_skip));
        m_project = std::make_unique<Project>();
        const ImportResult imported = m_project->importMedia({fixture("h264_25fps.mp4")});
        QCOMPARE(imported.importedIds.size(), 1);
        m_mediaId = imported.importedIds.first();
        m_media = makeMediaPathMap(m_project->mediaPool()->state());
        m_compositor = std::make_unique<Compositor>();
    }

    void cleanupTestCase() { m_compositor.reset(); }

    void chunkedEqualsPlain()
    {
        const auto tl = timeline(Qt::red);
        const ExportSettings plain = settings(QStringLiteral("plain.mp4"));
        const ExportSettings chunked = settings(QStringLiteral("chunked.mp4"));
        const ExportResult a = render(plain, tl, -1, -1, false);
        QVERIFY2(a.ok, qPrintable(a.error));
        const ExportResult b = render(chunked, tl);
        QVERIFY2(b.ok, qPrintable(b.error));
        const VideoStream va = readVideo(plain.outputPath);
        const VideoStream vb = readVideo(chunked.outputPath);
        QCOMPARE(checkTimestamps(vb, kFrames), QString());
        QCOMPARE(vb.pts, va.pts);
        QCOMPARE(vb.dts, va.dts);
        QCOMPARE(pictureDifference(vb, va, kFrames), QString());
        QVERIFY(!std::is_sorted(vb.pts.begin(), vb.pts.end())); // B-frames are on
        QVERIFY(std::abs(soundAt(plain.outputPath, 8) - soundAt(chunked.outputPath, 8)) < 0.001);
        QVERIFY(!QFileInfo::exists(RenderParts::folderFor(chunked.outputPath)));
    }

    void goBackAfterAnEdit_data()
    {
        QTest::addColumn<QString>("codec");
        QTest::newRow("h264") << QStringLiteral("h264");
        QTest::newRow("h265") << QStringLiteral("hevc");
    }

    void goBackAfterAnEdit()
    {
        QFETCH(QString, codec);
        const ExportSettings s = settings(codec + QStringLiteral("_back.mp4"), codec);
        const ExportSettings full = settings(codec + QStringLiteral("_full.mp4"), codec);
        const ExportResult reference = render(full, timeline(Qt::red));
        if (!reference.ok && codec == QLatin1String("hevc"))
            QSKIP(qPrintable(reference.error));
        QVERIFY2(reference.ok, qPrintable(reference.error));

        const ExportResult stopped = render(s, timeline(Qt::red), 180);
        QVERIFY(stopped.cancelled);
        QVERIFY(stopped.framesKept >= 180);
        QVERIFY(!QFileInfo::exists(s.outputPath));
        QVERIFY(QFileInfo(RenderParts::folderFor(s.outputPath)).isDir());
        const QList<QByteArray> stoppedVideo = keptPackets(s.outputPath);
        QVERIFY(stoppedVideo.size() >= 180);

        // The sound now ends after 4 s, the picture changes from frame 150.
        const auto edited = timeline(Qt::blue, kFrames, 100);
        const auto before = ExportJob::frameKeys(s, *timeline(Qt::red), *m_media, nullptr);
        const auto after = ExportJob::frameKeys(s, *edited, *m_media, nullptr);
        QCOMPARE(ExportJob::firstChange(before, after), kChange);

        const ExportResult done = render(s, edited, -1, 160);
        QVERIFY2(done.ok, qPrintable(done.error));
        QVERIFY2(done.resumeNote.isEmpty(), qPrintable(done.resumeNote));
        const int64_t kept = done.framesReused;
        QVERIFY2(kept >= 50 && kept <= 160, qPrintable(QString::number(kept)));
        const VideoStream v = readVideo(s.outputPath);
        const VideoStream r = readVideo(full.outputPath);
        QCOMPARE(checkTimestamps(v, kFrames), QString());
        QCOMPARE(pictureDifference(v, r, std::min(kept, kChange)), QString());
        // Kept, not rendered again: the very bytes the stopped render had written.
        QCOMPARE(v.packets.first(kept), stoppedVideo.first(kept));
        const QImage picture = decodeAt(s.outputPath, 200 * 40'000);
        QVERIFY(!picture.isNull());
        const QColor c = picture.pixelColor(20, 20);
        QVERIFY2(c.blue() > 200 && c.red() < 60, qPrintable(c.name()));
        QVERIFY(soundAt(full.outputPath, 8) > 0.01);
        QVERIFY(soundAt(s.outputPath, 8) < 0.001);
        QVERIFY(!QFileInfo::exists(RenderParts::folderFor(s.outputPath)));
    }

    /// Without a frame to go back to, everything before the first changed picture is kept.
    void continuesWithAnotherEnd_data()
    {
        QTest::addColumn<int>("frames");
        QTest::newRow("shorter") << 200;
        QTest::newRow("longer") << 275;
    }

    void continuesWithAnotherEnd()
    {
        QFETCH(int, frames);
        const ExportSettings s = settings(QStringLiteral("end%1.mp4").arg(frames));
        QVERIFY(render(s, timeline(Qt::red), 180).cancelled);
        QCOMPARE(ExportJob::resumeBlocker(s, *timeline(Qt::red), *timeline(Qt::red, frames)),
            QString());
        const ExportResult done = render(s, timeline(Qt::red, frames));
        QVERIFY2(done.ok, qPrintable(done.error));
        QVERIFY2(done.framesReused >= 150, qPrintable(QString::number(done.framesReused)));
        QCOMPARE(checkTimestamps(readVideo(s.outputPath), frames), QString());
    }

    /// Cutting a part out changes the picture from the cut, not from the clip's start.
    void aCutCountsFromTheCut()
    {
        const auto a = timeline(Qt::red);
        TimelineData b = *a;
        b.videoTracks[0].clips[0].duration = 100;
        ClipData rest = mediaClip(b, m_mediaId, 100, 130, 4'800'000, 10'000'000);
        b.videoTracks[0].clips.push_back(rest);
        const ExportSettings s = settings(QStringLiteral("cut.mp4"));
        QCOMPARE(ExportJob::firstChange(ExportJob::frameKeys(s, *a, *m_media, nullptr),
                     ExportJob::frameKeys(s, b, *m_media, nullptr)),
            100);
    }

    void changedSizeBlocks()
    {
        const auto a = timeline(Qt::red);
        TimelineData b = *a;
        b.width = 640;
        b.height = 360;
        QVERIFY(!ExportJob::resumeBlocker(settings(QStringLiteral("x.mp4")), *a, b).isEmpty());
    }

    void newQueueContinuesAndRemovingDeletesOnlyItsFolder()
    {
        const ExportSettings s = settings(QStringLiteral("queue.mp4"));
        const auto tl = timeline(Qt::red);
        QVERIFY(render(s, tl, 120).cancelled); // as left behind by a crash
        const QString other = RenderParts::folderFor(m_dir.filePath(QStringLiteral("other.mp4")));
        QVERIFY(render(settings(QStringLiteral("other.mp4")), tl, 60).cancelled);
        {
            RenderQueue queue;
            queue.setCompositor(m_compositor.get());
            queue.setResumable(true);
            const quint64 id = queue.addJob(QStringLiteral("again"), s, tl, m_media);
            queue.startAll();
            QVERIFY(queue.waitForIdle(120000));
            QVERIFY2(queue.job(id)->result.ok, qPrintable(queue.job(id)->result.error));
            QVERIFY(queue.job(id)->result.framesReused >= 120);
        }
        QCOMPARE(checkTimestamps(readVideo(s.outputPath), kFrames), QString());
        QVERIFY(!QFileInfo::exists(RenderParts::folderFor(s.outputPath)));
        QVERIFY(QFileInfo(other).isDir());

        RenderQueue queue;
        queue.setCompositor(m_compositor.get());
        queue.setResumable(true);
        const quint64 id = queue.addJob(QStringLiteral("stopped"), s, tl, m_media);
        connect(&queue, &RenderQueue::jobChanged, this, [&] {
            if (queue.job(id)->progress.resumable)
                queue.cancel(id);
        });
        queue.startAll();
        QVERIFY(queue.waitForIdle(120000));
        const QString folder = RenderParts::folderFor(s.outputPath);
        QCOMPARE(queue.job(id)->partsFolder, folder);
        QFile mine(folder + QStringLiteral("/mine.txt"));
        QVERIFY(mine.open(QIODevice::WriteOnly));
        mine.close();
        QVERIFY(queue.removeJob(id));
        QCOMPARE(QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
            QStringList {QStringLiteral("mine.txt")});
        QVERIFY(QFileInfo(other).isDir());
    }

    void pauseAndRewindInTheQueue()
    {
        const ExportSettings s = settings(QStringLiteral("paused.mp4"));
        RenderQueue queue;
        queue.setCompositor(m_compositor.get());
        queue.setResumable(true);
        const quint64 id = queue.addJob(QStringLiteral("paused"), s, timeline(Qt::red), m_media);
        bool asked = false;
        connect(&queue, &RenderQueue::jobChanged, this, [&] {
            if (!asked && queue.job(id)->progress.resumable) {
                asked = true;
                queue.pause(id);
            }
        });
        queue.startAll();
        QTRY_VERIFY_WITH_TIMEOUT(queue.job(id)->progress.paused, 60000);
        QVERIFY(RenderQueue::canRewind(*queue.job(id)));
        QCOMPARE(queue.rewind(id, 0, timeline(Qt::blue), m_media), QString());
        QVERIFY(queue.waitForIdle(120000));
        QVERIFY2(queue.job(id)->result.ok, qPrintable(queue.job(id)->result.error));
        QCOMPARE(checkTimestamps(readVideo(s.outputPath), kFrames), QString());
        QVERIFY(decodeAt(s.outputPath, 200 * 40'000).pixelColor(20, 20).blue() > 200);
    }

    void tightDiskRendersThePlainWay()
    {
        const ExportSettings s = settings(QStringLiteral("tight.mp4"));
        ExportJob job(s, timeline(Qt::red), m_media);
        job.setCompositor(m_compositor.get());
        job.setResumable(true);
        job.setFreeSpaceProbe([](const QString&) { return int64_t(1000); });
        bool resumable = false;
        const ExportResult r = job.run([&](const ExportProgress& p) { resumable |= p.resumable; });
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(!resumable);
        QVERIFY(!QFileInfo::exists(RenderParts::folderFor(s.outputPath)));
    }

    void aFolderThatIsNotOursIsLeftAlone()
    {
        const ExportSettings s = settings(QStringLiteral("foreign.mp4"));
        const QString folder = RenderParts::folderFor(s.outputPath);
        QVERIFY(QDir().mkdir(folder));
        QFile theirs(folder + QStringLiteral("/holiday.jpg"));
        QVERIFY(theirs.open(QIODevice::WriteOnly));
        theirs.close();
        const ExportResult r = render(s, timeline(Qt::red));
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(theirs.exists());
    }
};

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    TestRenderRewind test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_renderrewind.moc"
