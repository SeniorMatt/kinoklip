// SPDX-License-Identifier: GPL-3.0-or-later
// AiFrameStatus — the note under a setting that uses a frame model (spec 383): that it is an AI
// tool, the download (with the usual consent dialog), and the progress of the pictures being made
// with a Cancel button.
#pragma once

#include "aiframes/FrameBackend.h"

#include <QWidget>

class QLabel;
class QPushButton;

namespace kk {

class AiFrameStatus final : public QWidget
{
    Q_OBJECT
public:
    explicit AiFrameStatus(aiframes::FrameModel model, QWidget* parent = nullptr);
    /// Reads the model's state and the progress again.
    void refresh();

private:
    aiframes::FrameModel m_model;
    QLabel* m_label = nullptr;
    QPushButton* m_download = nullptr;
    QPushButton* m_cancel = nullptr;
};

} // namespace kk
