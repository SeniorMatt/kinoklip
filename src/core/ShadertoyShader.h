// SPDX-License-Identifier: GPL-3.0-or-later
// ShadertoyShader — the Shadertoy effect's GLSL (spec 242, issue 46): the text a user pastes from
// shadertoy.com (a `mainImage` function) wrapped with the uniforms Shadertoy gives it, so it
// compiles unchanged. Pure text, no OpenGL.
#pragma once

#include <QString>

namespace kk::shadertoy {

/// The shader shown in a new Shadertoy effect.
[[nodiscard]] QString defaultSource();

/// @p source without the lines the host supplies (#version, #extension, uniforms declared again).
[[nodiscard]] QString sanitize(const QString& source);

/// Fragment shader (without the version line and the host's in / out declarations) for the
/// pasted @p source: Shadertoy's uniforms (iResolution, iTime, iTimeDelta, iFrame, iMouse, iDate,
/// iSampleRate, iChannel0-3, iChannelResolution, iChannelTime), texture functions with
/// Shadertoy's bottom-left origin, and a main() that calls mainImage() for every pixel.
[[nodiscard]] QString compose(const QString& source);

} // namespace kk::shadertoy
