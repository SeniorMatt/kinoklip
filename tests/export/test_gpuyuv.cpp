// SPDX-License-Identifier: GPL-3.0-or-later
// GPU colour conversion for export: the planes the compositor reads back with OutputYuv equal
// what the CPU converters (export/RgbToYuv.h) make of the RGBA picture, byte for byte, for every
// format, in the right frame order when several requests are in flight; an export through the
// GPU path decodes to the same pictures as the CPU path.
#include "ExportTestUtil.h"
#include "export/ExportJob.h"
#include "export/ExportSettings.h"
#include "export/RgbToYuv.h"
#include "render/Compositor.h"

#include <QCryptographicHash>
#include <QFile>

using namespace kk;
using namespace kk::test;

namespace {

/// What the CPU makes of @p image in @p format, as one buffer laid out like YuvPicture (rows of
/// U|V halves for the planar formats) so the two can be compared as bytes.
std::vector<uint8_t> cpuConvert(const QImage& image, YuvFormat format)
{
    const int w = image.width();
    const int h = image.height();
    const int b = format == YuvFormat::Yuv422P10 ? 2 : 1;
    const bool full = format == YuvFormat::Yuv422P8 || format == YuvFormat::Yuv422P10;
    const int ch = full ? h : h / 2;
    std::vector<uint8_t> out(size_t(w) * (h + ch) * b, 0);
    uint8_t* y = out.data();
    uint8_t* u = y + size_t(h) * w * b;
    uint8_t* v = u + size_t(w / 2) * b;
    const int stride = w * b;
    if (full) {
        exporter::rgb32ToYuv422(image.constBits(), int(image.bytesPerLine()), w, 0, h,
            {y, stride, u, stride, v, stride, b == 2 ? 10 : 8});
    } else {
        exporter::rgb32ToYuv420(image.constBits(), int(image.bytesPerLine()), w, 0, h,
            {y, stride, u, stride, v, stride, format == YuvFormat::Nv12});
    }
    return out;
}

std::vector<uint8_t> gpuBytes(const YuvPicture& pic)
{
    const int b = pic.format == YuvFormat::Yuv422P10 ? 2 : 1;
    const bool full = pic.format == YuvFormat::Yuv422P8 || pic.format == YuvFormat::Yuv422P10;
    const int ch = full ? pic.height : pic.height / 2;
    return std::vector<uint8_t>(
        pic.data.get(), pic.data.get() + size_t(pic.width) * (pic.height + ch) * b);
}

} // namespace

class TestGpuYuv : public QObject
{
    Q_OBJECT

    Project m_project;
    std::shared_ptr<const TimelineData> m_timeline;
    std::shared_ptr<const MediaPathMap> m_media;
    std::unique_ptr<Compositor> m_compositor;
    QString m_why;

private Q_SLOTS:
    void initTestCase()
    {
        if (!buildExportProject(m_project, &m_why))
            return;
        m_timeline = m_project.timeline()->snapshot();
        m_media = makeMediaPathMap(m_project.mediaPool()->state());
        m_compositor = std::make_unique<Compositor>();
        m_compositor->setMediaPaths(m_media);
    }

    void convertsLikeTheCpu_data()
    {
        QTest::addColumn<int>("format");
        QTest::newRow("420 8-bit") << int(YuvFormat::Yuv420P8);
        QTest::newRow("nv12") << int(YuvFormat::Nv12);
        QTest::newRow("422 8-bit") << int(YuvFormat::Yuv422P8);
        QTest::newRow("422 10-bit") << int(YuvFormat::Yuv422P10);
    }

    void convertsLikeTheCpu()
    {
        if (!m_compositor)
            QSKIP(qPrintable(m_why));
        if (!m_compositor->isGpu())
            QSKIP("no OpenGL");
        QFETCH(int, format);
        const auto yuvFormat = YuvFormat(format);
        // Several frames in flight at once: the readbacks must come back in request order.
        const std::vector<int64_t> frames {0, 12, 33, 45, 20, 5};
        std::vector<std::future<RenderedFramePtr>> yuv;
        for (int64_t f : frames) {
            RenderRequest rq {m_timeline, m_media, f, QSize(), Quality::Full, OutputYuv};
            rq.yuv = yuvFormat;
            yuv.push_back(m_compositor->renderAsync(std::move(rq)));
        }
        for (size_t i = 0; i < frames.size(); ++i) {
            const RenderedFramePtr frame = yuv[i].get();
            QVERIFY(frame && frame->ok);
            QCOMPARE(frame->frame, frames[i]);
            QCOMPARE(frame->yuv.format, yuvFormat);
            const QImage rgb = m_compositor->renderImage(m_timeline, frames[i]);
            QVERIFY(!rgb.isNull());
            QCOMPARE(QSize(frame->yuv.width, frame->yuv.height), rgb.size());
            const std::vector<uint8_t> expected = cpuConvert(rgb, yuvFormat);
            const std::vector<uint8_t> got = gpuBytes(frame->yuv);
            QCOMPARE(got.size(), expected.size());
            size_t differing = 0;
            for (size_t k = 0; k < got.size(); ++k)
                differing += got[k] != expected[k] ? 1 : 0;
            QVERIFY2(differing == 0,
                qPrintable(QStringLiteral("frame %1: %2 of %3 bytes differ")
                               .arg(frames[i])
                               .arg(differing)
                               .arg(got.size())));
        }
    }

