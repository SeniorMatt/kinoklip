// SPDX-License-Identifier: GPL-3.0-or-later
// GradeVersions — local grade versions of a clip (Resolve's Color page: right-click a thumbnail >
// Local Version). A clip can keep several grades and switch between them; the one in use is
// ClipData::grade, so the renderer and every grade tool see no difference.
#pragma once

#include "core/TimelineData.h"

namespace kk::gradeversions {

/// The names of the versions of @p clip ("Version 1" for a clip that never had another).
[[nodiscard]] QStringList names(const ClipData& clip);
/// Index of the version in use (0 for a clip with the one implicit version).
[[nodiscard]] int current(const ClipData& clip);

/// Adds a version, named "Version N", and makes it the one in use: a copy of the grade in use
/// (@p copyCurrent) or an empty one (Resolve's "Create Null Version"). Returns its index.
int add(ClipData& clip, bool copyCurrent);
/// Makes version @p index the one in use. False for an unknown index (or the one in use).
bool select(ClipData& clip, int index);
/// Renames version @p index. False for an empty name, one a version has already, or an unknown index.
bool rename(ClipData& clip, int index, const QString& name);
/// Deletes version @p index; the clip keeps at least one. Deleting the one in use switches to the
/// version before it (or the first). False for an unknown index or the last version.
bool remove(ClipData& clip, int index);

} // namespace kk::gradeversions
