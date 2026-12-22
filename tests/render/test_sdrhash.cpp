// SPDX-License-Identifier: GPL-3.0-or-later
// SDR pictures pinned down (spec 325): a set of SDR timelines is rendered on both backends; the
// log carries one SHA-256 per picture and the render time, so two builds can be compared. Uses
// only API that existed before HDR timelines, so the same file builds on the older sources.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/Grade.h"
#include "render/Compositor.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QTemporaryDir>

using namespace kk;
using namespace kk::test;

class TestSdrHash : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::shared_ptr<MediaPathMap> m_media = std::make_shared<MediaPathMap>();

    TimelineData project(int kind)
    {
        TimelineData tl = emptyTimeline(320, 180);
        ClipData v = mediaClip(tl, QStringLiteral("m"), 0, 50, 0, 2'000'000);
        const EffectRegistry& fx = EffectRegistry::instance();
        if (kind == 1) {
            for (const char* id : {"brightness_contrast", "saturation", "sharpen"}) {
                EffectInstance e = fx.createEffect(QLatin1String(id), tl.allocateId());
                if (e.type == QLatin1String("brightness_contrast"))
                    e.params.setBase(QStringLiteral("contrast"), 30.0);
                v.effects.push_back(e);
            }
        }
        if (kind == 2) {
            const quint64 n = gradeops::initialize(v.grade);
            v.grade.node(n)->params.setBase(gradekeys::GainR, 1.3);
            v.grade.node(n)->params.setBase(gradekeys::Contrast, 1.2);
        }
        addClip(tl, TrackType::Video, 0, v);
        ClipData s = solidClip(tl, QColor(200, 40, 40), 50, 25);
        s.transitionIn = TransitionData {QStringLiteral("cross_dissolve"), 20, {}};
        addClip(tl, TrackType::Video, 0, s);
        if (kind == 3)
            addClip(tl, TrackType::Video, 1, titleClip(tl, QStringLiteral("Kinoklip"), 0, 75, 48));
        return tl;
    }

private Q_SLOTS:
    void initTestCase()
    {
        const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
        if (ffmpeg.isEmpty())
            QSKIP("ffmpeg not installed");
        const QString path = m_dir.filePath(QStringLiteral("sdr.mkv"));
        QCOMPARE(QProcess::execute(ffmpeg,
                     {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"),
                         QStringLiteral("lavfi"), QStringLiteral("-i"),
                         QStringLiteral("testsrc2=size=320x180:rate=25:duration=2"),
                         QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p10le"),
                         QStringLiteral("-c:v"), QStringLiteral("ffv1"), path}),
            0);
        m_media->insert(QStringLiteral("m"), path);
    }

    void hashes_data()
    {
        QTest::addColumn<bool>("cpu");
        QTest::newRow("gl") << false;
        QTest::newRow("cpu") << true;
    }

    void hashes()
    {
        QFETCH(bool, cpu);
        if (cpu)
            qputenv("KINOKLIP_RENDER", "cpu");
        Compositor compositor;
        qunsetenv("KINOKLIP_RENDER");
        QElapsedTimer timer;
        qint64 totalNs = 0;
        for (int kind = 0; kind < 4; ++kind) {
            auto tl = std::make_shared<const TimelineData>(project(kind));
            for (const int frame : {5, 30, 50, 70}) {
                const auto f = compositor.renderAsync({tl, m_media, frame, {}, Quality::Full,
                                                       OutputImage})
                                   .get();
                QVERIFY(f && f->ok);
                const QImage image = f->image.convertToFormat(QImage::Format_ARGB32);
                QCryptographicHash hash(QCryptographicHash::Sha256);
                hash.addData(QByteArrayView(
                    reinterpret_cast<const char*>(image.constBits()), image.sizeInBytes()));
                qInfo("SDRHASH %s kind=%d frame=%d %s", cpu ? "cpu" : "gl", kind, frame,
                    hash.result().toHex().left(16).constData());
            }
            // Time of a whole SDR render of this timeline.
            timer.start();
            for (int frame = 0; frame < 75; ++frame)
                QVERIFY(compositor.renderAsync({tl, m_media, frame, {}, Quality::Full, OutputImage})
                            .get()
                            ->ok);
            totalNs += timer.nsecsElapsed();
        }
        qInfo("SDRTIME %s %.2f ms/frame over 300 frames", cpu ? "cpu" : "gl",
            double(totalNs) / 1e6 / 300.0);
    }
};

int main(int argc, char** argv)
{
    return glTestMain<TestSdrHash>(argc, argv);
}

#include "test_sdrhash.moc"
