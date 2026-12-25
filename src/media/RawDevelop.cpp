// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/RawDevelop.h"

#include "media/ImageSequence.h"
#include "media/MediaSource.h"
#include "media/SupportedFormats.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFloat16>
#include <QRegularExpression>
#include <QStringList>
#include <QThread>
#include <QtConcurrentMap>
#include <QtEndian>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <numeric>
#include <optional>

namespace kk::media {

namespace {

const QLatin1String kRawSuffix("#raw=");

constexpr quint16 kTagSubIfds = 330;
constexpr quint16 kTagBaselineExposure = 50730;
constexpr quint16 kTagTimeCodes = 51043;
constexpr quint16 kTagFrameRate = 51044;
constexpr int kMaxIfds = 16; ///< a damaged file must not loop
constexpr int kMaxEntries = 512;

/// The path without "#raw=" and "#fps=".
QString fileOf(const QString& path)
{
    QString base = splitRawPath(path);
    const qsizetype fps = base.lastIndexOf(QLatin1String("#fps="));
    if (fps >= 0)
        base.truncate(fps);
    return base;
}

/// Reads the tags of one TIFF file.
class TiffReader
{
public:
    explicit TiffReader(const QString& path)
        : m_file(path)
    {
    }

    DngTags read()
    {
        DngTags tags;
        if (!m_file.open(QIODevice::ReadOnly))
            return tags;
        const QByteArray head = m_file.read(8);
        if (head.size() < 8 || (!head.startsWith("II") && !head.startsWith("MM")))
            return tags;
        m_little = head[0] == 'I';
        if (u16(head.constData() + 2) != 42)
            return tags;
        std::vector<quint32> todo {u32(head.constData() + 4)};
        for (int i = 0; i < kMaxIfds && i < int(todo.size()); ++i)
            readIfd(todo[size_t(i)], todo, tags);
        return tags;
    }

private:
    quint16 u16(const char* p) const
    {
        return m_little ? qFromLittleEndian<quint16>(p) : qFromBigEndian<quint16>(p);
    }
    quint32 u32(const char* p) const
    {
        return m_little ? qFromLittleEndian<quint32>(p) : qFromBigEndian<quint32>(p);
    }

    QByteArray at(quint32 offset, int size)
    {
        return m_file.seek(offset) ? m_file.read(size) : QByteArray();
    }

    void readIfd(quint32 offset, std::vector<quint32>& todo, DngTags& tags)
    {
        const QByteArray count = at(offset, 2);
        if (count.size() < 2)
            return;
        const int n = std::min<int>(u16(count.constData()), kMaxEntries);
        const QByteArray entries = at(offset + 2, n * 12);
        for (int i = 0; i + 12 <= entries.size(); i += 12) {
            const char* e = entries.constData() + i;
            const quint16 tag = u16(e);
            const quint32 values = u32(e + 4);
            const char* value = e + 8;
            if (tag == kTagSubIfds) {
                if (values == 1) {
                    todo.push_back(u32(value));
                } else {
                    const QByteArray list = at(u32(value), int(std::min<quint32>(values, 8)) * 4);
                    for (int k = 0; k + 4 <= list.size(); k += 4)
                        todo.push_back(u32(list.constData() + k));
                }
            } else if (tag == kTagFrameRate || tag == kTagBaselineExposure) {
                const QByteArray r = at(u32(value), 8);
                if (r.size() < 8)
                    continue;
                const auto num = qint32(u32(r.constData()));
                const auto den = qint32(u32(r.constData() + 4));
                if (den <= 0)
                    continue;
                if (tag == kTagFrameRate)
                    tags.frameRate = standardRate(double(num) / den);
                else
                    tags.baselineExposure = std::clamp(double(num) / den, -8.0, 8.0);
            } else if (tag == kTagTimeCodes && values >= 8) {
                const QByteArray t = at(u32(value), 4);
                if (t.size() == 4)
                    tags.timecode = timecodeText(t);
            }
        }
    }

    static Rational standardRate(double fps)
    {
        if (!(fps >= 1.0 && fps <= 1000.0))
            return {0, 1};
        const int whole = int(std::lround(fps));
        if (std::abs(fps - whole) < 0.0005)
            return {whole, 1};
        const int ntsc = int(std::ceil(fps));
        if (std::abs(fps - ntsc * 1000.0 / 1001.0) < 0.005)
            return {ntsc * 1000, 1001};
        return {int(std::lround(fps * 1000.0)), 1000};
    }

