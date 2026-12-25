// SPDX-License-Identifier: GPL-3.0-or-later
// Tempo, bar and level of the metronome (playback/Metronome.h).
#pragma once

#include <memory>

class QDialog;
class QWidget;

namespace kk::metronome {

/// The settings dialog; changes apply while they are made.
[[nodiscard]] std::unique_ptr<QDialog> makeDialog(QWidget* parent);

/// Shows it and stores the settings.
void editSettings(QWidget* parent);

} // namespace kk::metronome
