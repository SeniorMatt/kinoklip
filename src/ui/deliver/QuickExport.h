// SPDX-License-Identifier: GPL-3.0-or-later
// Quick Export (File > Export > Quick Export, Cut page button): a small dialog that renders the
// active timeline with a preset through the Deliver page's render queue.
#pragma once

#include "export/ExportSettings.h"

#include <QDialog>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;

namespace kk {

struct AppContext;
class RenderQueue;

/// The preset ids offered by Quick Export (existing render presets that are known).
[[nodiscard]] QStringList quickExportPresetIds();

/// What Quick Export renders: a preset applied on a file name in a folder.
struct QuickExportRequest
{
    QString presetId;
    QString fileName; ///< without extension
    QString folder;
};

/// Adds a render job for @p request to @p queue and starts it.
/// @return the job id, or 0 with a message in @p error (unknown preset, empty timeline, bad path).
[[nodiscard]] quint64 startQuickExport(AppContext& ctx, RenderQueue& queue,
    const QuickExportRequest& request, QString* error = nullptr);

/// The dialog: preset, file name, folder, Export, and the progress of the job.
/// Thread-safety: GUI thread only.
class QuickExportDialog : public QDialog
{
    Q_OBJECT
public:
    QuickExportDialog(AppContext& ctx, RenderQueue& queue, QWidget* parent = nullptr);

    /// The request the fields describe now.
    [[nodiscard]] QuickExportRequest request() const;
    /// Id of the running or last job (0 = none yet).
    [[nodiscard]] quint64 jobId() const { return m_jobId; }

private:
    void startExport();
    void updateProgress(quint64 id);
    void browse();

    AppContext& m_ctx;
    RenderQueue& m_queue;
    QComboBox* m_preset = nullptr;
    QLineEdit* m_name = nullptr;
    QLineEdit* m_folder = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_status = nullptr;
    QPushButton* m_export = nullptr;
    QPushButton* m_close = nullptr;
    quint64 m_jobId = 0;
};

/// Connects File > Quick Export (and the Cut page button): enables it while the timeline has
/// content and opens the dialog on the queue returned by @p queue.
void connectQuickExport(AppContext& ctx, QWidget* window, std::function<RenderQueue*()> queue);

} // namespace kk
