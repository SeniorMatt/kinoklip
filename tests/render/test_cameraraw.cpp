// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 376: CinemaDNG sequences and DNG photos, and the Camera Raw settings. The DNG files are
// written here from known linear values.
#include "RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/MediaItem.h"
#include "export/MediaTransfer.h"
#include "core/MediaPool.h"
#include "core/Serialization.h"
#include "core/VideoEffectKeys.h"
#include "media/AudioDecoder.h"
#include "media/FolderScan.h"
#include "media/ImageLoader.h"
#include "media/MediaCache.h"
#include "media/MediaInfo.h"
#include "media/MediaSource.h"
#include "media/MediaInfo.h"
#include "media/RawDevelop.h"
#include "media/VideoDecoder.h"
#include "media/WavWriter.h"
#include "pack/ProjectArchive.h"
#include "pack/ProjectPackage.h"
#include "render/Compositor.h"
#include "ui/common/CameraRawForm.h"

#include <QComboBox>
#include <QDataStream>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardPaths>
#include <QThread>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>

using namespace kk;
using namespace kk::test;

namespace {

constexpr int kWidth = 64;
constexpr int kHeight = 32;
using Colour = std::array<double, 3>;
/// Four vertical strips of linear camera-independent colours (1.0 = white).
using Strips = std::array<Colour, 4>;

const Strips kGreys {
    {{0.05, 0.05, 0.05}, {0.18, 0.18, 0.18}, {0.5, 0.5, 0.5}, {0.9, 0.9, 0.9}}};

struct Dng
{
    Strips strips = kGreys;
    Colour neutral {0.5, 1.0, 0.625}; ///< AsShotNeutral
    int bits = 16;
    bool losslessJpeg = false;
    int rate = 0; ///< FrameRate numerator over 1001; 0 = no tag
    bool timecode = false; ///< 01:02:03:04
    int width = kWidth;
    int height = kHeight;
};

/// Lossless JPEG (SOF3), one component, predictor 1, every difference category 5 bits long.
QByteArray losslessJpeg(const std::vector<int>& values, int width, int height, int bits)
{
    QByteArray out;
    auto put = [&out](int byte) { out.append(char(byte)); };
    auto word = [&put](int v) {
        put(v >> 8);
        put(v & 0xFF);
    };
    word(0xFFD8);
    word(0xFFC4);
    word(2 + 1 + 16 + 17);
    put(0);
    for (int length = 1; length <= 16; ++length)
        put(length == 5 ? 17 : 0);
    for (int category = 0; category <= 16; ++category)
        put(category);
    word(0xFFC3);
    word(2 + 6 + 3);
    put(bits);
    word(height);
    word(width);
    put(1);
    put(1);
    put(0x11);
    put(0);
    word(0xFFDA);
    word(2 + 1 + 2 + 3);
    put(1);
    put(1);
    put(0);
    put(1); // predictor: the value to the left
    put(0);
    put(0);
    quint32 pending = 0;
    int count = 0;
    auto push = [&](quint32 value, int n) {
        for (int i = n - 1; i >= 0; --i) {
            pending = (pending << 1) | ((value >> i) & 1);
            if (++count == 8) {
                put(int(pending));
                if (pending == 0xFF)
                    put(0);
                pending = 0;
                count = 0;
            }
        }
    };
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int predicted = x > 0 ? values[size_t(y * width + x - 1)]
                : y > 0                 ? values[size_t((y - 1) * width)]
                                        : 1 << (bits - 1);
            const int diff = values[size_t(y * width + x)] - predicted;
            int category = 0;
            for (int a = std::abs(diff); a; a >>= 1)
                ++category;
            push(quint32(category), 5);
            if (category)
                push(quint32(diff < 0 ? diff + (1 << category) - 1 : diff), category);
        }
    }
    if (count)
        push(0xFF, 8 - count);
    word(0xFFD9);
    return out;
}

