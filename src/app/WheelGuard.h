// SPDX-License-Identifier: GPL-3.0-or-later
// WheelGuard — scrolling a panel never changes a setting (spec 359).
#pragma once

class QApplication;

namespace kk::wheelguard {

/// A list, number field or slider in a scrolling panel takes the mouse wheel only while it has
/// the keyboard focus (after a click or Tab, as the Inspector's own number fields do);
/// otherwise the wheel scrolls the panel. Idempotent; called by theme::apply(). GUI thread only.
void install(QApplication& app);

} // namespace kk::wheelguard
