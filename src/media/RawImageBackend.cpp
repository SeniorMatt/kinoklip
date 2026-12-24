// SPDX-License-Identifier: GPL-3.0-or-later
// RawImageBackend — camera RAW stills through LibRaw: half-size (default) or full AHD decode,
// camera white balance, sRGB 8-bit output, sensor orientation applied. Stubs without
// KK_HAVE_LIBRAW.
#include "media/ImageBackends.h"

#ifdef KK_HAVE_LIBRAW

#include "media/MediaLog.h"
#include "media/MediaSource.h"
#include "media/RawDevelop.h"

#include <QFile>

#include <libraw.h>

#include <algorithm>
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

bool developRawFile(const QString& path, const RawOptions& options, LoadedImage& result)
{
    if (!options.frame && options.settings.decode == RawDecode::Metadata) {
        return loadRaw(path, !options.halfSize, result); // a photo as the camera has it
    }
    QByteArray buffer;
    const std::unique_ptr<LibRaw> raw = openRaw(path, !options.halfSize, buffer, &result.error);
    if (!raw) {
        return false;
    }
    int ret = raw->unpack();
    if (ret != LIBRAW_SUCCESS) {
        result.error = QString::fromUtf8(libraw_strerror(ret));
        return false;
    }
    const CameraRaw settings
        = options.settings.decode == RawDecode::Clip ? options.settings : CameraRaw {};
    libraw_output_params_t& params = raw->imgdata.params;
    params.user_qual = options.frame ? kFrameDemosaic : kFullSizeDemosaic;
    params.output_bps = 16;
    params.gamm[0] = params.gamm[1] = 1.0; // linear
    params.no_auto_bright = 1;
    params.adjust_maximum_thr = 0.0f; // the white level of the file, the same for every frame
    params.highlight = 1; // keep every channel: nothing is clipped by LibRaw
    params.output_color = 0; // camera colours: clipped channels are handled before the matrix
    const libraw_colordata_t& color = raw->imgdata.color;
    std::array<float, 3> mul {color.cam_mul[0], color.cam_mul[1], color.cam_mul[2]};
    if (settings.whiteBalance != RawWhiteBalance::AsShot) {
        const auto white = rawPresetWhite(settings);
        mul = rawWhiteMultipliers(cameraMatrix(color), white[0], white[1]);
        params.use_camera_wb = 0;
        params.user_mul[0] = mul[0];
        params.user_mul[1] = params.user_mul[3] = mul[1];
        params.user_mul[2] = mul[2];
    } else if (!(mul[0] > 0.0f && mul[1] > 0.0f && mul[2] > 0.0f)) {
        mul = {color.pre_mul[0], color.pre_mul[1], color.pre_mul[2]};
    }
    ret = raw->dcraw_process();
    if (ret != LIBRAW_SUCCESS) {
        result.error = QString::fromUtf8(libraw_strerror(ret));
        return false;
    }
    libraw_processed_image_t* processed = raw->dcraw_make_mem_image(&ret);
    if (!processed) {
        result.error = QString::fromUtf8(libraw_strerror(ret));
        return false;
    }
    const std::unique_ptr<libraw_processed_image_t, void (*)(libraw_processed_image_t*)> owner(
        processed, LibRaw::dcraw_clear_mem);
    if (processed->type != LIBRAW_IMAGE_BITMAP || processed->colors != 3 || processed->bits != 16) {
        result.error = QStringLiteral("Unexpected RAW output format");
        return false;
    }
    // LibRaw scales by the largest white balance multiplier so that nothing clips; bring white
    // back to 1.0. The room above it is the highlights.
    // LibRaw scales by the largest white balance multiplier so that nothing clips; bring white
    // back to 1.0 for the channel with the smallest one. The others have room above it.
    const float low = std::min({mul[0], mul[1], mul[2]});
    const std::array<float, 3> top {low > 0.0f ? mul[0] / low : 1.0f,
        low > 0.0f ? mul[1] / low : 1.0f, low > 0.0f ? mul[2] / low : 1.0f};
    const float scale = std::max({top[0], top[1], top[2]});
    const size_t pixels = size_t(processed->width) * processed->height;
    const auto* in = reinterpret_cast<const ushort*>(processed->data);
    std::vector<float> rgb(pixels * 3);
    const float unit = scale / 65535.0f;
    constexpr float kClipped = 0.995f; // of the sensor's white level
    for (size_t p = 0; p < pixels; ++p) {
        std::array<float, 3> camera {};
        for (int c = 0; c < 3; ++c)
            camera[size_t(c)] = float(in[p * 3 + size_t(c)]) * unit;
        const float largest = std::max({camera[0], camera[1], camera[2]});
        for (int c = 0; c < 3; ++c) {
            float& v = camera[size_t(c)];
            if (!settings.highlightRecovery)
                v = std::min(v, 1.0f); // white clips here, neutral
            else if (v >= kClipped * top[size_t(c)])
                v = largest; // a clipped channel is rebuilt from the brightest one
        }
        for (int i = 0; i < 3; ++i) {
            rgb[p * 3 + size_t(i)] = std::max(0.0f,
                color.rgb_cam[i][0] * camera[0] + color.rgb_cam[i][1] * camera[1]
                    + color.rgb_cam[i][2] * camera[2]);
        }
    }
    const QString file = MediaSource::resolve(path).isEmbedded() ? QString() : path;
    const double baseline = file.isEmpty() ? 0.0 : readDngTags(file).baselineExposure;
    developRaw(rgb, processed->width, processed->height, settings, baseline, &result.image,
        &result.extended);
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
