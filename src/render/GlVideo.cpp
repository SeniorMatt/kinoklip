// SPDX-License-Identifier: GPL-3.0-or-later
// GlVideo — plane texture management and the YUV → RGB conversion shader.
#include "render/GlVideo.h"

#include "media/ColorApply.h"
#include "media/HdrToSdr.h"
#include "media/HwAccel.h"
#include "render/GlApi.h"
#include "render/GlDmaBuf.h"
#include "render/YuvMath.h"

#include <QImage>
#include <QOpenGLContext>

#include <algorithm>
#include <cstring>
#include <string>

namespace kk::render {

namespace {

// uLayout: 0 = one RGBA plane (BGRA frames, already premultiplied), 1 = semi-planar
// (Y + interleaved UV: NV12/P010), 2 = planar (Y, U, V). A uniform branch is coherent for the
// whole draw, so one program serves every format.
const char* const kYuvFragment = R"(
uniform sampler2D uPlane0;
uniform sampler2D uPlane1;
uniform sampler2D uPlane2;
uniform int uLayout;
uniform mat3 uYuvMatrix;
uniform vec3 uYuvOffset;
uniform float uSampleScale;
uniform vec4 uCrop;      // visible rect in quad coordinates: x0, y0, x1, y1
uniform float uOpacity;
uniform int uKeepField;  // deinterlace: -1 off, 0 keep the top field (even rows), 1 the bottom
uniform int uAlphaMode;  // Clip Attributes alpha mode: 0 auto, 1 premultiplied, 2 straight, 3 none
uniform int uHdr;        // media::HdrMapping: 0 SDR, 1 HLG, 2 PQ, 3 BT.2020 SDR (hdrToSdr())
uniform int uExtended;   // the plane is half float with highlights above 1.0: do not clamp them
// Deinterlacing by field interpolation (Clip Attributes): only the rows of the kept field are
// sampled, vertically interpolated between two rows of that field (2 rows apart), so the
// other field's motion (combing) never shows. Rows are texel centres: row r at (r + 0.5) / h.
vec4 fieldSample(sampler2D tex, vec2 uv)
{
    if (uKeepField < 0)
        return texture(tex, uv);
    float h = float(textureSize(tex, 0).y);
    float f = (uv.y * h - 0.5 - float(uKeepField)) * 0.5; // position in field rows
    float r0 = floor(f);
    float y0 = (r0 * 2.0 + float(uKeepField) + 0.5) / h;
    return mix(texture(tex, vec2(uv.x, y0)), texture(tex, vec2(uv.x, y0 + 2.0 / h)), f - r0);
}
void main()
{
    vec4 c;
    if (uLayout == 0) {
        c = fieldSample(uPlane0, vUv);
        // The frame is premultiplied by the decoder (the file taken as straight alpha). A file
        // that already carried premultiplied colour, or one whose alpha is ignored, has the
        // alpha divided out again.
        if ((uAlphaMode == 1 || uAlphaMode == 3) && c.a > 0.0)
            c.rgb = uExtended != 0 ? c.rgb / c.a : min(c.rgb / c.a, vec3(1.0));
        if (uAlphaMode == 3)
            c.a = 1.0;
    } else {
        vec3 yuv;
        yuv.x = fieldSample(uPlane0, vUv).r;
        if (uLayout == 1)
            yuv.yz = fieldSample(uPlane1, vUv).rg;
        else
            yuv.yz = vec2(fieldSample(uPlane1, vUv).r, fieldSample(uPlane2, vUv).r);
        c = vec4(hdrToSdr(clamp(uYuvMatrix * (yuv * uSampleScale - uYuvOffset), 0.0, 1.0), uHdr),
            1.0);
    }
#ifdef KK_MANAGED
    // Colour management: the file's values into the timeline color space (premultiplied in,
    // premultiplied out).
    if (c.a > 0.0)
        c.rgb = clamp(apply(c.rgb / c.a), vec3(0.0), vec3(60000.0)) * c.a;
#endif
    vec2 inside = step(uCrop.xy, vQuad) * step(vQuad, uCrop.zw);
    fragColor = c * (uOpacity * inside.x * inside.y * edgeCoverage());
}
)";

/// Texture format of plane @p plane of @p format: internal format, pixel format, type.
struct PlaneFormat
{
    GLenum internal;
    GLenum format;
    GLenum type;
};

PlaneFormat planeFormat(media::PixelFormat format, int plane)
{
    using PF = media::PixelFormat;
    switch (format) {
    case PF::Nv12:
        return plane == 0 ? PlaneFormat {GL_R8, GL_RED, GL_UNSIGNED_BYTE}
                          : PlaneFormat {GL_RG8, GL_RG, GL_UNSIGNED_BYTE};
    case PF::P010:
        return plane == 0 ? PlaneFormat {GL_R16, GL_RED, GL_UNSIGNED_SHORT}
                          : PlaneFormat {GL_RG16, GL_RG, GL_UNSIGNED_SHORT};
    case PF::Yuv420p10:
    case PF::Yuv422p10:
    case PF::Yuv444p10:
        return {GL_R16, GL_RED, GL_UNSIGNED_SHORT};
    case PF::Bgra:
        return {GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE};
    default: // 8-bit planar
        return {GL_R8, GL_RED, GL_UNSIGNED_BYTE};
    }
}

int layoutOf(media::PixelFormat format)
{
    if (format == media::PixelFormat::Bgra)
        return 0;
    if (format == media::PixelFormat::Nv12 || format == media::PixelFormat::P010)
        return 1;
    return 2;
}

} // namespace