/// A little-endian DNG with an RGGB mosaic whose camera is linear sRGB.
bool writeDng(const QString& path, const Dng& dng)
{
    const int white = (1 << dng.bits) - 1;
    const int black = white / 16;
    const int width = dng.width;
    const int height = dng.height;
    std::vector<int> mosaic(size_t(width) * size_t(height));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int c = (y & 1) + (x & 1); // 0 red, 1 green, 2 blue
            const double v = dng.strips[size_t(x * 4 / width)][size_t(c)] * dng.neutral[size_t(c)];
            mosaic[size_t(y * width + x)]
                = black + int(std::lround(std::min(v, 1.0) * (white - black)));
        }
    }
    QByteArray pixels;
    if (dng.losslessJpeg) {
        pixels = losslessJpeg(mosaic, width, height, dng.bits);
    } else if (dng.bits == 16) {
        for (const int v : mosaic) {
            pixels.append(char(v & 0xFF));
            pixels.append(char(v >> 8));
        }
    } else { // packed, most significant bit first, rows on a byte boundary
        for (int y = 0; y < height; ++y) {
            quint32 pending = 0;
            int count = 0;
            for (int x = 0; x < width; ++x) {
                pending = (pending << dng.bits) | quint32(mosaic[size_t(y * width + x)]);
                count += dng.bits;
                while (count >= 8) {
                    count -= 8;
                    pixels.append(char((pending >> count) & 0xFF));
                }
            }
            if (count)
                pixels.append(char((pending << (8 - count)) & 0xFF));
        }
    }

    struct Entry
    {
        int tag;
        int type;
        quint32 count;
        QByteArray value;
    };
    std::vector<Entry> entries;
    auto pack = [](auto... values) {
        QByteArray b;
        QDataStream s(&b, QIODevice::WriteOnly);
        s.setByteOrder(QDataStream::LittleEndian);
        (s << ... << values);
        return b;
    };
    auto shortTag = [&](int tag, int v) { entries.push_back({tag, 3, 1, pack(quint16(v))}); };
    auto longTag = [&](int tag, quint32 v) { entries.push_back({tag, 4, 1, pack(v)}); };
    auto text = [&](int tag, const char* s) {
        entries.push_back({tag, 2, quint32(qstrlen(s) + 1), QByteArray(s, qstrlen(s) + 1)});
    };
    auto rationals = [&](int tag, int type, std::initializer_list<double> values) {
        QByteArray b;
        for (const double v : values)
            b += pack(qint32(std::lround(v * 10000)), qint32(10000));
        entries.push_back({tag, type, quint32(values.size()), b});
    };
    longTag(254, 0);
    longTag(256, quint32(width));
    longTag(257, quint32(height));
    shortTag(258, dng.bits);
    shortTag(259, dng.losslessJpeg ? 7 : 1);
    shortTag(262, 32803);
    text(271, "Test");
    text(272, "TestCam");
    longTag(273, 8); // the pixels follow the header
    shortTag(274, 1);
    shortTag(277, 1);
    longTag(278, quint32(height));
    longTag(279, quint32(pixels.size()));
    shortTag(284, 1);
    entries.push_back({33421, 3, 2, pack(quint16(2), quint16(2))});
    entries.push_back({33422, 1, 4, pack(quint8(0), quint8(1), quint8(1), quint8(2))});
    entries.push_back({50706, 1, 4, pack(quint8(1), quint8(4), quint8(0), quint8(0))});
    text(50708, "Test TestCam");
    longTag(50714, quint32(black));
    longTag(50717, quint32(white));
    rationals(50721, 10,
        {3.2406, -1.5372, -0.4986, -0.9689, 1.8758, 0.0415, 0.0557, -0.2040, 1.0570});
    rationals(50728, 5, {dng.neutral[0], dng.neutral[1], dng.neutral[2]});
    shortTag(50778, 21);
    if (dng.timecode)
        entries.push_back({51043, 1, 8,
            pack(quint8(0x04), quint8(0x03), quint8(0x02), quint8(0x01), quint32(0))});
    if (dng.rate)
        entries.push_back({51044, 10, 1, pack(qint32(dng.rate), qint32(1001))});

    QByteArray file = "II";
    file += pack(quint16(42), quint32(0));
    file += pixels;
    if (file.size() % 2)
        file.append('\0');
    std::vector<quint32> offsets;
    for (const Entry& e : entries) {
        offsets.push_back(quint32(file.size()));
        if (e.value.size() > 4) {
            file += e.value;
            if (file.size() % 2)
                file.append('\0');
        }
    }
    const quint32 ifd = quint32(file.size());
    file += pack(quint16(entries.size()));
    for (size_t i = 0; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        file += pack(quint16(e.tag), quint16(e.type), e.count);
        file += e.value.size() > 4 ? pack(offsets[i]) : e.value.leftJustified(4, '\0');
    }
    file += pack(quint32(0));
    file.replace(4, 4, pack(ifd));
    QFile out(path);
    return out.open(QIODevice::WriteOnly) && out.write(file) == file.size();
}

int srgb8(double v)
{
    v = std::clamp(v, 0.0, 1.0);
    return int(std::lround(
        255.0 * (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055)));
}

/// The centre of strip @p i of a picture of any size.
QRgb strip(const QImage& image, int i)
{
    return image.isNull() ? 0 : image.pixel((2 * i + 1) * image.width() / 8, image.height() / 2);
}

