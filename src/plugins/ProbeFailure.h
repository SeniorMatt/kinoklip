// SPDX-License-Identifier: GPL-3.0-or-later
// ProbeFailure — which probe failures say something about the plugin and which about the run.
#pragma once

#include <QString>

namespace kk::plugins {

/// The out-of-process probes (OpenFX, LV2 / CLAP) answer a failed bundle with a reason. These
/// reasons are about the program, not about the plugin: the probe program was not found or could
/// not be started (a launcher that gave the wrong place, an older glibc, a full disk). They never
/// belong on the persistent bad-plugin list: a bundle must be tried again at the next start,
/// otherwise one bad run (issue #36, 1.16.0 / 1.16.1) hides every plugin for good, also after the
/// program is fixed.
[[nodiscard]] inline bool isTransientProbeFailure(const QString& reason)
{
    return reason.startsWith(QLatin1String("the probe program "))
        || reason.startsWith(QLatin1String("cannot make a temporary file"));
}

} // namespace kk::plugins