bool GlVideo::buildProgram(
    GlKit& kit, GlProgram& program, Locations& out, bool managed, QString* why)
{
    GlFunctions* gl = kit.gl();
    // HDR / BT.2020 frames are mapped to SDR BT.709 in the same pass (media/HdrToSdr.h).
    std::string source = media::hdrToSdrGlsl();
    if (managed)
        source += std::string("#define KK_MANAGED\n") + colorPipelineGlsl();
    source += kYuvFragment;
    if (!program.build(gl, managed ? "yuv_managed" : "yuv", source.c_str(), why))
        return false;
    out.layout = program.uniform(gl, "uLayout");
    out.yuvMatrix = program.uniform(gl, "uYuvMatrix");
    out.yuvOffset = program.uniform(gl, "uYuvOffset");
    out.sampleScale = program.uniform(gl, "uSampleScale");
    out.crop = program.uniform(gl, "uCrop");
    out.opacity = program.uniform(gl, "uOpacity");
    out.keepField = program.uniform(gl, "uKeepField");
    out.alphaMode = program.uniform(gl, "uAlphaMode");
    out.hdr = program.uniform(gl, "uHdr");
    out.extended = program.uniform(gl, "uExtended");
    gl->glUseProgram(program.id);
    gl->glUniform1i(program.uniform(gl, "uPlane0"), 0);
    gl->glUniform1i(program.uniform(gl, "uPlane1"), 1);
    gl->glUniform1i(program.uniform(gl, "uPlane2"), 2);
    gl->glUseProgram(0);
    return true;
}

bool GlVideo::initialize(GlKit& kit, QString* why)
{
    return buildProgram(kit, m_program, m_locations, false, why);
}

void GlVideo::destroy(GlKit& kit)
{
    for (GLuint& buffer : m_staging) {
        if (buffer)
            kit.gl()->glDeleteBuffers(1, &buffer);
        buffer = 0;
    }
    std::fill(std::begin(m_stagingSize), std::end(m_stagingSize), size_t(0));
    m_program.destroy(kit.gl());
    m_managedProgram.destroy(kit.gl());
    m_managedFailed = false;
}

void GlVideo::upload(
    GlKit& kit, PlaneTextures& t, const std::shared_ptr<const media::VideoFrame>& frame)
{
    if (t.uploaded == frame)
        return; // same decoded frame as last time: textures are current
    if (frame->dmabuf) {
        // Zero copy: the planes stay in GPU memory. If the GPU cannot import them, the same
        // picture is downloaded (slow, but never a black frame) and the importer is switched
        // off by the caller (see GlRenderer).
        if (m_dmabuf && m_dmabuf->usable() && m_dmabuf->import(kit, t, *frame, &m_importError)) {
            ++m_imported;
        } else {
            ++m_fallbacks;
            if (const auto cpu = frame->dmabuf->download()) {
                uploadPlanes(kit, t, *cpu);
            }
        }
        t.uploaded = frame;
        return;
    }
    uploadPlanes(kit, t, *frame);
    t.uploaded = frame;
}

