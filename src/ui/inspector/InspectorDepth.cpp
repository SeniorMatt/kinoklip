// SPDX-License-Identifier: GPL-3.0-or-later
// InspectorDepth — the AI label, the model status and the buttons under the parameters of Depth
// Map, Rack Focus and Relight (spec 382): Download Model, Process Whole Clip, Cancel, a progress
// bar and a status line, and Rack Focus's focus picker. Part of InspectorPanel. The maps are made
// by the MatteService on its own thread; nothing here waits for them.
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "matting/MatteService.h"
#include "ui/common/AppContext.h"
#include "core/SelectionModel.h"
#include "ui/dialogs/AiModelDialog.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/inspector/ParamGroupBox.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>

#include <algorithm>

namespace kk {

void InspectorPanel::buildDepthControls(
    ParamGroupBox* group, const EffectInstance& fx, quint64 clipId)
{
    const bool focus = fx.type == QLatin1String(fxid::RackFocus);
    if (!focus && fx.type != QLatin1String(fxid::DepthMap)
        && fx.type != QLatin1String(fxid::Relight))
        return;
    const quint64 effectId = fx.id;
    auto* badge = new QLabel(tr("AI tool. The model runs on this computer; nothing is uploaded."));
    badge->setObjectName(QStringLiteral("AiLabel"));
    badge->setWordWrap(true);
    group->addWidgetRow(tr("AI"), badge);

    QPushButton* pick = nullptr;
    if (focus) {
        pick = new QPushButton(tr("Pick Focus in Viewer"));
        pick->setObjectName(QStringLiteral("DepthPickFocus"));
        pick->setCheckable(true);
        pick->setToolTip(tr("Click something in the viewer to focus on it"));
        const ParamRef ref {clipId, ParamScope::Effect, effectId, fxkeys::FocusDistance};
        connect(pick, &QPushButton::clicked, this,
            [this, ref](bool on) { setColorPicking(ref, on); });
        if (m_ctx.selection) {
            connect(m_ctx.selection, &SelectionModel::colorPickerChanged, pick, [this, ref, pick] {
                const QSignalBlocker block(pick);
                pick->setChecked(isColorPicking(ref));
            });
        }
        pick->setChecked(isColorPicking(ref));
        group->addWidgetRow(QString(), pick);
    }

    auto* buttons = new QWidget;
    auto* layout = new QHBoxLayout(buttons);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* download = new QPushButton(tr("Download Model..."));
    download->setObjectName(QStringLiteral("DepthDownload"));
    download->setToolTip(tr("Shows what is downloaded, from where and under which licence, and "
                            "only downloads it when you press Download there."));
    auto* process = new QPushButton(tr("Process Whole Clip"));
    process->setObjectName(QStringLiteral("DepthProcess"));
    process->setToolTip(tr("Estimate the depth of every frame of the clip in the background, so "
                           "playback and the final render find it ready."));
    auto* cancel = new QPushButton(tr("Cancel"));
    cancel->setObjectName(QStringLiteral("DepthCancel"));
    layout->addWidget(download);
    layout->addWidget(process);
    layout->addWidget(cancel);
    layout->addStretch(1);
    group->addWidgetRow(QString(), buttons);
    auto* progress = new QProgressBar;
    progress->setObjectName(QStringLiteral("DepthProgress"));
    group->addWidgetRow(QString(), progress);
    auto* status = new QLabel;
    status->setObjectName(QStringLiteral("DepthStatus"));
    status->setWordWrap(true);
    group->addWidgetRow(QString(), status);

    connect(download, &QPushButton::clicked, this, [this] {
        ModelDownloadDialog::run(this, matting::depthModel());
        refreshValues();
    });
    connect(cancel, &QPushButton::clicked, this,
        [] { matting::MatteService::instance().cancelBackground(); });
    connect(process, &QPushButton::clicked, this, [this, clipId, effectId] {
        const ClipData* c = clip(clipId);
        if (!c || !m_ctx.project || !m_ctx.project->mediaPool())
            return;
        const MediaItem* item = m_ctx.project->mediaPool()->item(c->mediaId);
        if (!item)
            return;
        const Rational fps = m_ctx.project->timeline()->data().fps;
        bool full = false;
        for (const EffectInstance& x : c->effects)
            if (x.id == effectId)
                full = x.params.staticValue(fxkeys::DepthQuality, fxchoice::DepthPreview)
                           .toString()
                    == fxchoice::DepthFull;
        const double from = double(c->sourceTimeUsAt(c->start, fps)) / 1e6;
        const double to = double(c->sourceTimeUsAt(c->start + c->duration - 1, fps)) / 1e6;
        matting::MatteService::instance().queueRange(item->path, std::min(from, to),
            std::max(from, to), full ? matting::MatteQuality::Full : matting::MatteQuality::Preview,
            matting::MatteModel::Depth);
    });
    // The progress bar follows the service even when nothing else repaints the panel.
    connect(&matting::MatteService::instance(), &matting::MatteService::backgroundProgressChanged,
        group, [progress](int done, int total) {
            progress->setMaximum(std::max(1, total));
            progress->setValue(std::min(done, total));
        });

    group->addHeaderRefresh([download, process, cancel, progress, status, pick](const ClipData&) {
        auto& service = matting::MatteService::instance();
        const auto s = service.status(matting::MatteModel::Depth);
        const auto p = service.backgroundProgress();
        download->setVisible(!s.modelInstalled && s.runtimeCompiled);
        process->setEnabled(s.ready);
        if (pick)
            pick->setEnabled(s.ready);
        cancel->setVisible(p.total > 0);
        progress->setVisible(p.total > 0);
        if (p.total > 0) {
            progress->setMaximum(p.total);
            progress->setValue(std::min(p.done, p.total));
        }
        QString text;
        if (!s.ready)
            text = QObject::tr("Not available: %1 The picture is left as it is.").arg(s.reason);
        else if (p.total > 0)
            text = QObject::tr("Estimating the depth of the clip in the background...");
        else
            text = QObject::tr("Ready. Frames not estimated yet show the unprocessed picture and "
                               "fill in while you work; the final render waits for every frame.");
        if (status->text() != text)
            status->setText(text);
    });
}

} // namespace kk
