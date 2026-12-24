// SPDX-License-Identifier: GPL-3.0-or-later
// ImportTransitions — the transitions of other editors as Kinoklip's, by name or by SMPTE wipe
// pattern (spec 369). Shared by the FCPXML, OTIO and EDL importers.
#pragma once

#include "core/Timeline.h"

#include <QString>
#include <QVariantMap>

#include <optional>

namespace kk::timelinefile {

struct ImportedTransition
{
    QString type; ///< Kinoklip's transition id
    /// What the name or the pattern says about the settings ("direction", "preset", ...).
    QVariantMap settings;
};

/// The transition called @p name (English, any case; a direction may be part of it, as in
/// "Push Left"). Empty when Kinoklip has none of that name.
[[nodiscard]] std::optional<ImportedTransition> transitionByName(const QString& name);

/// The transition of SMPTE wipe pattern @p code ("W001" of an EDL is 1). Empty when Kinoklip
/// has no shape like it.
[[nodiscard]] std::optional<ImportedTransition> transitionByWipeCode(int code);

/// Sets on @p transition what it has a setting for: keys are parameter keys ("direction",
/// "border", "softness", "feather", "angle", "reverse", "preset", ...). Numbers are kept inside
/// the parameter's range; everything else the transition does not know is ignored.
void applyTransitionSettings(TransitionData& transition, const QVariantMap& settings);

} // namespace kk::timelinefile