bool near(QRgb pixel, const Colour& linear, int tolerance = 3)
{
    const bool ok = std::abs(qRed(pixel) - srgb8(linear[0])) <= tolerance
        && std::abs(qGreen(pixel) - srgb8(linear[1])) <= tolerance
        && std::abs(qBlue(pixel) - srgb8(linear[2])) <= tolerance;
    if (!ok)
        qWarning() << "got" << qRed(pixel) << qGreen(pixel) << qBlue(pixel) << "wanted"
                   << srgb8(linear[0]) << srgb8(linear[1]) << srgb8(linear[2]);
    return ok;
}

CameraRaw clipSettings()
{
    CameraRaw r;
    r.decode = RawDecode::Clip;
    return r;
}

media::LoadedImage develop(const QString& file, const CameraRaw& settings, bool half = false)
{
    media::RawOptions o;
    o.settings = settings;
    o.halfSize = half;
    return media::ImageLoader::load(media::makeRawPath(file, o));
}

QImage draw(Compositor& compositor, const QString& path, const CameraRaw& settings,
    int64_t frame = 0, double exposureEffect = 0, bool exporting = true, bool managed = false)
{
    TimelineData tl = emptyTimeline(kWidth, kHeight, {24000, 1001}); // one frame each
    tl.colorManagement.managed = managed;
    ClipData clip = mediaClip(tl, QStringLiteral("raw"), 0, 10, 0, 400000);
    clip.attributes.cameraRaw = settings;
    if (exposureEffect != 0) {
        EffectInstance e = EffectRegistry::instance().createEffect(
            QLatin1String(fxid::Exposure), tl.allocateId());
        e.params.setBase(fxkeys::Exposure, exposureEffect);
        clip.effects.push_back(e);
    }
    addClip(tl, TrackType::Video, 0, clip);
    RenderRequest rq;
    rq.timeline = snap(tl);
    rq.frame = frame;
    rq.outputs = OutputImage;
    rq.exportDecode = exporting;
    auto media = std::make_shared<MediaPathMap>();
    media->insert(QStringLiteral("raw"), path);
    rq.media = media;
    const RenderedFramePtr f = compositor.renderAsync(std::move(rq)).get();
    return f && f->ok ? f->image.convertToFormat(QImage::Format_ARGB32_Premultiplied) : QImage();
}

} // namespace

