// SPDX-License-Identifier: GPL-3.0-or-later
// ColorGlyphs — small own vector icons of the Color page (palette bar, viewer header, top bar),
// drawn from scratch with QPainter in the same 16 px style as the inspector glyphs.
#pragma once

#include <QIcon>

namespace kk {

/// The icons of the Color page's icon buttons.
enum class ColorGlyph {
    Primaries, ///< a wheel: ring, cross hairs and centre dot
    RgbMixer, ///< three overlapping circles
    Log, ///< a logarithmic curve over an axis corner
    Hdr, ///< a sun
    Agx, ///< a tone curve in a frame
    Curves, ///< a curve with two end points
    Warper, ///< a grid with a moved pin
    Qualifier, ///< an eyedropper
    Windows, ///< a circle and a rectangle
    Tracker, ///< cross hairs
    Blur, ///< a drop
    Sizing, ///< a frame with corner brackets
    Luts, ///< a cube
    Keyframes, ///< a diamond
    Scopes, ///< a waveform in a frame
    Key, ///< a key
    Lightbox, ///< a grid of thumbnails
    Highlight, ///< a four-point sparkle
    Wipe, ///< a frame with one half filled
    Split, ///< a frame cut in four
    Bypass, ///< a power symbol
    ClipMode, ///< one frame with a play triangle
    TimelineMode, ///< stacked bars
    PlayReverse, ///< the play triangle pointing left
    MagicMask, ///< head and shoulders inside a dashed outline
    MotionEffects, ///< a square with speed lines
    ColorMatch, ///< a chart of patches
    CameraRaw ///< a camera
};

/// Icon for @p glyph, painted from the application palette at paint time (follows colour scheme
/// switches; normal state slightly dimmed, full text colour when hovered or checked).
[[nodiscard]] QIcon colorGlyph(ColorGlyph glyph);

} // namespace kk
