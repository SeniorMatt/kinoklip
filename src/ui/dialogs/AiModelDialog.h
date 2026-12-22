// SPDX-License-Identifier: GPL-3.0-or-later
// AiModelDialog — the download of the AI model of Background Removal and its management (spec
// 78): the dialog that tells what will be downloaded (name, size, licence, source) and only then
// downloads it, and the Preferences page "AI Models" that shows, downloads and removes the model
// and clears the matte cache.
#pragma once

#include "matting/ModelCatalog.h"
#include "matting/ModelDownload.h"

#include <QDialog>

#include <QVector>

class QLabel;
class QProgressBar;
class QPushButton;

namespace kk {

class SettingsPageRegistry;

/// Shows what the model is and where it comes from; nothing is fetched until Download is pressed.
class ModelDownloadDialog final : public QDialog
{
    Q_OBJECT
public:
    /// @p also (optional) is a small companion file downloaded right after @p model under the same
    /// consent (the speech detector that goes with a speech model).
    explicit ModelDownloadDialog(const matting::ModelInfo& model, QWidget* parent = nullptr,
        const matting::ModelInfo* also = nullptr);

    /// Runs the dialog for @p model (default: the video model); true if it is installed afterwards.
    static bool run(QWidget* parent);
    static bool run(QWidget* parent, const matting::ModelInfo& model,
        const matting::ModelInfo* also = nullptr);
    /// One consent for a model made of several files: @p summary names it (its size is the whole
    /// download's), @p files are fetched one after the other. True if all are installed afterwards.
    static bool runSet(QWidget* parent, const matting::ModelInfo& summary,
        const QVector<matting::ModelInfo>& files);
    /// The facts shown (tests).
    [[nodiscard]] QString infoText() const;
    /// Starts the download as the Download button does (tests with a fake model).
    void startDownload();

private:
    void onFinished(bool ok, const QString& message);

    matting::ModelInfo m_model;
    QVector<matting::ModelInfo> m_more; ///< files that follow under the same consent
    qsizetype m_next = -1; ///< index in m_more being fetched, -1 while m_model is
    QLabel* m_info = nullptr;
    QLabel* m_message = nullptr;
    QProgressBar* m_progress = nullptr;
    QPushButton* m_download = nullptr;
    QPushButton* m_cancel = nullptr;
    matting::ModelDownload* m_job = nullptr;
};

/// Adds the "AI Models" page to Preferences > System.
void registerAiModelsPage(SettingsPageRegistry& pages);

} // namespace kk