void GlVideo::uploadPlanes(GlKit& kit, PlaneTextures& t, const media::VideoFrame& frameRef)
{
    const media::VideoFrame* frame = &frameRef;
    GlFunctions* gl = kit.gl();
    gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int p = 0; p < frame->planeCount && p < 3; ++p) {
        const QSize size(frame->planeWidth(p), frame->planeHeight(p));
        if (!t.texture[p]) {
            gl->glGenTextures(1, &t.texture[p]);
            gl->glBindTexture(GL_TEXTURE_2D, t.texture[p]);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        } else {
            gl->glBindTexture(GL_TEXTURE_2D, t.texture[p]);
        }
        // Rows are padded (64-byte aligned linesize): GL_UNPACK_ROW_LENGTH skips the padding,
        // so the decoder's memory is uploaded as-is without repacking.
        gl->glPixelStorei(
            GL_UNPACK_ROW_LENGTH, frame->linesize[size_t(p)] / frame->bytesPerPixel(p));
        PlaneFormat pf = planeFormat(frame->format, p);
        const void* data = frame->data[size_t(p)];
        if (pf.format == GL_BGRA)
            pf.format = bgraUploadFormat(gl);
        if (pf.type == GL_UNSIGNED_SHORT && !hasNorm16(QOpenGLContext::currentContext())) {
            // OpenGL ES without EXT_texture_norm16: keep the 8 most significant bits of the
            // 10-bit code (draw() then reads the plane without the 16-bit scale).
            const int channels = pf.format == GL_RG ? 2 : 1;
            const int rowSamples = frame->linesize[size_t(p)] / 2;
            const int shift = frame->format == media::PixelFormat::P010 ? 8 : 2;
            t.narrow.resize(size_t(size.width()) * size_t(size.height()) * size_t(channels));
            const auto* src = static_cast<const uint16_t*>(data);
            uint8_t* dst = t.narrow.data();
            const int rowLength = size.width() * channels;
            for (int y = 0; y < size.height(); ++y) {
                const uint16_t* row = src + size_t(y) * size_t(rowSamples);
                for (int x = 0; x < rowLength; ++x)
                    *dst++ = uint8_t(std::min(int(row[x]) >> shift, 255));
            }
            data = t.narrow.data();
            pf = {GLenum(channels == 2 ? GL_RG8 : GL_R8), pf.format, GL_UNSIGNED_BYTE};
            gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, size.width());
        }
        // The copy goes through a pixel unpack buffer: the driver then moves the bytes to the GPU by
        // DMA while the render thread goes on, instead of copying the whole plane itself to a
        // staging area inside glTexSubImage2D (4K 10-bit: 25 MB per frame).
        bool staged = false;
        if (data == frame->data[size_t(p)] && pboUpload()) {
            const size_t bytes = size_t(frame->linesize[size_t(p)]) * size_t(size.height());
            // One buffer per plane, orphaned on every map (the driver hands out fresh storage
            // while the GPU still reads the old one).
            GLuint& buffer = m_staging[p];
            size_t& capacity = m_stagingSize[p];
            if (!buffer)
                gl->glGenBuffers(1, &buffer);
            gl->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
            if (capacity < bytes) {
                gl->glBufferData(GL_PIXEL_UNPACK_BUFFER, GLsizeiptr(bytes), nullptr, GL_STREAM_DRAW);
                capacity = bytes;
            }
            void* mapped = gl->glMapBufferRange(GL_PIXEL_UNPACK_BUFFER, 0, GLsizeiptr(bytes),
                GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
            if (mapped) {
                std::memcpy(mapped, data, bytes);
                gl->glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
                data = nullptr; // offset 0 of the bound buffer
                staged = true;
            } else {
                gl->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            }
        }
        if (t.size[p] != size || t.internalFormat[p] != pf.internal) {
            gl->glTexImage2D(GL_TEXTURE_2D, 0, GLint(pf.internal), size.width(), size.height(), 0,
                pf.format, pf.type, data);
            t.size[p] = size;
            t.internalFormat[p] = pf.internal;
        } else {
            gl->glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size.width(), size.height(), pf.format,
                pf.type, data);
        }
        if (staged)
            gl->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }
    gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

void GlVideo::uploadExtended(GlKit& kit, PlaneTextures& t, const media::VideoFrame& frame)
{
    if (!frame.extended || t.extendedPicture == frame.extended)
        return;
    GlFunctions* gl = kit.gl();
    if (!t.extended) {
        gl->glGenTextures(1, &t.extended);
        gl->glBindTexture(GL_TEXTURE_2D, t.extended);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
        gl->glBindTexture(GL_TEXTURE_2D, t.extended);
    }
    const QImage& picture = *frame.extended;
    gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, GLint(picture.bytesPerLine() / 8));
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, picture.width(), picture.height(), 0, GL_RGBA,
        GL_HALF_FLOAT, picture.constBits());
    gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    t.extendedPicture = frame.extended;
}

bool GlVideo::pboUpload()
{
    if (m_pboMode < 0) {
        const QByteArray env = qgetenv("KINOKLIP_UPLOAD_PBO");
        // Measured with NVIDIA's driver (1080p 4:4:4 12-bit ProRes: 7 - 10 ms -> 1.4 ms per
        // frame, 4K 10-bit: no change); on shared-memory GPUs the extra copy would only cost.
        m_pboMode = env == "0" ? 0 : env == "1" ? 1 : (media::rendererIsNvidia() ? 1 : 0);
    }
    return m_pboMode == 1;
}

