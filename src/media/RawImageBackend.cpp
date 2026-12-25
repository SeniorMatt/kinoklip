// SPDX-License-Identifier: GPL-3.0-or-later
// RawImageBackend — camera RAW stills through LibRaw: half-size (default) or full AHD decode,
// camera white balance, sRGB 8-bit output, sensor orientation applied. Stubs without
// KK_HAVE_LIBRAW.
#include "media/ImageBackends.h"

#ifdef KK_HAVE_LIBRAW

#include "media/MediaLog.h"
#include "media/MediaSource.h"
#include "media/RawDevelop.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QMutex>

#include <libraw.h>

#include <algorithm>
#include <cmath>
#include <list>
#include <memory>
#include <vector>

namespace kk::media::detail {

namespace {

/// LibRaw `user_qual` for full-size decodes: 3 = AHD demosaicing (good quality, moderate cost).
constexpr int kFullSizeDemosaic = 3;

/// LibRaw `output_color` 1 = sRGB primaries.
constexpr int kOutputSrgb = 1;

/// The LibRaw object is large (several hundred KB of tables): heap-allocate it.
/// We link libraw_r, the thread-safe build: separate instances may run concurrently.
/// Media embedded in a single-file project are read into `buffer` (LibRaw keeps a pointer to
/// it): the caller declares it before the returned object so it outlives it.
std::unique_ptr<LibRaw> openRaw(
    const QString& path, bool fullSize, QByteArray& buffer, QString* error)
{
    auto raw = std::make_unique<LibRaw>();
    libraw_output_params_t& params = raw->imgdata.params;
    params.half_size = fullSize ? 0 : 1; // one RGB pixel per 2x2 Bayer quad: no demosaicing
    params.user_qual = kFullSizeDemosaic;
    params.use_camera_wb = 1;
    params.output_color = kOutputSrgb;
    params.output_bps = 8;
    const MediaSource source = MediaSource::resolve(path);
    int ret = LIBRAW_SUCCESS;
    if (source.isEmbedded()) {
        buffer = source.readAll(error);
        if (buffer.isNull()) {
            return {};
        }
        ret = raw->open_buffer(buffer.constData(), size_t(buffer.size()));
    } else {
        const QByteArray file = QFile::encodeName(path);
        ret = raw->open_file(file.constData());
    }
    if (ret != LIBRAW_SUCCESS) {
        *error = QString::fromUtf8(libraw_strerror(ret));
        return {};
    }
    return raw;
}

/// LibRaw `user_qual` 2 = PPG: the frames of a sequence, several times faster than AHD.
constexpr int kFrameDemosaic = 2;

/// XYZ to camera: the DNG ColorMatrix (the daylight one of two), else LibRaw's own table.
std::array<double, 9> cameraMatrix(const libraw_colordata_t& color)
{
    constexpr int kD65 = 21;
    const float(*found)[3] = nullptr;
    for (const auto& dng : color.dng_color) {
        if (dng.colormatrix[0][0] != 0.0f && (!found || dng.illuminant == kD65))
            found = dng.colormatrix;
    }
    if (!found)
        found = color.cam_xyz;
    std::array<double, 9> m {};
    for (int i = 0; i < 9; ++i)
        m[size_t(i)] = double(found[i / 3][i % 3]);
    if (m[0] == 0.0) // no matrix at all: take the camera for sRGB
        m = {3.2406, -1.5372, -0.4986, -0.9689, 1.8758, 0.0415, 0.0557, -0.2040, 1.0570};
    return m;
}

} // namespace

bool loadRaw(const QString& path, bool fullSize, LoadedImage& result);

namespace {

/// The demosaiced linear picture of one file before white balance: what a change of white
/// balance, exposure and the rest starts from without reading the file again.
struct LinearRaw
{
    int width = 0;
    int height = 0;
    std::vector<ushort> camera; ///< three per pixel, 0 = black, 65535 = the sensor's white
    std::array<float, 3> asShot {1.0f, 1.0f, 1.0f}; ///< white balance multipliers
    std::array<std::array<float, 3>, 3> toRgb {}; ///< camera to linear sRGB
    std::array<double, 9> xyzToCamera {};
    double baselineExposure = 0.0;
};

/// The pictures of the last files read, newest first.
constexpr size_t kLinearBudget = size_t(192) * 1024 * 1024;

struct LinearCache
{
    QMutex mutex;
    std::list<std::pair<QString, std::shared_ptr<const LinearRaw>>> entries;
    size_t bytes = 0;
};

LinearCache& linearCache()
{
    static LinearCache cache;
    return cache;
}

/// One RGB pixel per 2x2 Bayer block straight from the mosaic, several times faster than
/// LibRaw's processing. False when this mosaic needs LibRaw (X-Trans, turned pictures ...).
bool binMosaic(LibRaw& raw, LinearRaw& out)
{
    const libraw_image_sizes_t& sizes = raw.imgdata.sizes;
    const libraw_colordata_t& color = raw.imgdata.color;
    const ushort* mosaic = raw.imgdata.rawdata.raw_image;
    if (!mosaic || raw.imgdata.idata.filters < 1000 || raw.imgdata.idata.colors != 3
        || sizes.flip != 0 || std::abs(sizes.pixel_aspect - 1.0) > 0.001 || color.cblack[4] > 2
        || color.cblack[5] > 2) {
        return false;
    }
    out.width = sizes.width / 2;
    out.height = sizes.height / 2;
    if (out.width < 1 || out.height < 1) {
        return false;
    }
    std::array<int, 4> channel {};
    std::array<float, 4> black {};
    std::array<float, 4> unit {};
    std::array<int, 3> count {};
    for (int i = 0; i < 4; ++i) {
        const int row = i / 2;
        const int col = i % 2;
        const int c = raw.COLOR(row, col);
        channel[size_t(i)] = c == 3 ? 1 : c;
        ++count[size_t(channel[size_t(i)])];
        unsigned level = color.black + color.cblack[c];
        if (color.cblack[4] && color.cblack[5]) {
            level += color.cblack[6 + unsigned(row) % color.cblack[4] * color.cblack[5]
                + unsigned(col) % color.cblack[5]];
        }
        black[size_t(i)] = float(level);
        unit[size_t(i)]
            = color.maximum > level ? 65535.0f / float(color.maximum - level) : 0.0f;
    }
    if (!count[0] || !count[1] || !count[2]) {
        return false;
    }
    const std::array<float, 3> share {
        1.0f / float(count[0]), 1.0f / float(count[1]), 1.0f / float(count[2])};
    const size_t pitch = sizes.raw_pitch / sizeof(ushort);
    const ushort* first = mosaic + size_t(sizes.top_margin) * pitch + sizes.left_margin;
    out.camera.resize(size_t(out.width) * out.height * 3);
    rawInBands(out.height, [&](int firstRow, int endRow) {
    ushort* to = out.camera.data() + size_t(firstRow) * out.width * 3;
    for (int y = firstRow; y < endRow; ++y) {
        const ushort* top = first + size_t(2 * y) * pitch;
        const ushort* bottom = top + pitch;
        for (int x = 0; x < out.width; ++x, to += 3) {
            const std::array<ushort, 4> in {
                top[2 * x], top[2 * x + 1], bottom[2 * x], bottom[2 * x + 1]};
            std::array<float, 3> sum {};
            for (int i = 0; i < 4; ++i) {
                sum[size_t(channel[size_t(i)])]
                    += std::clamp((float(in[size_t(i)]) - black[size_t(i)]) * unit[size_t(i)], 0.0f,
                        65535.0f);
            }
            for (int c = 0; c < 3; ++c) {
                to[c] = ushort(sum[size_t(c)] * share[size_t(c)] + 0.5f);
            }
        }
    }
    });
    return true;
}

/// Reads @p path into a linear picture.
std::shared_ptr<const LinearRaw> readLinear(
    const QString& path, const RawOptions& options, QString* error)
{
    QByteArray buffer;
    const std::unique_ptr<LibRaw> raw = openRaw(path, !options.halfSize, buffer, error);
    if (!raw) {
        return {};
    }
    int ret = raw->unpack();
    if (ret != LIBRAW_SUCCESS) {
        *error = QString::fromUtf8(libraw_strerror(ret));
        return {};
    }
    const libraw_colordata_t& color = raw->imgdata.color;
    auto out = std::make_shared<LinearRaw>();
    std::array<float, 3> mul {color.cam_mul[0], color.cam_mul[1], color.cam_mul[2]};
    if (!(mul[0] > 0.0f && mul[1] > 0.0f && mul[2] > 0.0f)) {
        mul = {color.pre_mul[0], color.pre_mul[1], color.pre_mul[2]};
    }
    if (!(mul[0] > 0.0f && mul[1] > 0.0f && mul[2] > 0.0f)) {
        mul = {1.0f, 1.0f, 1.0f};
    }
    out->asShot = mul;
    out->xyzToCamera = cameraMatrix(color);
    for (int i = 0; i < 3; ++i) {
        for (int c = 0; c < 3; ++c) {
            out->toRgb[size_t(i)][size_t(c)] = color.rgb_cam[i][c];
        }
    }
    if (!MediaSource::resolve(path).isEmbedded()) {
        out->baselineExposure = readDngTags(path).baselineExposure;
    }
    if (options.halfSize && binMosaic(*raw, *out)) {
        return out;
    }
    libraw_output_params_t& params = raw->imgdata.params;
    params.user_qual = options.frame ? kFrameDemosaic : kFullSizeDemosaic;
    params.output_bps = 16;
    params.gamm[0] = params.gamm[1] = 1.0; // linear
    params.no_auto_bright = 1;
    params.adjust_maximum_thr = 0.0f; // the white level of the file, the same for every frame
    params.highlight = 1; // keep every channel: nothing is clipped by LibRaw
    params.output_color = 0; // camera colours
    // Demosaiced with the white balance of the shot; it is divided out again below.
    params.use_camera_wb = 0;
    params.user_mul[0] = mul[0];
    params.user_mul[1] = params.user_mul[3] = mul[1];
    params.user_mul[2] = mul[2];
    ret = raw->dcraw_process();
    if (ret != LIBRAW_SUCCESS) {
        *error = QString::fromUtf8(libraw_strerror(ret));
        return {};
    }
    libraw_processed_image_t* processed = raw->dcraw_make_mem_image(&ret);
    if (!processed) {
        *error = QString::fromUtf8(libraw_strerror(ret));
        return {};
    }
    const std::unique_ptr<libraw_processed_image_t, void (*)(libraw_processed_image_t*)> owner(
        processed, LibRaw::dcraw_clear_mem);
    if (processed->type != LIBRAW_IMAGE_BITMAP || processed->colors != 3 || processed->bits != 16) {
        *error = QStringLiteral("Unexpected RAW output format");
        return {};
    }
    out->width = processed->width;
    out->height = processed->height;
    const size_t values = size_t(out->width) * out->height * 3;
    const float largest = std::max({mul[0], mul[1], mul[2]});
    const std::array<float, 3> back {largest / mul[0], largest / mul[1], largest / mul[2]};
    const auto* in = reinterpret_cast<const ushort*>(processed->data);
    out->camera.resize(values);
    for (size_t i = 0; i < values; ++i) {
        out->camera[i] = ushort(std::min(float(in[i]) * back[i % 3] + 0.5f, 65535.0f));
    }
    return out;
}

/// readLinear() through the cache.
std::shared_ptr<const LinearRaw> linearPicture(
    const QString& path, const RawOptions& options, QString* error)
{
    const QString key = MediaSource::resolve(path).identity() + QLatin1Char('|')
        + QString::number(QFileInfo(path).lastModified().toMSecsSinceEpoch()) + QLatin1Char('|')
        + QString::number(QFileInfo(path).size()) + (options.halfSize ? QLatin1String("|h")
            : options.frame                                           ? QLatin1String("|s")
                                                                      : QLatin1String("|f"));
    LinearCache& cache = linearCache();
    {
        QMutexLocker lock(&cache.mutex);
        for (auto it = cache.entries.begin(); it != cache.entries.end(); ++it) {
            if (it->first == key) {
                cache.entries.splice(cache.entries.begin(), cache.entries, it);
                return it->second;
            }
        }
    }
    std::shared_ptr<const LinearRaw> read = readLinear(path, options, error);
    if (read) {
        QMutexLocker lock(&cache.mutex);
        cache.bytes += read->camera.size() * sizeof(ushort);
        cache.entries.emplace_front(key, read);
        while (cache.bytes > kLinearBudget && cache.entries.size() > 1) {
            cache.bytes -= cache.entries.back().second->camera.size() * sizeof(ushort);
            cache.entries.pop_back();
        }
    }
    return read;
}

} // namespace

bool developRawFile(const QString& path, const RawOptions& options, LoadedImage& result)
{
    if (!options.frame && options.settings.decode == RawDecode::Metadata) {
        return loadRaw(path, !options.halfSize, result); // a photo as the camera has it
    }
    const std::shared_ptr<const LinearRaw> linear = linearPicture(path, options, &result.error);
    if (!linear) {
        return false;
    }
    const CameraRaw settings
        = options.settings.decode == RawDecode::Clip ? options.settings : CameraRaw {};
    std::array<float, 3> mul = linear->asShot;
    if (settings.whiteBalance != RawWhiteBalance::AsShot) {
        const auto white = rawPresetWhite(settings);
        mul = rawWhiteMultipliers(linear->xyzToCamera, white[0], white[1]);
    }
    // White is 1.0 for the channel with the smallest multiplier; the others have room above.
    const float low = std::min({mul[0], mul[1], mul[2]});
    const std::array<float, 3> top {mul[0] / low, mul[1] / low, mul[2] / low};
    constexpr ushort kClipped = 65207; // 99.5 % of the sensor's white
    const size_t pixels = size_t(linear->width) * linear->height;
    std::vector<float> rgb(pixels * 3);
    const std::array<float, 3> gain {top[0] / 65535.0f, top[1] / 65535.0f, top[2] / 65535.0f};
    const auto& m = linear->toRgb;
    rawInBands(linear->height, [&](int firstRow, int endRow) {
    for (size_t p = size_t(firstRow) * linear->width; p < size_t(endRow) * linear->width; ++p) {
        const ushort* in = linear->camera.data() + p * 3;
        std::array<float, 3> camera {
            float(in[0]) * gain[0], float(in[1]) * gain[1], float(in[2]) * gain[2]};
        if (!settings.highlightRecovery) {
            for (float& v : camera)
                v = std::min(v, 1.0f); // white clips here, neutral
        } else if (in[0] >= kClipped || in[1] >= kClipped || in[2] >= kClipped) {
            const float largest = std::max({camera[0], camera[1], camera[2]});
            for (int c = 0; c < 3; ++c) {
                if (in[c] >= kClipped)
                    camera[size_t(c)] = largest; // rebuilt from the brightest channel
            }
        }
        for (size_t i = 0; i < 3; ++i) {
            rgb[p * 3 + i] = std::max(
                0.0f, m[i][0] * camera[0] + m[i][1] * camera[1] + m[i][2] * camera[2]);
        }
    }
    });
    developRaw(rgb, linear->width, linear->height, settings, linear->baselineExposure,
        &result.image, &result.extended);
    result.backend = ImageBackend::Raw;
    return !result.image.isNull();
}

bool readHeaderRaw(const QString& path, bool fullSize, ImageHeader& header)
{
    QString error;
    QByteArray buffer;
    const std::unique_ptr<LibRaw> raw = openRaw(path, fullSize, buffer, &error);
    if (!raw) {
        header.error = error;
        return false;
    }
    // Computes the output size without decoding: half-size and the flip (portrait shots
    // swap width and height) are taken into account, matching dcraw_make_mem_image().
    if (raw->adjust_sizes_info_only() != LIBRAW_SUCCESS) {
        header.error = QStringLiteral("Cannot determine RAW image size");
        return false;
    }
    const libraw_image_sizes_t& sizes = raw->imgdata.sizes;
    header.valid = true;
    header.size = {sizes.iwidth, sizes.iheight};
    header.format = QStringLiteral("raw");
    const libraw_iparams_t& id = raw->imgdata.idata;
    header.pixelFormat = QStringLiteral("%1 %2")
                             .arg(QString::fromUtf8(id.make), QString::fromUtf8(id.model))
                             .trimmed();
    header.backend = ImageBackend::Raw;
    return true;
}

bool loadRaw(const QString& path, bool fullSize, LoadedImage& result)
{
    QByteArray buffer;
    const std::unique_ptr<LibRaw> raw = openRaw(path, fullSize, buffer, &result.error);
    if (!raw) {
        return false;
    }
    int ret = raw->unpack();
    if (ret == LIBRAW_SUCCESS) {
        ret = raw->dcraw_process();
    }
    if (ret != LIBRAW_SUCCESS) {
        result.error = QString::fromUtf8(libraw_strerror(ret));
        return false;
    }
    // dcraw_make_mem_image() applies the orientation (flip) while copying.
    libraw_processed_image_t* processed = raw->dcraw_make_mem_image(&ret);
    if (!processed) {
        result.error = QString::fromUtf8(libraw_strerror(ret));
        return false;
    }
    const std::unique_ptr<libraw_processed_image_t, void (*)(libraw_processed_image_t*)> owner(
        processed, LibRaw::dcraw_clear_mem);
    if (processed->type != LIBRAW_IMAGE_BITMAP || processed->colors != 3 || processed->bits != 8) {
        result.error = QStringLiteral("Unexpected RAW output format");
        return false;
    }
    const QImage wrapped(processed->data, processed->width, processed->height, processed->width * 3,
        QImage::Format_RGB888);
    result.image = wrapped.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    result.backend = ImageBackend::Raw;
    return !result.image.isNull();
}

} // namespace kk::media::detail

#else // !KK_HAVE_LIBRAW

namespace kk::media::detail {

bool developRawFile(const QString&, const RawOptions&, LoadedImage& result)
{
    result.error = QStringLiteral("Built without LibRaw (camera RAW support)");
    return false;
}

bool readHeaderRaw(const QString&, bool, ImageHeader& header)
{
    header.error = QStringLiteral("Built without LibRaw");
    return false;
}

bool loadRaw(const QString&, bool, LoadedImage& result)
{
    result.error = QStringLiteral("Built without LibRaw (camera RAW support)");
    return false;
}

} // namespace kk::media::detail

#endif