    /// SMPTE 12M timecode bytes (frames, seconds, minutes, hours; BCD with flag bits).
    static QString timecodeText(const QByteArray& t)
    {
        auto bcd = [&t](int i, int mask) {
            const int v = quint8(t[i]) & mask;
            return (v >> 4) * 10 + (v & 0x0F);
        };
        const bool drop = quint8(t[0]) & 0x40;
        return QString::asprintf("%02d:%02d:%02d%c%02d", bcd(3, 0x3F), bcd(2, 0x7F), bcd(1, 0x7F),
            drop ? ';' : ':', bcd(0, 0x3F));
    }

    QFile m_file;
    bool m_little = true;
};

float srgbCurve(float v)
{
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

float smooth(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

bool isRawPath(const QString& path)
{
    // (By the extension: categoryFor() calls every sequence path an image sequence.)
    static const QStringList kExtensions = SupportedFormats::extensions(MediaCategory::RawImage);
    return kExtensions.contains(QFileInfo(fileOf(path)).suffix().toLower());
}

QString splitRawPath(const QString& path, RawOptions* options, bool* found)
{
    const qsizetype at = path.lastIndexOf(kRawSuffix);
    if (found)
        *found = at >= 0;
    if (at < 0)
        return path;
    if (options) {
        const QStringList f = path.mid(at + kRawSuffix.size()).split(QLatin1Char(','));
        auto v = [&f](int i) { return i < f.size() ? f[i].toInt() : 0; };
        *options = {};
        options->frame = v(0) != 0;
        options->halfSize = (v(1) & 1) != 0;
        options->halfGeometry = (v(1) & 2) != 0;
        CameraRaw& r = options->settings;
        if (v(2) != 0) {
            r.decode = RawDecode::Clip;
            r.whiteBalance = RawWhiteBalance(std::clamp(v(3), 0, int(RawWhiteBalance::Custom)));
            r.temperature = v(4);
            r.tint = v(5);
            r.exposure = v(6) / 100.0;
            r.highlights = v(7);
            r.shadows = v(8);
            r.highlightRecovery = v(9) != 0;
            r.sharpness = v(10);
        }
    }
    return path.left(at);
}

QString makeRawPath(const QString& path, const RawOptions& options)
{
    const CameraRaw& r = options.settings;
    QList<int> f {options.frame ? 1 : 0,
        (options.halfSize ? 1 : 0) | (options.halfGeometry ? 2 : 0), 0};
    if (r.decode == RawDecode::Clip) {
        f[2] = 1;
        f << int(r.whiteBalance) << r.temperature << r.tint << int(std::lround(r.exposure * 100))
          << r.highlights << r.shadows << (r.highlightRecovery ? 1 : 0) << r.sharpness;
    }
    QStringList text;
    for (const int v : std::as_const(f))
        text << QString::number(v);
    return splitRawPath(path) + kRawSuffix + text.join(QLatin1Char(','));
}

QString rawRenderPath(const QString& path, const CameraRaw& settings, bool playing, bool exporting)
{
    if (!isRawPath(path))
        return path;
    RawOptions o;
    o.settings = settings;
    o.frame = ImageSequence::isSequencePath(path);
    switch (settings.quality) {
    case RawQuality::Auto:
        o.halfSize = !exporting && (playing || !o.frame);
        o.halfGeometry = exporting && !o.frame;
        break;
    case RawQuality::Full:
        o.halfSize = false;
        break;
    case RawQuality::Half:
        o.halfSize = !exporting;
        o.halfGeometry = exporting && !o.frame;
        break;
    }
    // Without a suffix: a sequence is developed full size, a photo as it always was (half).
    if (settings.decode == RawDecode::Metadata && !o.halfGeometry && o.halfSize != o.frame)
        return path;
    return makeRawPath(path, o);
}

bool isDevelopedRaw(const QString& path)
{
    RawOptions options;
    bool found = false;
    const QString file = splitRawPath(path, &options, &found);
    if (!isRawPath(file))
        return false;
    return ImageSequence::isSequencePath(file)
        || (found && options.settings.decode == RawDecode::Clip);
}

QString rawThumbnailPath(const QString& path, const CameraRaw& settings)
{
    if (!isRawPath(path))
        return path;
    RawOptions o;
    o.settings = settings;
    o.frame = ImageSequence::isSequencePath(path);
    o.halfSize = true;
    return makeRawPath(path, o);
}

DngTags readDngTags(const QString& file)
{
    return TiffReader(file).read();
}

QString sidecarAudio(const QString& sequencePath)
{
    QString pattern;
    if (!ImageSequence::parsePath(sequencePath, &pattern, nullptr)
        || !pattern.endsWith(QLatin1String(".dng"), Qt::CaseInsensitive))
        return {};
    const QFileInfo info(pattern);
    QString prefix = info.fileName();
    prefix.truncate(std::max<qsizetype>(prefix.indexOf(QLatin1Char('%')), 0));
    static const QRegularExpression kSeparators(QStringLiteral("[ ._-]+$"));
    prefix.remove(kSeparators);
    const QDir dir = info.dir();
    QStringList names;
    if (!prefix.isEmpty())
        names << prefix;
    names << dir.dirName();
    for (const QString& name : std::as_const(names)) {
        for (const char* ext : {".wav", ".WAV"}) {
            const QString file = dir.filePath(name + QLatin1String(ext));
            if (mediaExists(file)) // also inside a single-file project
                return file;
        }
    }
    return {};
}

QString sidecarAudioName(
    const QString& wav, const QString& sequencePath, const QString& folderName)
{
    QString pattern;
    const QFileInfo file(wav);
    if (ImageSequence::parsePath(sequencePath, &pattern, nullptr)
        && file.completeBaseName() == QFileInfo(pattern).dir().dirName())
        return folderName + QLatin1Char('.') + file.suffix();
    return file.fileName();
}

void rawInBands(int rows, const std::function<void(int first, int end)>& work)
{
    const int bands = std::min(std::clamp(QThread::idealThreadCount(), 1, 8), rows / 64);
    if (bands < 2) {
        work(0, rows);
        return;
    }
    QList<int> list(bands);
    std::iota(list.begin(), list.end(), 0);
    QtConcurrent::blockingMap(list, [&](int i) {
        work(int(int64_t(rows) * i / bands), int(int64_t(rows) * (i + 1) / bands));
    });
}

std::array<int, 2> rawPresetWhite(const CameraRaw& settings)
{
    switch (settings.whiteBalance) {
    case RawWhiteBalance::Daylight:
        return {5500, 0};
    case RawWhiteBalance::Cloudy:
        return {6500, 0};
    case RawWhiteBalance::Shade:
        return {7500, 0};
    case RawWhiteBalance::Tungsten:
        return {2850, 0};
    case RawWhiteBalance::Fluorescent:
        return {3800, 20};
    case RawWhiteBalance::Flash:
        return {5800, 0};
    case RawWhiteBalance::AsShot:
    case RawWhiteBalance::Custom:
        break;
    }
    return {settings.temperature, settings.tint};
}

std::array<float, 3> rawWhiteMultipliers(
    const std::array<double, 9>& m, double kelvin, double tint)
{
    const double t = std::clamp(kelvin, 2000.0, 25000.0);
    double x = 0.0;
    double y = 0.0;
    if (t >= 4000.0) { // CIE daylight locus
        x = t <= 7000.0
            ? -4.6070e9 / (t * t * t) + 2.9678e6 / (t * t) + 0.09911e3 / t + 0.244063
            : -2.0064e9 / (t * t * t) + 1.9018e6 / (t * t) + 0.24748e3 / t + 0.237040;
        y = -3.0 * x * x + 2.87 * x - 0.275;
    } else { // Planckian locus (Kim et al.)
        x = -0.2661239e9 / (t * t * t) - 0.2343589e6 / (t * t) + 0.8776956e3 / t + 0.179910;
        y = t <= 2222.0
            ? -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683
            : -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867;
    }
    // Tint moves across the locus, in CIE 1960 uv: a greener light is corrected towards magenta.
    const double d = -2.0 * x + 12.0 * y + 3.0;
    const double u = 4.0 * x / d;
    const double v = 6.0 * y / d + tint / 3000.0;
    const double n = 2.0 * u - 8.0 * v + 4.0;
    x = 3.0 * u / n;
    y = 2.0 * v / n;
    const std::array<double, 3> xyz {x / y, 1.0, (1.0 - x - y) / y};
    std::array<double, 3> camera {};
    for (int c = 0; c < 3; ++c)
        camera[size_t(c)] = m[size_t(c) * 3] * xyz[0] + m[size_t(c) * 3 + 1] * xyz[1]
            + m[size_t(c) * 3 + 2] * xyz[2];
    if (!(camera[0] > 0.0 && camera[1] > 0.0 && camera[2] > 0.0))
        return {1.0f, 1.0f, 1.0f};
    return {float(camera[1] / camera[0]), 1.0f, float(camera[1] / camera[2])};
}

void developRaw(std::vector<float>& rgb, int width, int height, const CameraRaw& settings,
    double baselineExposure, QImage* picture, QImage* extended)
{
    const CameraRaw r = settings.decode == RawDecode::Clip ? settings : CameraRaw {};
    const float gain = float(std::pow(2.0, r.exposure + baselineExposure));
    const float high = float(r.highlights) / 100.0f;
    const float low = float(r.shadows) / 100.0f;
    const size_t pixels = size_t(width) * size_t(height);
    // One table for 0 ... 1; values above are computed.
    static const std::vector<float> table = [] {
        std::vector<float> t(65537);
        for (size_t i = 0; i < t.size(); ++i)
            t[i] = srgbCurve(float(i) / 65536.0f);
        return t;
    }();
    rawInBands(height, [&](int firstRow, int endRow) {
        for (size_t p = size_t(firstRow) * width; p < size_t(endRow) * width; ++p) {
            float* v = rgb.data() + p * 3;
            float k = gain;
            if (high != 0.0f || low != 0.0f) {
                const float luma = (0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2]) * gain;
                const float s = std::sqrt(std::clamp(luma, 0.0f, 1.0f));
                k *= std::pow(2.0f,
                    high * smooth(0.5f, 1.0f, s) + low * (1.0f - smooth(0.2f, 0.75f, s)));
            }
            for (int c = 0; c < 3; ++c) {
                const float x = std::max(v[c] * k, 0.0f);
                v[c] = x <= 1.0f ? table[size_t(x * 65536.0f + 0.5f)]
                                 : srgbCurve(std::min(x, 1000.0f));
            }
        }
    });
    if (r.sharpness > 0 && width > 2 && height > 2) { // unsharp mask over 3x3
        const float amount = 1.5f * float(r.sharpness) / 100.0f;
        const std::vector<float> source = rgb;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                for (int c = 0; c < 3; ++c) {
                    float sum = 0.0f;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int sx = std::clamp(x + dx, 0, width - 1);
                            const int sy = std::clamp(y + dy, 0, height - 1);
                            sum += source[(size_t(sy) * width + sx) * 3 + c];
                        }
                    }
                    const size_t i = (size_t(y) * width + x) * 3 + c;
                    rgb[i] = std::max(source[i] + amount * (source[i] - sum / 9.0f), 0.0f);
                }
            }
        }
    }
    *picture = QImage(width, height, QImage::Format_ARGB32_Premultiplied);
    if (picture->isNull())
        return;
    std::atomic<bool> above {false};
    uchar* const bits = picture->bits();
    const qsizetype stride = picture->bytesPerLine();
    rawInBands(height, [&](int firstRow, int endRow) {
        float largest = 0.0f;
        for (int y = firstRow; y < endRow; ++y) {
            auto* out = reinterpret_cast<QRgb*>(bits + y * stride);
            const float* v = rgb.data() + size_t(y) * width * 3;
            for (int x = 0; x < width; ++x, v += 3) {
                largest = std::max({largest, v[0], v[1], v[2]});
                out[x] = qRgb(int(std::min(v[0], 1.0f) * 255.0f + 0.5f),
                    int(std::min(v[1], 1.0f) * 255.0f + 0.5f),
                    int(std::min(v[2], 1.0f) * 255.0f + 0.5f));
            }
        }
        if (largest > 1.001f)
            above = true;
    });
    *extended = QImage();
    if (!above)
        return;
    *extended = QImage(width, height, QImage::Format_RGBA16FPx4_Premultiplied);
    if (extended->isNull())
        return;
    uchar* const wide = extended->bits();
    const qsizetype wideStride = extended->bytesPerLine();
    rawInBands(height, [&](int firstRow, int endRow) {
        std::vector<float> row(size_t(width) * 4, 1.0f);
        for (int y = firstRow; y < endRow; ++y) {
            const float* v = rgb.data() + size_t(y) * width * 3;
            for (int x = 0; x < width; ++x, v += 3)
                std::copy(v, v + 3, row.data() + x * 4);
            qFloatToFloat16(
                reinterpret_cast<qfloat16*>(wide + y * wideStride), row.data(), row.size());
        }
    });
}

} // namespace kk::media
