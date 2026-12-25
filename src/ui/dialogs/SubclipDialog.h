// SPDX-License-Identifier: GPL-3.0-or-later
// Edit Subclip: change the in and out point of a subclip, or lift its limits.
#pragma once

#include <QString>

#include <memory>

class QDialog;
class QWidget;

namespace kk {

class Project;

namespace subclip {

/// The dialog with the limits of subclip @p mediaId; null when it is not one.
[[nodiscard]] std::unique_ptr<QDialog> makeDialog(
    Project& project, const QString& mediaId, QWidget* parent);

/// Asks for the new limits of subclip @p mediaId and applies them (one undo step). Returns false
/// when cancelled, unchanged or @p mediaId is not a subclip.
bool edit(Project& project, const QString& mediaId, QWidget* parent);

} // namespace subclip
} // namespace kk
