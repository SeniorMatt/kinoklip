// SPDX-License-Identifier: GPL-3.0-or-later
// CameraExport — the Camera Tracker's Export button: an animated Camera3D, a Point Cloud 3D, a
// Merge3D and a Renderer3D merged over the footage. Exporting again updates the same nodes.
#pragma once

#include "compositing/tracking/camera/CameraData.h"
#include "core/Composition.h"

#include <QSize>

namespace kk::camtrack {

/// The nodes of an export.
struct ExportedNodes
{
    quint64 camera = 0, cloud = 0, merge3d = 0, renderer = 0, merge = 0;
};

/// Comp frames minus data frames of tracker node @p tracker (keys move when a clip is trimmed or
/// split, and the anchor with them).
[[nodiscard]] int64_t dataOffset(const CompNode& tracker);
/// Stores @p data in the node and, when @p anchor, pins data frame 0 to comp frame 0.
void storeData(CompNode& tracker, const CameraData& data, bool anchor);
[[nodiscard]] std::optional<CameraData> nodeData(const CompNode& tracker);

/// Takes the tracks @p ids (and their points) out of the node; one step for the caller's undo.
bool deleteTracks(Composition& comp, quint64 tracker, const QSet<int>& ids);

/// False without a solve.
bool exportCamera(Composition& comp, quint64 tracker, ExportedNodes* made = nullptr);

} // namespace kk::camtrack
