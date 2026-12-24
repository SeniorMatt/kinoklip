// SPDX-License-Identifier: GPL-3.0-or-later
// ShadertoyShader — the Shadertoy effect's GLSL (spec 242, issue 46): the text a user pastes from
// shadertoy.com (a `mainImage` function) wrapped with the uniforms Shadertoy gives it, so it
// compiles unchanged. Pure text, no OpenGL.
#pragma once

#include <QString>
#include <QStringList>

#include <array>
#include <cstdint>

namespace kk {
struct ParamSet;
}

namespace kk::shadertoy {

/// The mouse button goes down in the viewer at (@p x, @p y), percent of the picture, y upwards,
/// on frame @p frame of the clip or composition.
void pointerDown(ParamSet& params, int64_t frame, double x, double y);
/// The pointer moves with the button down.
void pointerMove(ParamSet& params, int64_t frame, double x, double y);
/// The button is let go.
void pointerUp(ParamSet& params);

/// iMouse for a picture of @p width x @p height, as on shadertoy.com: xy = where the pointer was
/// last with the button down, zw = where it went down; z is positive while it is down, w only on
/// the frame it went down. All zero until the pointer is used.
[[nodiscard]] std::array<float, 4> mouseUniform(
    const ParamSet& params, int64_t frame, double width, double height);

/// The shader shown in a new Shadertoy effect.
[[nodiscard]] QString defaultSource();

/// @p source without the lines the host supplies (#version, #extension, uniforms declared again).
[[nodiscard]] QString sanitize(const QString& source);

/// @p source with a zero value given to every variable declared without one, as a browser does.
/// @p macros is the text whose "#define" type names count as types.
[[nodiscard]] QString zeroInitialise(const QString& source, const QString& macros);

/// What one iChannel of one pass reads.
enum class Source { Default, None, Clip, Picture1, Picture2, Picture3, BufferA, BufferB, BufferC, BufferD };

/// Stored choice values of Source, in order (the Inspector's combo box).
[[nodiscard]] QStringList sourceIds();
[[nodiscard]] Source sourceFromId(const QString& id);

/// The tabs of a Shadertoy as the Inspector shows them: Common, Buffer A to D and Image, and the
/// binding ids of the 20 channels (pass-major, "default" where the export names no buffer).
struct Tabs
{
    QString common;
    QString buffers[4];
    QString image;
    QString binding[5][4];
};

/// Reads a Shadertoy JSON export (the text that starts with `{`: a "Shader" object or its
/// "renderpass" list) into its tabs. False, with @p error set when given, if @p text is not an
/// export. Inputs of type buffer become buffer bindings; textures, videos and the like stay
/// "default" (the picture channels of the effect).
[[nodiscard]] bool importExport(const QString& text, Tabs* tabs, QString* error = nullptr);

/// The passes of a Shadertoy: Buffer A to D (index 0 to 3) and the Image (index 4).
struct Plan
{
    QString common;
    QString code[5];
    bool used[5] = {false, false, false, false, true}; ///< a buffer is run when it has code
    Source source[5][4] = {}; ///< resolved: never Default
    bool fromExport = false; ///< the Image text was a Shadertoy export
    QString error; ///< a Shadertoy export that could not be read
};

/// The plan of the Image text @p image (a pasted export or a plain Image shader), the Common text,
/// the four Buffer texts and the 20 binding ids (pass-major, as shadertoyBinding()). A text that
/// starts with `{` is a Shadertoy JSON export (the "renderpass" list of its "Shader" object): its
/// Common, Buffer and Image code and its buffer inputs replace the other texts. Default sources
/// become the clip and the pictures for the Image pass, nothing for a buffer.
[[nodiscard]] Plan makePlan(const QString& image, const QString& common,
    const QStringList& buffers, const QStringList& bindings);

/// Fragment shader of one pass: @p common and @p code with the prelude. A buffer pass writes
/// mainImage's colour as it is; the Image pass writes it as the layer (alpha from the shader).
/// With @p zeroed the variables declared without a value start at zero (zeroInitialise()).
[[nodiscard]] QString composePass(const QString& common, const QString& code, bool image, bool zeroed = true);

/// Fragment shader (without the version line and the host's in / out declarations) for the
/// pasted @p source: Shadertoy's uniforms (iResolution, iTime, iTimeDelta, iFrame, iMouse, iDate,
/// iSampleRate, iChannel0-3, iChannelResolution, iChannelTime), texture functions with
/// Shadertoy's bottom-left origin, and a main() that calls mainImage() for every pixel.
[[nodiscard]] QString compose(const QString& source);

} // namespace kk::shadertoy
