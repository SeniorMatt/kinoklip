// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/inspector/AiFrameStatus.h"

#include "aiframes/FrameModels.h"
#include "aiframes/FrameService.h"
#include "ui/dialogs/AiModelDialog.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace kk {

AiFrameStatus::AiFrameStatus(aiframes::FrameModel model, QWidget* parent)
    : QWidget(parent)
    , m_model(model)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    m_label = new QLabel;
    m_label->setObjectName(QStringLiteral("AiFrameStatusText"));
    m_label->setWordWrap(true);
    layout->addWidget(m_label);
    auto* buttons = new QHBoxLayout;
    m_download = new QPushButton(tr("Download Model..."));
    m_download->setObjectName(QStringLiteral("AiFrameDownload"));
    m_download->setToolTip(tr("Download the AI model. It is only downloaded when you ask."));
    m_cancel = new QPushButton(tr("Cancel"));
    m_cancel->setObjectName(QStringLiteral("AiFrameCancel"));
    m_cancel->setToolTip(tr("Stop making the AI pictures of the viewer. An export still waits "
                            "for its own."));
    buttons->addWidget(m_download);
    buttons->addWidget(m_cancel);
    buttons->addStretch(1);
    layout->addLayout(buttons);
    connect(m_download, &QPushButton::clicked, this, [this] {
        ModelDownloadDialog::run(window(), aiframes::frameModel(m_model));
        aiframes::FrameService::instance().unload();
        refresh();
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        aiframes::FrameService::instance().cancel();
        refresh();
    });
    auto* timer = new QTimer(this);
    timer->setInterval(500);
    connect(timer, &QTimer::timeout, this, [this] {
        if (isVisible())
            refresh();
    });
    timer->start();
    refresh();
}

void AiFrameStatus::refresh()
{
    const auto& service = aiframes::FrameService::instance();
    const bool warp = m_model == aiframes::FrameModel::SpeedWarp;
    const bool available = service.available(m_model);
    const auto progress = service.progress();
    QString text;
    if (!available) {
        text = service.reason(m_model) + QLatin1Char(' ')
            + (warp ? tr("Optical Flow is used until then.")
                    : tr("The clip is scaled the usual way until then."));
    } else if (progress.waiting > 0) {
        text = tr("Making AI pictures: %n waiting.", nullptr, progress.waiting);
        if (progress.total > 1)
            text += QLatin1Char(' ')
                + tr("Part %1 of %2.").arg(progress.done + 1).arg(progress.total);
    } else {
        text = tr("AI tool: made in the background, far slower than real time, and shown once "
                  "ready. Exports wait for it. To prepare a whole clip, turn on Playback > "
                  "Render Cache.");
        const QString error = service.reason(m_model);
        if (!error.isEmpty())
            text = error;
    }
    if (m_label->text() != text)
        m_label->setText(text);
    m_download->setVisible(!available);
    m_download->setEnabled(matting::runtimeCompiledIn());
    m_cancel->setVisible(available && progress.waiting > 0);
}

} // namespace kk