class TestCameraRaw : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        if (!media::ImageLoader::hasRawSupport())
            QSKIP("built without LibRaw");
    }

    void everyDepthAndLosslessJpeg_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("jpeg");
        QTest::newRow("10 packed") << 10 << false;
        QTest::newRow("12 packed") << 12 << false;
        QTest::newRow("14 packed") << 14 << false;
        QTest::newRow("16") << 16 << false;
        QTest::newRow("12 lossless jpeg") << 12 << true;
        QTest::newRow("16 lossless jpeg") << 16 << true;
    }

    void everyDepthAndLosslessJpeg()
    {
        QFETCH(int, bits);
        QFETCH(bool, jpeg);
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("photo.dng"));
        Dng dng;
        dng.bits = bits;
        dng.losslessJpeg = jpeg;
        dng.strips = {{{0.5, 0.2, 0.1}, {0.1, 0.5, 0.2}, {0.2, 0.1, 0.5}, {0.5, 0.5, 0.5}}};
        QVERIFY(writeDng(path, dng));
        const media::LoadedImage loaded = develop(path, clipSettings());
        QVERIFY2(!loaded.image.isNull(), qPrintable(loaded.error));
        QCOMPARE(loaded.image.size(), QSize(kWidth, kHeight));
        QVERIFY(loaded.extended.isNull());
        for (int i = 0; i < 4; ++i)
            QVERIFY(near(strip(loaded.image, i), dng.strips[size_t(i)]));
        const media::LoadedImage half = develop(path, clipSettings(), true);
        QCOMPARE(half.image.size(), QSize(kWidth / 2, kHeight / 2));
        for (int i = 0; i < 4; ++i)
            QVERIFY(near(strip(half.image, i), dng.strips[size_t(i)]));
        // A photo without settings is what it always was: half size.
        QCOMPARE(media::probe(path).width, kWidth / 2);
    }

    void exposureHighlightsAndRecovery()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("bright.dng"));
        Dng dng;
        // Red is brighter than white after the white balance, but nothing clipped.
        dng.strips = {{{1.6, 0.5, 0.5}, {0.18, 0.18, 0.18}, {0.5, 0.5, 0.5}, {0.9, 0.9, 0.9}}};
        QVERIFY(writeDng(path, dng));
        CameraRaw r = clipSettings();
        r.exposure = -1.0;
        media::LoadedImage loaded = develop(path, r);
        QVERIFY(near(strip(loaded.image, 0), {0.5, 0.25, 0.25}));
        QVERIFY(near(strip(loaded.image, 2), {0.25, 0.25, 0.25}));
        r.highlightRecovery = true;
        loaded = develop(path, r);
        QVERIFY(near(strip(loaded.image, 0), {0.8, 0.25, 0.25}));
        r.exposure = 0.0;
        loaded = develop(path, r);
        QVERIFY(!loaded.extended.isNull()); // kept for the grade
        QCOMPARE(loaded.extended.format(), QImage::Format_RGBA16FPx4_Premultiplied);

        CameraRaw darker = clipSettings();
        darker.highlights = -100;
        const QImage low = develop(path, darker).image;
        QVERIFY(qGreen(strip(low, 3)) < srgb8(0.9) - 20);
        QVERIFY(std::abs(qGreen(strip(low, 1)) - srgb8(0.18)) <= 3);
        CameraRaw lifted = clipSettings();
        lifted.shadows = 100;
        const QImage up = develop(path, lifted).image;
        QVERIFY(qGreen(strip(up, 1)) > srgb8(0.18) + 10);
        QVERIFY(std::abs(qGreen(strip(up, 3)) - srgb8(0.9)) <= 3);
    }

    void whiteBalance()
    {
        const std::array<double, 9> srgb {
            3.2406, -1.5372, -0.4986, -0.9689, 1.8758, 0.0415, 0.0557, -0.2040, 1.0570};
        const auto d65 = media::rawWhiteMultipliers(srgb, 6504, 0);
        QVERIFY(std::abs(d65[0] - 1.0f) < 0.02f && std::abs(d65[2] - 1.0f) < 0.02f);
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("grey.dng"));
        Dng dng;
        dng.neutral = {1.0, 1.0, 1.0};
        QVERIFY(writeDng(path, dng));
        CameraRaw r = clipSettings();
        r.whiteBalance = RawWhiteBalance::Tungsten;
        QRgb p = strip(develop(path, r).image, 1);
        QVERIFY(qBlue(p) > qRed(p) + 30);
        r.whiteBalance = RawWhiteBalance::Custom;
        r.temperature = 10000;
        p = strip(develop(path, r).image, 1);
        QVERIFY(qRed(p) > qBlue(p) + 10);
        r.temperature = 6504;
        r.tint = 100;
        p = strip(develop(path, r).image, 1);
        QVERIFY(qRed(p) > qGreen(p) && qBlue(p) > qGreen(p)); // magenta
        r.whiteBalance = RawWhiteBalance::AsShot;
        QVERIFY(near(strip(develop(path, r).image, 1), kGreys[1]));
    }

    void pathsCarryTheSettings()
    {
        const QString file = QStringLiteral("/x/a_%04d.dng#fps=24");
        CameraRaw r = clipSettings();
        r.exposure = 1.25;
        r.tint = -7;
        r.highlightRecovery = true;
        const QString path = media::rawRenderPath(file, r, false, true);
        media::RawOptions o;
        bool found = false;
        QCOMPARE(media::splitRawPath(path, &o, &found), file);
        QVERIFY(found && o.frame && !o.halfSize);
        QCOMPARE(o.settings, r);
        QVERIFY(media::isRawPath(path));
        // Defaults: a sequence plays at half size only.
        QCOMPARE(media::rawRenderPath(file, {}, false, false), file);
        QCOMPARE(media::rawRenderPath(file, {}, true, true), file);
        QVERIFY(media::rawRenderPath(file, {}, true, false) != file);
        const QString photo = QStringLiteral("/x/p.dng");
        QCOMPARE(media::rawRenderPath(photo, {}, true, false), photo);
        // An export is full quality and keeps the photo's size on the timeline.
        media::RawOptions exported;
        (void)media::splitRawPath(media::rawRenderPath(photo, {}, false, true), &exported);
        QVERIFY(!exported.halfSize && exported.halfGeometry);
        QCOMPARE(media::rawRenderPath(QStringLiteral("/x/a.mov"), r, true, false),
            QStringLiteral("/x/a.mov"));
    }

    void savedAndLoaded()
    {
        ClipData clip;
        CameraRaw& r = clip.attributes.cameraRaw;
        r = clipSettings();
        r.whiteBalance = RawWhiteBalance::Custom;
        r.temperature = 4300;
        r.tint = 12;
        r.exposure = -0.7;
        r.highlights = -30;
        r.shadows = 40;
        r.highlightRecovery = true;
        r.sharpness = 25;
        r.quality = RawQuality::Half;
        const ClipData back = serialization::clipFromJson(serialization::clipToJson(clip));
        QCOMPARE(back.attributes.cameraRaw, r);
        clip.attributes.cameraRaw = {};
        QVERIFY(!serialization::clipToJson(clip).contains(QLatin1String("attributes")));
    }

    void sequenceWithRateTimecodeGapAndSound()
    {
        QTemporaryDir dir;
        Dng dng;
        dng.rate = 24000;
        dng.timecode = true;
        for (const int n : {0, 1, 3}) {
            dng.strips[0] = {0.1 + 0.2 * n, 0.1 + 0.2 * n, 0.1 + 0.2 * n};
            QVERIFY(writeDng(dir.filePath(QStringLiteral("shot_%1.dng").arg(n, 4, 10, QLatin1Char('0'))), dng));
        }
        {
            media::WavWriter wav;
            QVERIFY(wav.open(dir.filePath(QStringLiteral("shot.wav")), 48000, 2, 16));
            const std::vector<float> samples(9600, 0.25f);
            QVERIFY(wav.write(samples.data(), 4800));
            QVERIFY(wav.close());
        }
        const media::FolderScanResult scan = media::scanMediaFolder(dir.path(), {});
        QVERIFY(scan.ok);
        QStringList sequences;
        for (const QString& f : scan.root.files)
            if (f.contains(QLatin1String(".dng")))
                sequences << f;
        QCOMPARE(sequences.size(), 1);
        const QString path = sequences.first();
        QVERIFY2(path.endsWith(QLatin1String("#fps=24000/1001")), qPrintable(path));
        const media::MediaInfo info = media::probe(path);
        QVERIFY2(info.valid, qPrintable(info.error));
        QCOMPARE(info.frameRate, (Rational {24000, 1001}));
        QCOMPARE(info.startTimecode, QStringLiteral("01:02:03:04"));
        QCOMPARE(info.sequenceMissingFrames, 1);
        QCOMPARE(info.width, kWidth);
        QVERIFY(info.hasAudio);
        QCOMPARE(info.audioChannels, 2);
        media::AudioDecoder audio;
        QVERIFY(audio.open(path));
        std::vector<float> read(200);
        QCOMPARE(audio.read(100, read.data(), 100), 100);
        QVERIFY(std::abs(read[0] - 0.25f) < 0.01f);

        Compositor cpu(Compositor::Options {.forceCpu = true});
        const QImage second = draw(cpu, path, {}, 1);
        QVERIFY(near(strip(second, 0), {0.3, 0.3, 0.3}));
        QVERIFY(near(strip(draw(cpu, path, {}, 3), 0), {0.7, 0.7, 0.7}));
        QCOMPARE(draw(cpu, path, {}, 2), second); // the gap holds the frame before
        // Half-size decoding keeps the clip's size.
        CameraRaw half;
        half.quality = RawQuality::Half;
        media::VideoDecoder decoder;
        QVERIFY(decoder.open(media::rawRenderPath(path, half, false, false)));
        QCOMPARE(decoder.info().displayWidth, kWidth);
        QVERIFY(near(strip(draw(cpu, path, half, 1, 0, false), 0), {0.3, 0.3, 0.3}));
    }

    void cardAndProcessorAgree()
    {
        Compositor gpu;
        if (!gpu.isGpu() && qEnvironmentVariableIsSet("KK_REQUIRE_GL"))
            QFAIL("no OpenGL, though this run is meant to have it");
        if (!gpu.isGpu())
            QSKIP("no OpenGL");
        Compositor cpu(Compositor::Options {.forceCpu = true});
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("photo.dng"));
        Dng dng;
        dng.strips = {{{1.6, 0.5, 0.5}, {0.1, 0.5, 0.2}, {0.2, 0.1, 0.5}, {0.5, 0.5, 0.5}}};
        QVERIFY(writeDng(path, dng));
        CameraRaw r = clipSettings();
        r.exposure = -0.5;
        r.shadows = 30;
        r.quality = RawQuality::Full;
        const QImage a = draw(gpu, path, r);
        const QImage b = draw(cpu, path, r);
        QVERIFY(!a.isNull() && !b.isNull());
        for (int i = 0; i < 4; ++i) {
            const QRgb x = strip(a, i), y = strip(b, i);
            QVERIFY(std::abs(qRed(x) - qRed(y)) <= 1 && std::abs(qGreen(x) - qGreen(y)) <= 1
                && std::abs(qBlue(x) - qBlue(y)) <= 1);
        }
        // Highlights above 1.0 reach the clip's Exposure effect.
        r = clipSettings();
        r.highlightRecovery = true;
        r.quality = RawQuality::Full;
        QVERIFY(std::abs(qRed(strip(draw(gpu, path, r), 0)) - 255) <= 1);
        QVERIFY(std::abs(qRed(strip(draw(gpu, path, r, 0, -2), 0)) - srgb8(0.4)) <= 2);
    }

    void settingsReachThumbnailsCompositingAndArchive()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath(QStringLiteral("shot"));
        const QDir shot(dir.filePath(QStringLiteral("shot")));
        Dng dng;
        for (const int n : {0, 1})
            QVERIFY(writeDng(shot.filePath(QStringLiteral("a_%1.dng").arg(n, 3, 10, QLatin1Char('0'))), dng));
        {
            media::WavWriter wav; // named like the folder
            QVERIFY(wav.open(shot.filePath(QStringLiteral("shot.wav")), 48000, 1, 16));
            const std::vector<float> samples(480, 0.25f);
            QVERIFY(wav.write(samples.data(), 480));
            QVERIFY(wav.close());
        }
        const QString path = shot.filePath(QStringLiteral("a_%03d.dng")) + QStringLiteral("#fps=24000/1001");

        QVERIFY(media::mediaExists(path)); // a sequence is not "offline"

        MediaItem item;
        item.id = QStringLiteral("m");
        item.path = path;
        QCOMPARE(mediaPathOf(item), path);
        item.attributes.cameraRaw = clipSettings();
        item.attributes.cameraRaw.exposure = -1.0;
        media::RawOptions o;
        QCOMPARE(media::splitRawPath(mediaPathOf(item), &o), path);
        QCOMPARE(o.settings, item.attributes.cameraRaw); // Media In opens it with these

        auto& cache = media::MediaCache::instance();
        cache.setCacheDirectory(dir.filePath(QStringLiteral("cache")));
        QSignalSpy ready(&cache, &media::MediaCache::thumbnailReady);
        const auto thumbnail = [&] {
            QImage image;
            QTest::qWaitFor([&] { return !(image = cache.thumbnail(path, 0, 32)).isNull(); }, 10000);
            return image;
        };
        QVERIFY(near(strip(thumbnail(), 2), kGreys[2], 4));
        cache.setCameraRaw({{path, item.attributes.cameraRaw}});
        QVERIFY(near(strip(thumbnail(), 2), {0.25, 0.25, 0.25}, 4));
        cache.setCameraRaw({});

        QJsonObject stored {{QStringLiteral("id"), QStringLiteral("m")}, {QStringLiteral("path"), path}};
        const QJsonObject root {
            {QStringLiteral("mediaPool"), QJsonObject {{QStringLiteral("items"), QJsonArray {stored}}}}};
        const QString folder = dir.filePath(QStringLiteral("out.dra"));
        const pack::ArchiveResult result = pack::exportArchive(
            QJsonDocument(root).toJson(), dir.path(), QStringLiteral("p"), folder, {});
        QVERIFY2(result.status == pack::Status::Ok, qPrintable(result.error));
        const QDir copy(folder + QStringLiteral("/Media/001"));
        const QString copied = copy.filePath(QStringLiteral("a_%03d.dng"));
        QVERIFY2(!media::sidecarAudio(copied).isEmpty(), qPrintable(copy.entryList().join(u' ')));
        QVERIFY(QFileInfo::exists(copy.filePath(QStringLiteral("a_001.dng"))));
    }

    /// Frames decoded ahead are the frames asked for, in order and after a jump.
    void playingInOrderAndJumping()
    {
        QTemporaryDir dir;
        Dng dng;
        for (int n = 0; n < 12; ++n) {
            dng.strips[0] = {0.05 * (n + 1), 0.05 * (n + 1), 0.05 * (n + 1)};
            QVERIFY(writeDng(dir.filePath(QStringLiteral("s_%1.dng").arg(n, 3, 10, QLatin1Char('0'))), dng));
        }
        media::VideoDecoder decoder;
        QVERIFY(decoder.open(dir.filePath(QStringLiteral("s_%03d.dng#fps=24"))));
        for (const int n : {0, 1, 2, 3, 4, 5, 9, 10, 11, 2, 3}) {
            const QImage image = decoder.frameAt((int64_t(n) * 1000000 + 12) / 24);
            QVERIFY(near(strip(image, 0), {0.05 * (n + 1), 0.05 * (n + 1), 0.05 * (n + 1)}));
        }
    }

    /// Times for a 4K 12-bit sequence, printed for the log (no limit: runners differ).
    void benchmark4k()
    {
        QTemporaryDir dir;
        Dng dng;
        dng.width = 3840;
        dng.height = 2160;
        dng.bits = 12;
        constexpr int kFrames = 24;
        for (const bool jpeg : {false, true}) {
            dng.losslessJpeg = jpeg;
            const QString base = dir.filePath(jpeg ? QStringLiteral("j_") : QStringLiteral("p_"));
            QVERIFY(writeDng(base + QStringLiteral("000.dng"), dng));
            for (int n = 1; n < kFrames; ++n)
                QVERIFY(QFile::copy(base + QStringLiteral("000.dng"),
                    base + QStringLiteral("%1.dng").arg(n, 3, 10, QLatin1Char('0'))));
            const QString path = base + QStringLiteral("%03d.dng#fps=24");
            const auto play = [&](const QString& p, int frames) {
                media::VideoDecoder decoder;
                if (!decoder.open(p))
                    return -1.0;
                QElapsedTimer timer;
                timer.start();
                for (int n = 1; n <= frames; ++n) {
                    if (!decoder.decodeFrame((int64_t(n % kFrames) * 1000000 + 12) / 24))
                        return -1.0;
                }
                return double(timer.nsecsElapsed()) / 1e6 / frames;
            };
            const double playing = play(media::rawRenderPath(path, {}, true, false), kFrames - 1);
            const double full = play(path, 8);
            // One frame again with other settings: the file is not read a second time.
            CameraRaw r = clipSettings();
            const QString file = base + QStringLiteral("005.dng");
            QElapsedTimer timer;
            timer.start();
            QVERIFY(!develop(file, r, true).image.isNull());
            const double first = double(timer.nsecsElapsed()) / 1e6;
            r.exposure = 0.5;
            timer.restart();
            QVERIFY(!develop(file, r, true).image.isNull());
            const double again = double(timer.nsecsElapsed()) / 1e6;
            qInfo("BENCH 4K 12-bit %s: playback %.1f ms/frame, full quality %.1f ms/frame, "
                  "one half frame %.1f ms, after a slider %.1f ms (%d threads)",
                jpeg ? "lossless JPEG" : "packed", playing, full, first, again,
                QThread::idealThreadCount());
            QVERIFY(playing > 0 && full > 0);
        }
    }

    void benchmarkParts()
    {
        std::vector<float> rgb(size_t(1920) * 1080 * 3, 0.3f);
        QImage picture, extended;
        QElapsedTimer timer;
        timer.start();
        media::developRaw(rgb, 1920, 1080, clipSettings(), 0.0, &picture, &extended);
        qInfo("BENCH development of 1080p alone: %.1f ms", double(timer.nsecsElapsed()) / 1e6);
        QTemporaryDir dir;
        Dng dng;
        dng.width = 3840;
        dng.height = 2160;
        dng.bits = 12;
        const QString file = dir.filePath(QStringLiteral("a.dng"));
        QVERIFY(writeDng(file, dng));
        timer.restart();
        QVERIFY(!develop(file, clipSettings(), true).image.isNull());
        qInfo("BENCH 4K packed, half frame, first read: %.1f ms", double(timer.nsecsElapsed()) / 1e6);
    }

    /// A colour managed project reads the developed picture as linear light: grey 18 % comes
    /// out as 0.18^(1/2.4) in the Rec.709 gamma 2.4 timeline and output space.
    void colourManaged()
    {
        QTemporaryDir dir;
        for (const int n : {0, 1})
            QVERIFY(writeDng(dir.filePath(QStringLiteral("m_%1.dng").arg(n)), Dng {}));
        const QString path = dir.filePath(QStringLiteral("m_%d.dng")) + QStringLiteral("#fps=24000/1001");
        const auto matches = [](const QImage& image) {
            for (const int i : {1, 2}) {
                const int expected = int(std::lround(255.0 * std::pow(kGreys[i][1], 1.0 / 2.4)));
                if (std::abs(qGreen(strip(image, i)) - expected) > 3)
                    return false;
            }
            return true;
        };
        Compositor cpu(Compositor::Options {.forceCpu = true});
        Compositor gpu;
        if (!gpu.isGpu() && qEnvironmentVariableIsSet("KK_REQUIRE_GL"))
            QFAIL("no OpenGL, though this run is meant to have it");
        for (Compositor* c : {&cpu, &gpu}) {
            for (const bool exporting : {true, false}) {
                const QImage image
                    = draw(*c, path, CameraRaw {}, 0, 0, exporting, /*managed*/ true);
                QVERIFY2(matches(image), exporting ? "export" : "viewer");
            }
            QVERIFY(near(strip(draw(*c, path, CameraRaw {}), 2), kGreys[2])); // unmanaged as before
        }
        // Brighter than white is still there for an effect to bring back (graphics card).
        if (gpu.isGpu()) {
            CameraRaw bright = clipSettings();
            bright.exposure = 2.0;
            bright.highlightRecovery = true;
            const QImage back = draw(gpu, path, bright, 0, -2.0, true, true);
            // Two greys that are both above white: told apart only if neither was clipped.
            QVERIFY2(qGreen(strip(back, 3)) > qGreen(strip(back, 2)) + 10,
                qPrintable(QStringLiteral("%1 %2")
                        .arg(qGreen(strip(back, 2)))
                        .arg(qGreen(strip(back, 3)))));
        }

        auto& cache = media::MediaCache::instance();
        cache.setCacheDirectory(dir.filePath(QStringLiteral("cache")));
        cm::ColorManagement managed;
        managed.managed = true;
        cache.setColorManagement(managed, {});
        QImage thumbnail;
        QTest::qWaitFor([&] { return !(thumbnail = cache.thumbnail(path, 0, 32)).isNull(); }, 10000);
        cache.setColorManagement({}, {});
        QVERIFY(matches(thumbnail));
    }

    /// The sound of a DNG folder is stored in single-file projects, copied and moved by Media
    /// Management and found again after relinking.
    void soundGoesAlong()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("card/shot")));
        const QDir shot(dir.filePath(QStringLiteral("card/shot")));
        for (const int n : {0, 1, 2})
            QVERIFY(writeDng(shot.filePath(QStringLiteral("a_%1.dng").arg(n, 3, 10, QLatin1Char('0'))), Dng {}));
        {
            media::WavWriter wav;
            QVERIFY(wav.open(shot.filePath(QStringLiteral("shot.wav")), 48000, 1, 16));
            const std::vector<float> samples(4800, 0.25f);
            QVERIFY(wav.write(samples.data(), 4800));
            QVERIFY(wav.close());
        }
        const QString path = shot.filePath(QStringLiteral("a_%03d.dng")) + QStringLiteral("#fps=24");

        QString error;
        auto package = pack::ProjectPackage::create(dir.filePath(QStringLiteral("p.kinoklip")), &error);
        QVERIFY2(package, qPrintable(error));
        QVector<pack::ProjectPackage::Added> added;
        QCOMPARE(package->addMedia({path}, &added, {}, &error), pack::Status::Ok);
        QVERIFY(!media::sidecarAudio(added[0].path).isEmpty());
        QVERIFY(media::mediaExists(added[0].path));
        QVERIFY(media::probe(added[0].path).hasAudio);

        MediaItem item;
        item.id = QStringLiteral("m");
        item.name = QStringLiteral("a");
        item.path = path;
        item.info = media::probe(path);
        QVERIFY(item.info.hasAudio);
        const QJsonObject stored {{QStringLiteral("id"), item.id}, {QStringLiteral("path"), path}};
        const QByteArray json = QJsonDocument(QJsonObject {{QStringLiteral("mediaPool"),
                                    QJsonObject {{QStringLiteral("items"), QJsonArray {stored}}}}})
                                    .toJson();
        const auto pathIn = [](const QByteArray& document) {
            return QJsonDocument::fromJson(document).object()
                .value(QLatin1String("mediaPool")).toObject()
                .value(QLatin1String("items")).toArray().at(0).toObject()
                .value(QLatin1String("path")).toString();
        };
        transfer::Options options;
        options.folder = dir.filePath(QStringLiteral("copy"));
        transfer::Result copied = transfer::run(json, dir.path(), options);
        QVERIFY2(copied.status == pack::Status::Ok, qPrintable(copied.error));
        QVERIFY(!media::sidecarAudio(pathIn(copied.json)).isEmpty());
        QVERIFY(QFileInfo::exists(shot.filePath(QStringLiteral("shot.wav"))));

        options.action = transfer::Action::Move;
        options.folder = dir.filePath(QStringLiteral("moved"));
        transfer::Result moved = transfer::run(json, dir.path(), options);
        QVERIFY2(moved.status == pack::Status::Ok, qPrintable(moved.error));
        transfer::removeOriginals(moved);
        const QString there = pathIn(moved.json);
        QVERIFY(!QFileInfo::exists(shot.filePath(QStringLiteral("shot.wav"))));
        QVERIFY(!media::sidecarAudio(there).isEmpty());

        // The folder is moved by hand: relinking finds the frames, and with them the sound.
        QVERIFY(QDir(dir.path()).rename(QStringLiteral("moved"), QStringLiteral("elsewhere")));
        MediaPool pool;
        item.path = there;
        const QString id = pool.addItem(item);
        QCOMPARE(pool.relinkFromFolder(dir.filePath(QStringLiteral("elsewhere"))), 1);
        QVERIFY(pool.item(id)->path.endsWith(QStringLiteral("#fps=24")));
        QVERIFY(!media::sidecarAudio(pool.item(id)->path).isEmpty());
    }

    void formShowsAndChanges()
    {
        CameraRawForm form;
        QSignalSpy spy(&form, &CameraRawForm::changed);
        auto* exposure = form.findChild<QDoubleSpinBox*>(QStringLiteral("RawExposure"));
        auto* decode = form.findChild<QComboBox*>(QStringLiteral("RawDecode"));
        auto* temperature = form.findChild<QSpinBox*>(QStringLiteral("RawTemperature"));
        QVERIFY(exposure && decode && temperature);
        QVERIFY(!exposure->isEnabled());
        form.setSettings(clipSettings());
        QCOMPARE(spy.count(), 0);
        QVERIFY(exposure->isEnabled());
        temperature->setValue(4000);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(form.settings().whiteBalance, RawWhiteBalance::Custom);
        QCOMPARE(form.settings().temperature, 4000);
        exposure->setValue(1.5);
        QCOMPARE(form.settings().exposure, 1.5);
    }
};

QTEST_MAIN(TestCameraRaw)
#include "test_cameraraw.moc"
