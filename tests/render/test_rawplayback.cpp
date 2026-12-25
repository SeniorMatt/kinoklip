#include "media/ImageSequence.h"
#include "media/VideoDecoder.h"
#if __has_include("media/RawDevelop.h")
#include "media/RawDevelop.h"
#define KK_NEW 1
#endif
#include <QDataStream>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>
using namespace kk;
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

} // namespace

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    constexpr int kFrames = 48;
    for (const int width : {1920, 3840}) {
        for (const bool jpeg : {false, true}) {
            QTemporaryDir dir;
            Dng dng;
            dng.width = width;
            dng.height = width * 9 / 16;
            dng.bits = 12;
            dng.losslessJpeg = jpeg;
            const auto name = [&](int n) { return dir.filePath(QStringLiteral("a_%1.dng").arg(n, 3, 10, QLatin1Char('0'))); };
            if (!writeDng(name(0), dng))
                return 1;
            for (int n = 1; n < kFrames; ++n)
                QFile::copy(name(0), name(n));
            QString path = dir.filePath(QStringLiteral("a_%03d.dng")) + QStringLiteral("#fps=24");
#ifdef KK_NEW
            path = media::rawRenderPath(path, {}, true, false); // as playback opens it
            const char* build = "new";
#else
            const char* build = "v0.19.0";
#endif
            media::VideoDecoder decoder;
            if (!decoder.open(path))
                return 2;
            QElapsedTimer timer;
            timer.start();
            for (int n = 1; n < kFrames; ++n) {
                if (!decoder.decodeFrame((int64_t(2 * n + 1) * 1000000) / 48))
                    return 3;
            }
            std::printf("BENCH %s %dp %s: %.1f ms/frame\n", build, dng.height,
                jpeg ? "lossless JPEG" : "packed", double(timer.nsecsElapsed()) / 1e6 / (kFrames - 1));
            std::fflush(stdout);
        }
    }
    return 0;
}
