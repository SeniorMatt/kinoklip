// SPDX-License-Identifier: GPL-3.0-or-later
// ProjectFonts — the fonts a single-file project carries (spec 360): families this computer lacks
// are added to Qt's font database when the project opens, and "Sans Serif", "Serif" and
// "Monospace" mean the same font as where the project was made.
#pragma once

#include <QJsonArray>
#include <QString>

namespace kk::render::fonts {

/// Takes over @p records (Project::fontRecords()) of the project at @p projectPath. GUI thread.
/// Returns true when text may look different now (redraw).
bool useProjectFonts(const QJsonArray& records, const QString& projectPath);

/// The family to draw @p family with: the project's own for a generic name, else unchanged.
/// Any thread.
[[nodiscard]] QString projectFamily(const QString& family);

} // namespace kk::render::fonts