void GlVideo::release(GlKit& kit, PlaneTextures& t)
{
    for (GLuint& texture : t.texture) {
        if (texture)
            kit.gl()->glDeleteTextures(1, &texture);
        texture = 0;
    }
    if (t.extended)
        kit.gl()->glDeleteTextures(1, &t.extended);
    t.extended = 0;
    t.extendedPicture.reset();
    t.uploaded.reset();
}

QTransform GlVideo::rotationUv(int rotation)
{
    // Display quad (u, v) → coded texture coordinates. A picture rotated 90° clockwise shows
    // the coded top-left corner at the display top-right: display (u, v) = coded (v, 1 − u).
    switch (rotation) {
    case 90:
        return QTransform(0, -1, 1, 0, 0, 1); // (u, v) → (v, 1 − u)
    case 180:
        return QTransform(-1, 0, 0, -1, 1, 1); // (u, v) → (1 − u, 1 − v)
    case 270:
        return QTransform(0, 1, -1, 0, 1, 0); // (u, v) → (1 − v, u)
    default:
        return QTransform();
    }
}

VideoLook GlVideo::lookFor(const media::VideoFrame& frame, const ClipAttributes& a,
    const cm::ColorManagement& management)
{
    VideoLook look;
    look.rotation = normalizedRotation(frame.rotation + a.rotation);
    look.range = a.levels == DataLevels::Video ? media::ColorRange::Limited
        : a.levels == DataLevels::Full         ? media::ColorRange::Full
                                               : frame.range;
    if (a.deinterlace && a.fieldOrder != FieldOrder::Progressive)
        look.keepField = a.fieldOrder == FieldOrder::LowerFirst ? 1 : 0;
    look.alphaMode = int(a.alphaMode);
    look.managed = management.managed;
    if (management.managed)
        look.input = cm::inputTransform(
            management, a.inputColorSpace, media::sourceTag(media::hdrMappingOf(frame)));
    return look;
}

void GlVideo::draw(GlKit& kit, const PlaneTextures& t, const media::VideoFrame& frame,
    const QTransform& quadToNdc, const QRectF& crop, float opacity, const VideoLook& look)
{
    GlFunctions* gl = kit.gl();
    bool convert = look.input.has_value() && !m_managedFailed;
    if (convert && !m_managedProgram.id) {
        QString why;
        if (buildProgram(kit, m_managedProgram, m_managedLocations, true, &why)) {
            m_pipeline.locate(gl, m_managedProgram);
        } else {
            qWarning("colour management shader failed: %s", qPrintable(why));
            m_managedFailed = true;
            convert = false;
        }
    }
    const GlProgram& program = convert ? m_managedProgram : m_program;
    const Locations& at = convert ? m_managedLocations : m_locations;
    gl->glUseProgram(program.id);
    if (convert)
        m_pipeline.set(gl, *look.input);
    kit.setMatrix(program.posMatrix, quadToNdc);
    kit.setMatrix(program.uvMatrix, rotationUv(look.rotation));
    gl->glUniform1i(at.keepField, look.keepField);
    gl->glUniform1i(at.alphaMode, look.alphaMode);
    const int layout = layoutOf(frame.format);
    gl->glUniform1i(at.layout, layout);
    if (layout != 0) {
        const YuvCoefficients c = yuvCoefficients(frame.matrix, look.range, frame.format);
        gl->glUniformMatrix3fv(at.yuvMatrix, 1, GL_FALSE, c.matrix.data());
        gl->glUniform3fv(at.yuvOffset, 1, c.offset.data());
        const bool narrowed = (frame.format == media::PixelFormat::P010
                                  || frame.format == media::PixelFormat::Yuv420p10
                                  || frame.format == media::PixelFormat::Yuv422p10
                                  || frame.format == media::PixelFormat::Yuv444p10)
            && !hasNorm16(QOpenGLContext::currentContext());
        gl->glUniform1f(at.sampleScale, narrowed ? 1.0f : c.sampleScale);
        gl->glUniform1i(at.hdr, look.managed ? 0 : int(media::hdrMappingOf(frame)));
    }
    gl->glUniform4f(
        at.crop, float(crop.left()), float(crop.top()), float(crop.right()), float(crop.bottom()));
    gl->glUniform1f(at.opacity, opacity);
    const bool extended = look.extended && frame.extended && t.extendedPicture == frame.extended;
    gl->glUniform1i(at.extended, extended ? 1 : 0);
    for (int p = 0; p < 3; ++p)
        kit.bindTexture(p, t.texture[p] ? t.texture[p] : kit.transparentTexture());
    if (extended)
        kit.bindTexture(0, t.extended);
    kit.drawQuad();
}

} // namespace kk::render
