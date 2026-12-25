// SPDX-License-Identifier: GPL-3.0-or-later
// DialogActions implementation.
#include "ui/dialogs/SmartReframeDialog.h"
#include "ui/dialogs/DialogActions.h"

#include "core/Project.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/dialogs/ClipAttributesDialog.h"
#include "ui/dialogs/HistoryWindow.h"
#include "ui/dialogs/KeyboardCustomizationDialog.h"
#include "ui/dialogs/NormalizeAudioDialog.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/dialogs/ProjectSettingsDialog.h"
#include "ui/dialogs/RippleDeleteSilenceDialog.h"
#include "ui/dialogs/ScriptTimelineDialog.h"
#include "ui/dialogs/AiModelDialog.h"
#include "ui/dialogs/StemsDialog.h"
#include "ui/timeline/AutoAlignUi.h"

#include <QAction>
#include <QMessageBox>
#include <QWidget>

namespace kk {

void connectDialogActions(
    AppContext& ctx, QWidget* window, std::function<void()> onPreferencesChanged)
{
    applyHwAccelPreference(); // the stored choice applies from start-up on
    ActionRegistry& actions = *ctx.actions;
    QObject::connect(actions.action(QStringLiteral("file.project_settings")), &QAction::triggered,
        window, [&ctx, window, onPreferencesChanged] {
            ProjectSettingsDialog dialog(ctx.project, window);
            if (onPreferencesChanged) // the autosave interval lives in General Options too
                QObject::connect(&dialog, &ProjectSettingsDialog::preferencesChanged, window,
                    onPreferencesChanged);
            dialog.exec();
        });
    // Clip > Clip Attributes: the media of the clips selected in the timeline, else the media
    // pool selection (published into the action's data by the media pool panel).
    if (actions.contains(QStringLiteral("clip.attributes"))) {
        QAction* attributes = actions.action(QStringLiteral("clip.attributes"));
        QObject::connect(attributes, &QAction::triggered, window, [&ctx, window, attributes] {
            // From timeline clips the audio routing is per clip (spec 31.16).
            const QVector<quint64> clips = clipattributes::timelineClips(ctx);
            if (!clips.isEmpty()) {
                clipattributes::editClips(*ctx.project, clips, window);
                return;
            }
            QStringList ids = clipattributes::timelineTargets(ctx);
            if (ids.isEmpty())
                ids = attributes->data().toStringList();
            clipattributes::edit(*ctx.project, ids, window);
        });
    }
    // Clip > Smart Reframe and Timeline > New Reframed Timeline (spec 300): not modal, so the
    // viewer can be dragged on for the reference point; one dialog at a time.
    for (const auto& [id, purpose] :
        {std::pair {"clip.smart_reframe", SmartReframeDialog::Purpose::Clips},
            std::pair {"timeline.reframe_copy", SmartReframeDialog::Purpose::NewTimeline}}) {
        QObject::connect(actions.action(QString::fromLatin1(id)), &QAction::triggered, window,
            [&ctx, window, purpose] {
                delete window->findChild<SmartReframeDialog*>(QString(), Qt::FindDirectChildrenOnly);
                auto* dialog = new SmartReframeDialog(ctx, purpose, window);
                dialog->setAttribute(Qt::WA_DeleteOnClose);
                dialog->show();
                dialog->raise();
            });
    }
    // Clip > Normalize Audio Levels: the selected audio clips (and the audio of selected video
    // clips); with none, a hint instead of an empty dialog.
    QObject::connect(actions.action(QStringLiteral("clip.normalize_audio")), &QAction::triggered,
        window, [&ctx, window] {
            const QVector<quint64> clips = ctx.selection
                ? normalizeTargets(*ctx.project, *ctx.selection)
                : QVector<quint64>();
            if (clips.isEmpty()) {
                QMessageBox::information(window, NormalizeAudioDialog::tr("Normalize Audio Levels"),
                    NormalizeAudioDialog::tr("Select one or more audio clips in the timeline."));
                return;
            }
            NormalizeAudioDialog dialog(ctx.project, clips, window);
            dialog.exec();
        });
    // Edit > Ripple Delete Silence (issue 50): the selected audio clips and the audio of the
    // selected video clips, each analysed on its own.
    QObject::connect(actions.action(QStringLiteral("edit.ripple_delete_silence")),
        &QAction::triggered, window, [&ctx, window] {
            const QVector<quint64> clips
                = ctx.selection ? silenceTargets(*ctx.project, *ctx.selection) : QVector<quint64>();
            if (clips.isEmpty()) {
                QMessageBox::information(window, RippleDeleteSilenceDialog::tr("Ripple Delete Silence"),
                    RippleDeleteSilenceDialog::tr("Select one or more audio clips in the timeline."));
                return;
            }
            // Not modal: the timeline stays usable (scroll, zoom, edit) while the red preview
            // shows. One dialog at a time; a new one replaces the old.
            delete window->findChild<RippleDeleteSilenceDialog*>(QString(), Qt::FindDirectChildrenOnly);
            auto* dialog = new RippleDeleteSilenceDialog(ctx.project, clips, window);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowFlag(Qt::Tool, true);
            dialog->show();
            dialog->raise();
        });
    // Media Pool > New Timeline from Script: the selected media pool clips.
    if (actions.contains(QStringLiteral("mediapool.timeline_from_script"))) {
        QAction* script = actions.action(QStringLiteral("mediapool.timeline_from_script"));
        QObject::connect(script, &QAction::triggered, window, [&ctx, window, script] {
            ScriptTimelineDialog dialog(ctx.project, script->data().toStringList(), window);
            // The Transcript panel does the transcribing (it asks for the model).
            QObject::connect(&dialog, &ScriptTimelineDialog::transcribeRequested, window,
                [&ctx](const QStringList& ids) {
                    QAction* a = ctx.actions->action(QStringLiteral("mediapool.transcribe"));
                    a->setData(ids);
                    a->setEnabled(true);
                    a->trigger();
                });
            dialog.exec();
        });
    }
    // Separate Stems (spec 390): the selected media pool clips, or the selected audio clips of
    // the timeline. The model is downloaded only after the user says so.
    const auto separate = [&ctx, window](const QStringList& media, const QVector<quint64>& clips) {
        StemsDialog dialog(ctx.project, media, clips, window);
        if (dialog.isEmpty()) {
            QMessageBox::information(window, StemsDialog::tr("Separate Stems"),
                StemsDialog::tr("Select one or more clips with sound."));
            return;
        }
        if (!stems::available()) {
            QMessageBox::information(window, StemsDialog::tr("Separate Stems"),
                StemsDialog::tr("This build cannot run AI models."));
            return;
        }
        if (!stems::hasTestBackend() && !matting::isInstalled(stems::model())
            && !ModelDownloadDialog::run(window, stems::model()))
            return;
        dialog.start();
        dialog.exec();
    };
    if (actions.contains(QStringLiteral("mediapool.separate_stems"))) {
        QAction* a = actions.action(QStringLiteral("mediapool.separate_stems"));
        QObject::connect(a, &QAction::triggered, window,
            [a, separate] { separate(a->data().toStringList(), {}); });
    }
    QObject::connect(actions.action(QStringLiteral("clip.separate_stems")), &QAction::triggered,
        window, [&ctx, separate] {
            separate({},
                ctx.selection ? normalizeTargets(*ctx.project, *ctx.selection) : QVector<quint64>());
        });
    // Clip > Auto Align Clips (issue 16): the selected clips against the reference clip.
    for (const auto& [id, method] : {std::pair {"clip.auto_align_waveform", autoalign::Method::Waveform},
             std::pair {"clip.auto_align_timecode", autoalign::Method::Timecode}}) {
        QObject::connect(actions.action(QString::fromLatin1(id)), &QAction::triggered, window,
            [&ctx, window, method] { runAutoAlign(ctx, window, method); });
    }
    // Edit > History > Open History Window: one non-modal window per main window, kept
    // (hidden) when closed so it reopens where the user left it.
    QObject::connect(actions.action(QStringLiteral("edit.history_window")), &QAction::triggered,
        window, [&ctx, window] {
            auto* history = window->findChild<HistoryWindow*>();
            if (!history)
                history = new HistoryWindow(ctx.project, window);
            history->show();
            history->raise();
            history->activateWindow();
        });
    QObject::connect(actions.action(QStringLiteral("edit.keyboard_customization")),
        &QAction::triggered, window, [&ctx, window] {
            KeyboardCustomizationDialog dialog(*ctx.actions, window);
            dialog.exec();
        });
    QObject::connect(actions.action(QStringLiteral("settings.plugins")), &QAction::triggered,
        window, [&ctx, window, onPreferencesChanged] {
            PreferencesDialog dialog(ctx.settingsPages, window);
            dialog.showSection(QStringLiteral("plugins"));
            if (onPreferencesChanged)
                QObject::connect(
                    &dialog, &PreferencesDialog::preferencesChanged, window, onPreferencesChanged);
            dialog.exec();
        });
    QObject::connect(actions.action(QStringLiteral("edit.preferences")), &QAction::triggered,
        window, [&ctx, window, onPreferencesChanged] {
            PreferencesDialog dialog(ctx.settingsPages, window);
            // The command palette asks for one setting through the action's data (spec 335).
            QAction* action = ctx.actions->action(QStringLiteral("edit.preferences"));
            const QString setting = action->data().toString();
            action->setData(QVariant());
            if (!setting.isEmpty())
                dialog.showSetting(setting);
            if (onPreferencesChanged)
                QObject::connect(
                    &dialog, &PreferencesDialog::preferencesChanged, window, onPreferencesChanged);
            dialog.exec();
        });
}

} // namespace kk
