// SPDX-License-Identifier: GPL-3.0-or-later
// Scene Cut Detection on a source file from the media pool: find the shots, correct the list by
// hand, then add them as subclips beside the clip or in a bin of their own.
#pragma once

#include "core/MediaItem.h"

#include <QDialog>
#include <QVector>

#include <atomic>
#include <memory>

class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QProgressBar;
class QPushButton;
class QThread;

namespace kk {

class Project;

class SceneCutDialog : public QDialog
{
    Q_OBJECT
public:
    /// For video file item @p mediaId (a subclip is searched within its limits).
    SceneCutDialog(Project& project, const QString& mediaId, QWidget* parent = nullptr);
    ~SceneCutDialog() override;

    /// The cuts in media µs, ascending: where the second and each later shot begins.
    [[nodiscard]] QVector<int64_t> cutsUs() const { return m_cuts; }
    void setCutsUs(QVector<int64_t> cuts);
    /// Adds a cut inside the clip; false outside it or where one is already.
    bool addCutUs(int64_t us);
    void removeCutUs(int64_t us);

    /// Searches the file on a worker thread; the list fills when it is done.
    void detect();
    void cancelDetection();
    [[nodiscard]] bool isDetecting() const { return m_worker != nullptr; }

    /// One subclip per shot, in a new bin when @p ownBin, as one undo step. Returns their ids.
    QStringList createSubclips(bool ownBin);

private:
    void rebuildList();
    void refreshPictures();
    void stopWorker();

    Project& m_project;
    MediaItem m_item;
    Rational m_fps;
    QVector<int64_t> m_cuts;
    std::shared_ptr<std::atomic_bool> m_stop;
    std::shared_ptr<std::atomic_int> m_percent;
    QThread* m_worker = nullptr;

    QDoubleSpinBox* m_threshold = nullptr;
    QPushButton* m_detect = nullptr;
    QPushButton* m_cancel = nullptr;
    QProgressBar* m_progress = nullptr;
    QListWidget* m_list = nullptr;
    QLineEdit* m_entry = nullptr;
    QLabel* m_count = nullptr;
};

} // namespace kk
