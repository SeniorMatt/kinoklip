// SPDX-License-Identifier: GPL-3.0-or-later
// Puppet — the maths of the Puppet node (spec 347): a triangle mesh laid over a picture (over its
// alpha outline or the whole frame) and bent by pins, as rigid as possible.
//
// The method is the published one: a first linear solve that lets every triangle turn and scale
// freely (Igarashi, Moscovich, Hughes, "As-rigid-as-possible shape manipulation", 2005), then
// local / global iterations (Sorkine, Alexa, "As-rigid-as-possible surface modeling", 2007).
// Both systems depend only on the mesh and on which pins exist, so they are factored once and a
// drag only substitutes. The result depends on the pins alone, never on the drag's history, so
// the viewer and the export agree. Written for Kinoklip; pure maths, no project types, reentrant.
#pragma once

#include <QImage>
#include <QPointF>
#include <QString>

#include <memory>
#include <vector>

namespace kk::puppet {

/// Which parts of the picture are opaque, on a coarse grid (the outline the mesh follows). It is
/// stored with the node, so the mesh is the same in every frame, in the viewer and in the export.
struct Outline
{
    int cols = 0;
    int rows = 0;
    std::vector<bool> filled; ///< cols x rows, row by row from the top

    [[nodiscard]] bool isEmpty() const { return cols <= 0 || rows <= 0; }
};

/// The outline of @p picture's alpha (empty for a picture without any transparency).
[[nodiscard]] Outline outlineFromAlpha(const QImage& picture);
/// Text form for the node ("cols rows base64"); empty for an empty outline.
[[nodiscard]] QString encodeOutline(const Outline& outline);
/// The reverse; an empty outline for text that is not one.
[[nodiscard]] Outline decodeOutline(const QString& text);

struct Mesh
{
    std::vector<QPointF> vertices; ///< rest positions, frame pixels, y down
    std::vector<int> triangles; ///< three vertex indices each
    double cell = 1; ///< side of a mesh cell, pixels

    [[nodiscard]] int triangleCount() const { return int(triangles.size() / 3); }
};

/// A grid of triangles over a frame of @p width x @p height pixels with @p density cells along
/// the longer side. With a non-empty @p outline only the cells within @p expand pixels of an
/// opaque part are kept.
[[nodiscard]] Mesh buildMesh(
    double width, double height, int density, const Outline& outline, double expand);

/// A pin where it was put (rest) and what it does to the mesh.
struct PinRest
{
    QPointF position; ///< frame pixels
    double stiffness = 0; ///< 0..1: how rigid the mesh around the pin stays
    bool turns = false; ///< the pin also holds the angle of the mesh around it
};

/// Where a pin is now.
struct PinNow
{
    QPointF position; ///< frame pixels
    double angle = 0; ///< radians, clockwise on screen (y down); used by pins that `turns`
};

/// A mesh with its pins, ready to be solved (the factored systems).
class Deformer
{
public:
    Deformer(Mesh mesh, std::vector<PinRest> pins);
    ~Deformer();
    Deformer(const Deformer&) = delete;
    Deformer& operator=(const Deformer&) = delete;

    [[nodiscard]] const Mesh& mesh() const;
    /// The deformed vertices for the pins at @p now (one per pin, same order). Parts of the mesh
    /// that carry no pin stay where they were.
    [[nodiscard]] std::vector<QPointF> solve(const std::vector<PinNow>& now) const;

private:
    struct Data;
    std::unique_ptr<Data> d;
};

/// Draws the triangles of @p mesh moved to @p deformed: the picture @p source stretched with
/// them (bilinear). @p scale maps mesh pixels to picture pixels. The result has the size of
/// @p source and is transparent outside the mesh.
[[nodiscard]] QImage drawDeformed(const QImage& source, const Mesh& mesh,
    const std::vector<QPointF>& deformed, double scaleX, double scaleY);

} // namespace kk::puppet
