// SPDX-License-Identifier: GPL-3.0-or-later
// Downloads a stock result into the media pool, and "Copy Credits" (spec 295).
#pragma once

#include "online/OnlineMedia.h"

#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

class QWidget;

namespace kk {

struct AppContext;
class Project;

namespace online {

/// Where downloads of @p project go: the folder of Preferences, else "Online Media" next to
/// the project file, else in the app's data folder (never saved). A single-file project copies
/// the file in, so it is downloaded to the temporary folder.
[[nodiscard]] QString downloadFolder(const AppContext& ctx);

/// Downloads @p result (progress dialog with Cancel; Retry continues a partial file) and
/// imports it with its author and licence. @p done gets the media pool id; it is not called
/// on failure, on Cancel or when another project was opened meanwhile.
void importResult(AppContext& ctx, const Result& result, QWidget* parent,
    std::function<void(const QStringList& ids)> done = {},
    const std::optional<QString>& binId = std::nullopt);

/// The credits of everything from online used in the current timeline, nested ones included.
[[nodiscard]] QVector<OnlineCredit> creditsOfTimeline(const Project& project);
/// Puts creditsText() on the clipboard and shows it with any licence warnings.
void copyCredits(AppContext& ctx, QWidget* parent);

} // namespace online
} // namespace kk