    void softwareOpenGlConvertsOnTheCpu()
    {
        qunsetenv("KINOKLIP_EXPORT_GPU_YUV");
        QVERIFY(ExportJob::gpuYuvAllowed(QStringLiteral("OpenGL 4.5 (NVIDIA GeForce GTX 1650)")));
        QVERIFY(!ExportJob::gpuYuvAllowed(
            QStringLiteral("OpenGL 4.5 (llvmpipe (LLVM 19.1.7, 256 bits))")));
        QVERIFY(!ExportJob::gpuYuvAllowed(QStringLiteral("OpenGL 4.5 (softpipe)")));
        qputenv("KINOKLIP_EXPORT_GPU_YUV", "1");
        QVERIFY(ExportJob::gpuYuvAllowed(QStringLiteral("OpenGL 4.5 (llvmpipe)")));
        qputenv("KINOKLIP_EXPORT_GPU_YUV", "0");
        QVERIFY(!ExportJob::gpuYuvAllowed(QStringLiteral("OpenGL 4.5 (NVIDIA GeForce GTX 1650)")));
        qunsetenv("KINOKLIP_EXPORT_GPU_YUV");
    }

    void exportMatchesTheCpuPath_data()
    {
        QTest::addColumn<QString>("codec");
        QTest::addColumn<QString>("profile");
        QTest::addColumn<QString>("container");
        QTest::newRow("prores hq") << "prores" << "hq" << "mov";
        QTest::newRow("dnxhr hq") << "dnxhr" << "hq" << "mov";
        QTest::newRow("h264") << "h264" << "" << "mp4";
    }

    void exportMatchesTheCpuPath()
    {
        if (!m_compositor)
            QSKIP(qPrintable(m_why));
        if (!m_compositor->isGpu())
            QSKIP("no OpenGL");
        // Known problem, under investigation: on software GL (CI) the GPU path's h264 file
        // differs from the CPU path's now and then; exports use the CPU path there.
        if (!ExportJob::gpuYuvAllowed(m_compositor->backendDescription()))
            QSKIP("software OpenGL: exports convert on the CPU");
        QFETCH(QString, codec);
        QFETCH(QString, profile);
        QFETCH(QString, container);
        QTemporaryDir dir;
        QString paths[2];
        for (int gpu = 0; gpu < 2; ++gpu) {
            qputenv("KINOKLIP_EXPORT_GPU_YUV", gpu ? "1" : "0");
            ExportSettings s;
            s.container = container;
            s.video.codec = codec;
            s.video.profile = profile;
            s.video.encoder = EncoderBackend::Software;
            s.video.quality = 20;
            s.outputPath = dir.filePath(QStringLiteral("out%1.%2").arg(gpu).arg(container));
            ExportJob job(s, m_timeline, m_media);
            job.setCompositor(m_compositor.get());
            const ExportResult result = job.run();
            QVERIFY2(result.ok, qPrintable(result.error));
            paths[gpu] = s.outputPath;
        }
        qunsetenv("KINOKLIP_EXPORT_GPU_YUV");
        // Same encoder, same input pictures: the files decode to identical frames.
        // One hash per decoded frame, so a mismatch names the frames (and says whether the
        // difference is in the file or only in how it was decoded: the file hash and a second
        // decode of the same file are reported too).
        auto frameHashes = [](const QString& path, QString* error) {
            QStringList out;
            media::VideoDecoder decoder;
            if (!decoder.open(path, error))
                return out;
            for (int f = 0; f < 50; f += 7) {
                const QImage frame = decoder.frameAt(int64_t(f) * 40000);
                if (frame.isNull())
                    return QStringList();
                out << QString::fromLatin1(QCryptographicHash::hash(
                    QByteArrayView(
                        reinterpret_cast<const char*>(frame.constBits()), frame.sizeInBytes()),
                    QCryptographicHash::Sha1)
                                               .toHex()
                                               .left(8));
            }
            return out;
        };
        auto fileHash = [](const QString& path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? QString::fromLatin1(QCryptographicHash::hash(
                                                        file.readAll(), QCryptographicHash::Sha1)
                                                                            .toHex()
                                                                            .left(8))
                                                  : QString();
        };
        QStringList hashes[2];
        for (int i = 0; i < 2; ++i) {
            QString error;
            hashes[i] = frameHashes(paths[i], &error);
            QVERIFY2(!hashes[i].isEmpty(), qPrintable(error));
        }
        if (hashes[1] != hashes[0]) {
            QString error;
            const QString detail
                = QStringLiteral("cpu %1 file %2 / gpu %3 file %4 / cpu again %5")
                      .arg(hashes[0].join(u','), fileHash(paths[0]), hashes[1].join(u','),
                          fileHash(paths[1]), frameHashes(paths[0], &error).join(u','));
            QFAIL(qPrintable(detail));
        }
    }
};

int main(int argc, char** argv)
{
    return glTestMain<TestGpuYuv>(argc, argv);
}

#include "test_gpuyuv.moc"
