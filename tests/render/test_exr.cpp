// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 128.10: Saver output as OpenEXR (FFmpeg's exr encoder): half and float, the compression
// choices, linear light, alpha, and a round trip through the decoder.
// Spec 368: highlights above 1.0 of an imported EXR survive to Exposure and the primary wheels.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/Grade.h"
#include "core/NodeRegistry.h"
#include "core/VideoEffectKeys.h"
#include "media/ImageLoader.h"
#include "render/Compositor.h"
#include "render/CompSaver.h"
#include "render/ExrWriter.h"

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFloat16>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>

using namespace kk;
using namespace kk::test;
namespace go = kk::gradeops;
namespace gk = kk::gradekeys;
namespace exr = kk::render::exr;

namespace {

/// 16 x 8: left half opaque (200, 100, 50), right half half transparent (premultiplied 50% of
/// the same colour), bottom row fully transparent.
QImage testPicture()
{
    QImage image(16, 8, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    for (int y = 0; y < 7; ++y) {
        for (int x = 0; x < 16; ++x) {
            image.setPixel(x, y,
                x < 8 ? qPremultiply(qRgba(200, 100, 50, 255)) : qPremultiply(qRgba(200, 100, 50, 128)));
        }
    }
    return image;
}

/// An uncompressed 32-bit float scanline EXR, 256 x 64: four vertical strips with the linear
/// values @p strips. @p alpha >= 0 adds an alpha channel (colour premultiplied by it).
bool writeStrips(const QString& path, const std::array<float, 4>& strips, float alpha = -1.0f)
{
    constexpr int kWidth = 256, kHeight = 64;
    QByteArray data;
    QDataStream out(&data, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.setFloatingPointPrecision(QDataStream::SinglePrecision);
    const auto text = [&out](const char* s) { out.writeRawData(s, int(qstrlen(s)) + 1); };
    const auto attribute = [&](const char* name, const char* type, int size) {
        text(name);
        text(type);
        out << qint32(size);
    };
    out << quint32(20000630) << quint32(2);
    const QList<const char*> channels = alpha < 0 ? QList<const char*> {"B", "G", "R"}
                                                  : QList<const char*> {"A", "B", "G", "R"};
    attribute("channels", "chlist", int(channels.size()) * 18 + 1);
    for (const char* name : channels) {
        text(name);
        out << qint32(2) << quint32(0) << qint32(1) << qint32(1); // FLOAT, 1x1 sampling
    }
    out << quint8(0);
    attribute("compression", "compression", 1);
    out << quint8(0);
    for (const char* window : {"dataWindow", "displayWindow"}) {
        attribute(window, "box2i", 16);
        out << qint32(0) << qint32(0) << qint32(kWidth - 1) << qint32(kHeight - 1);
    }
    attribute("lineOrder", "lineOrder", 1);
    out << quint8(0);
    attribute("pixelAspectRatio", "float", 4);
    out << 1.0f;
    attribute("screenWindowCenter", "v2f", 8);
    out << 0.0f << 0.0f;
    attribute("screenWindowWidth", "float", 4);
    out << 1.0f;
    out << quint8(0);
    const int lineBytes = int(channels.size()) * kWidth * 4;
    const qint64 first = data.size() + kHeight * 8;
    for (int y = 0; y < kHeight; ++y)
        out << quint64(first + qint64(y) * (8 + lineBytes));
    for (int y = 0; y < kHeight; ++y) {
        out << qint32(y) << qint32(lineBytes);
        for (const char* name : channels) {
            for (int x = 0; x < kWidth; ++x) {
                const float v = strips[size_t(x / 64)];
                out << (name[0] == 'A' ? alpha : alpha < 0 ? v : v * alpha);
            }
        }
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

/// The 8-bit sRGB value of a linear one.
int srgb8(double v)
{
    v = std::clamp(v, 0.0, 1.0);
    return int(std::lround(
        255.0 * (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055)));
}

/// Renders the EXR @p path on a 256 x 64 timeline with @p change applied to the clip.
QImage renderExr(Compositor& compositor, const QString& path,
    const std::function<void(TimelineData&, ClipData&)>& change = {}, int64_t frame = 0)
{
    TimelineData tl = emptyTimeline(256, 64);
    ClipData clip = mediaClip(tl, QStringLiteral("exr"), 0, 10, 0, 400000);
    if (change)
        change(tl, clip);
    addClip(tl, TrackType::Video, 0, clip);
    RenderRequest rq;
    rq.timeline = snap(tl);
    rq.frame = frame;
    rq.outputs = OutputImage;
    auto media = std::make_shared<MediaPathMap>();
    media->insert(QStringLiteral("exr"), path);
    rq.media = media;
    const RenderedFramePtr f = compositor.renderAsync(std::move(rq)).get();
    return f && f->ok ? f->image.convertToFormat(QImage::Format_ARGB32_Premultiplied) : QImage();
}

std::function<void(TimelineData&, ClipData&)> withEffect(
    const char* type, const QString& key = {}, double value = 0)
{
    return [=](TimelineData& tl, ClipData& clip) {
        EffectInstance e
            = EffectRegistry::instance().createEffect(QLatin1String(type), tl.allocateId());
        if (!key.isEmpty())
            e.params.setBase(key, value);
        clip.effects.push_back(e);
    };
}

/// Red of the four strip centres.
std::array<int, 4> strips(const QImage& image)
{
    std::array<int, 4> v {};
    for (int i = 0; i < 4 && !image.isNull(); ++i)
        v[size_t(i)] = qRed(image.pixel(32 + 64 * i, 32));
    return v;
}

float srgbToLinear(float v)
{
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

} // namespace

class TestExr : public QObject
{
    Q_OBJECT
private slots:
    void onlyHighlightsKeepAFloatPicture()
    {
        QTemporaryDir dir;
        const QString low = dir.filePath(QStringLiteral("low.exr"));
        const QString high = dir.filePath(QStringLiteral("high.exr"));
        QVERIFY(writeStrips(low, {0.0f, 0.25f, 0.5f, 1.0f}));
        QVERIFY(writeStrips(high, {0.25f, 1.0f, 2.0f, 4.0f}));
        const media::LoadedImage plain = media::ImageLoader::load(low);
        QVERIFY2(!plain.image.isNull(), qPrintable(plain.error));
        QVERIFY(plain.extended.isNull());
        const media::LoadedImage bright = media::ImageLoader::load(high);
        QCOMPARE(bright.extended.format(), QImage::Format_RGBA16FPx4_Premultiplied);
        QCOMPARE(bright.extended.size(), bright.image.size());
        QCOMPARE(qRed(bright.image.pixel(224, 32)), 255);
        const auto* row = reinterpret_cast<const qfloat16*>(bright.extended.constScanLine(32));
        QVERIFY(std::abs(float(row[224 * 4]) - 1.8248f) < 0.01f); // sRGB curve at 4.0
    }

    void brokenValuesAreSafe()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("odd.exr"));
        const float inf = std::numeric_limits<float>::infinity();
        const float nan = std::numeric_limits<float>::quiet_NaN();
        QVERIFY(writeStrips(path, {nan, -2.0f, inf, -inf}));
        const media::LoadedImage loaded = media::ImageLoader::load(path);
        QCOMPARE(strips(loaded.image), (std::array<int, 4> {0, 0, 255, 0}));
        QVERIFY(!loaded.extended.isNull());
        const auto* row = reinterpret_cast<const qfloat16*>(loaded.extended.constScanLine(32));
        for (int i = 0; i < 4; ++i) {
            const float v = float(row[(32 + 64 * i) * 4]);
            QVERIFY(std::isfinite(v) && v >= 0.0f);
            QCOMPARE(v > 1.0f, i == 2);
        }
    }

    void exposureBringsTheHighlightsBack()
    {
        Compositor gpu;
        if (!gpu.isGpu())
            QSKIP("no OpenGL");
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("hdr.exr"));
        QVERIFY(writeStrips(path, {0.25f, 1.0f, 2.0f, 4.0f}));
        const std::array<int, 4> plain = strips(renderExr(gpu, path));
        QCOMPARE(plain, (std::array<int, 4> {srgb8(0.25), 255, 255, 255}));
        const std::array<int, 4> dark = strips(
            renderExr(gpu, path, withEffect(fxid::Exposure, fxkeys::Exposure, -2)));
        // Linear / 4, sRGB encoded; 0.25 has Exposure's 2.2 curve like every picture (73, not 71).
        const int expected[4] = {73, srgb8(0.25), srgb8(0.5), 255};
        for (int i = 0; i < 4; ++i) {
            QVERIFY2(std::abs(dark[size_t(i)] - expected[i]) <= 1,
                qPrintable(QString::number(dark[size_t(i)])));
        }
    }

    void primaryWheelsSeeTheHighlights()
    {
        Compositor gpu;
        if (!gpu.isGpu())
            QSKIP("no OpenGL");
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("hdr.exr"));
        QVERIFY(writeStrips(path, {0.25f, 1.0f, 2.0f, 4.0f}));
        const std::array<int, 4> v
            = strips(renderExr(gpu, path, [](TimelineData&, ClipData& clip) {
                  const quint64 n = go::initialize(clip.grade);
                  for (const QString& key : {gk::GainR, gk::GainG, gk::GainB})
                      clip.grade.node(n)->params.setBase(key, 0.25);
              }));
        QVERIFY(v[0] < v[1] && v[1] < v[2] && v[2] < v[3] && v[3] < 255);
    }

    /// Without a way back into range the picture is the clipped one, pixel for pixel.
    void otherwiseThePictureIsAsBefore()
    {
        Compositor gpu;
        if (!gpu.isGpu())
            QSKIP("no OpenGL");
        QTemporaryDir dir;
        const QString high = dir.filePath(QStringLiteral("high.exr"));
        const QString clipped = dir.filePath(QStringLiteral("clipped.exr"));
        QVERIFY(writeStrips(high, {0.25f, 1.0f, 2.0f, 4.0f}));
        QVERIFY(writeStrips(clipped, {0.25f, 1.0f, 1.0f, 1.0f}));
        const QImage plain = renderExr(gpu, high);
        QVERIFY(!plain.isNull());
        QCOMPARE(plain, renderExr(gpu, clipped));
        QCOMPARE(renderExr(gpu, high, withEffect(fxid::Invert)),
            renderExr(gpu, clipped, withEffect(fxid::Invert)));
    }

    void alphaAndSequences()
    {
        Compositor gpu;
        if (!gpu.isGpu())
            QSKIP("no OpenGL");
        QTemporaryDir dir;
        const QString half = dir.filePath(QStringLiteral("half.exr"));
        QVERIFY(writeStrips(half, {0.25f, 1.0f, 2.0f, 4.0f}, 0.5f));
        const auto down = withEffect(fxid::Exposure, fxkeys::Exposure, -4);
        QVERIFY(std::abs(strips(renderExr(gpu, half))[3] - 128) <= 1);
        QVERIFY(std::abs(strips(renderExr(gpu, half, down))[3] - srgb8(0.25) * 128 / 255) <= 2);

        QVERIFY(writeStrips(dir.filePath(QStringLiteral("s_0001.exr")), {0.5f, 0.5f, 0.5f, 0.5f}));
        QVERIFY(writeStrips(dir.filePath(QStringLiteral("s_0002.exr")), {4.0f, 4.0f, 4.0f, 4.0f}));
        const QString sequence = dir.filePath(QStringLiteral("s_%04d.exr"));
        const auto less = withEffect(fxid::Exposure, fxkeys::Exposure, -3);
        QVERIFY(std::abs(strips(renderExr(gpu, sequence, less, 0))[0] - 73) <= 1);
        QVERIFY(std::abs(strips(renderExr(gpu, sequence, less, 1))[0] - srgb8(0.5)) <= 1);
    }

    void theEncoderIsThere() { QVERIFY(exr::available()); }

    void roundTripInEveryDepthAndCompression()
    {
        QTemporaryDir dir;
        const QImage image = testPicture();
        for (const QString& depth : {exr::kHalf, exr::kFloat}) {
            for (const QString& compression : {exr::kNone, exr::kRle, exr::kZip1, exr::kZip16}) {
                exr::Options o;
                o.depth = depth;
                o.compression = compression;
                o.linear = false;
                const QString file = QDir(dir.path()).filePath(depth + compression + QStringLiteral(".exr"));
                QString error;
                QVERIFY2(exr::write(image, file, o, &error), qPrintable(error));
                const exr::Info info = exr::read(file);
                QVERIFY2(info.ok, qPrintable(file));
                QCOMPARE(info.width, 16);
                QCOMPARE(info.height, 8);
                QVERIFY(info.hasAlpha);
                QCOMPARE(info.bitsPerChannel, depth == exr::kHalf ? 16 : 32);
                QCOMPARE(info.compression, compression);
                // Opaque pixel: the colour as it is.
                const QVector<float> p = info.pixel(2, 3);
                QVERIFY(std::abs(p[0] - 200.f / 255.f) < 0.002f);
                QVERIFY(std::abs(p[1] - 100.f / 255.f) < 0.002f);
                QVERIFY(std::abs(p[2] - 50.f / 255.f) < 0.002f);
                QCOMPARE(p[3], 1.0f);
                // Half transparent: premultiplied colour, alpha 128 / 255.
                const QVector<float> q = info.pixel(12, 3);
                QVERIFY(std::abs(q[3] - 128.f / 255.f) < 0.002f);
                QVERIFY(std::abs(q[0] - 200.f / 255.f * 128.f / 255.f) < 0.004f);
                // Transparent row: all zero.
                const QVector<float> t = info.pixel(5, 7);
                QCOMPARE(t, QVector<float>({0.f, 0.f, 0.f, 0.f}));
            }
        }
    }

    void halfIsSmallerThanFloatAndZipSmallerThanNone()
    {
        QTemporaryDir dir;
        QImage flat(128, 64, QImage::Format_ARGB32_Premultiplied);
        flat.fill(QColor(30, 90, 160));
        auto size = [&](const QString& depth, const QString& compression) {
            exr::Options o;
            o.depth = depth;
            o.compression = compression;
            const QString file = QDir(dir.path()).filePath(depth + compression + QStringLiteral(".exr"));
            QString error;
            if (!exr::write(flat, file, o, &error))
                return qint64(-1);
            return QFileInfo(file).size();
        };
        const qint64 halfNone = size(exr::kHalf, exr::kNone);
        const qint64 floatNone = size(exr::kFloat, exr::kNone);
        const qint64 halfZip = size(exr::kHalf, exr::kZip16);
        QVERIFY(halfNone > 0 && floatNone > 0 && halfZip > 0);
        QVERIFY(halfNone < floatNone);
        QVERIFY(halfZip < halfNone);
    }

    void linearLightIsTheDefault()
    {
        QTemporaryDir dir;
        QImage image(4, 4, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(128, 128, 128));
        const QString file = QDir(dir.path()).filePath(QStringLiteral("lin.exr"));
        QString error;
        QVERIFY2(exr::write(image, file, exr::Options {exr::kFloat, exr::kNone, true}, &error),
            qPrintable(error));
        const QVector<float> p = exr::read(file).pixel(1, 1);
        QVERIFY(!p.isEmpty());
        QVERIFY(std::abs(p[0] - srgbToLinear(128.f / 255.f)) < 0.001f);
        QVERIFY(p[0] < 0.25f); // 128 in sRGB is 0.216 in linear light
    }

    void theSaverWritesExrFiles()
    {
        QTemporaryDir dir;
        const QString base = QDir(dir.path()).filePath(QStringLiteral("shot.png"));
        QCOMPARE(QFileInfo(render::compsaver::fileName(base, 7, saverformats::Exr)).fileName(),
            QStringLiteral("shot0007.exr"));
        const QString file = render::compsaver::fileName(base, 7, saverformats::Exr);
        exr::Options o;
        o.depth = exr::kFloat;
        o.compression = exr::kZip1;
        QString error;
        QVERIFY2(render::compsaver::writeImage(testPicture(), file, saverformats::Exr, &error, &o),
            qPrintable(error));
        const exr::Info info = exr::read(file);
        QVERIFY(info.ok);
        QCOMPARE(info.bitsPerChannel, 32);
        QCOMPARE(info.compression, exr::kZip1);
        // Defaults without options: half, ZIP.
        const QString other = render::compsaver::fileName(base, 8, saverformats::Exr);
        QVERIFY(render::compsaver::writeImage(testPicture(), other, saverformats::Exr, &error));
        QCOMPARE(exr::read(other).bitsPerChannel, 16);
    }

    void aMissingPictureOrFolderIsAnError()
    {
        QString error;
        QVERIFY(!exr::write(QImage(), QStringLiteral("/nonexistent/x.exr"), {}, &error));
        QVERIFY(!error.isEmpty());
        error.clear();
        QVERIFY(!exr::write(testPicture(), QStringLiteral("/nonexistent-dir/x.exr"), {}, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!exr::read(QStringLiteral("/nonexistent/x.exr")).ok);
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestExr>(argc, argv);
}
#include "test_exr.moc"
