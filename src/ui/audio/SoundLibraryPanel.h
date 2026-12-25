// SPDX-License-Identifier: GPL-3.0-or-later
// SoundLibraryPanel — the Sound Library of the Audio page (spec 378): the sounds in folders the
// user adds, with search, preview, a sync point, favourites, and insert at the playhead.
#pragma once

#include <QHash>
#include <QSet>
#include <QStringList>
#include <QWidget>

class QAudioOutput;
class QCheckBox;
class QLabel;
class QLineEdit;
class QMediaPlayer;
class QPushButton;
class QTreeWidget;

namespace kk {

struct AppContext;
class SoundWaveform;

/// Folders, favourites and sync points belong to the user (QSettings "soundLibrary/..."), not
/// to the project; only Insert changes the project, in one undo step.
///
/// Thread-safety: GUI thread only (folders are read on a worker thread).
class SoundLibraryPanel : public QWidget
{
    Q_OBJECT
public:
    explicit SoundLibraryPanel(AppContext& ctx, QWidget* parent = nullptr);

    /// The audio files of @p folders and their subfolders, sorted by name (at most kMaxFiles).
    [[nodiscard]] static QStringList scan(const QStringList& folders);
    static constexpr int kMaxFiles = 20000;

    void addFolder(const QString& folder);
    void removeFolder(const QString& folder);
    [[nodiscard]] QStringList folders() const;
    void setFavourite(const QString& path, bool on);
    [[nodiscard]] bool isFavourite(const QString& path) const { return m_favourites.contains(path); }
    /// The moment of @p path that lands on the playhead when it is inserted.
    void setSyncPointUs(const QString& path, qint64 us);
    [[nodiscard]] qint64 syncPointUs(const QString& path) const { return m_sync.value(path, 0); }
    /// The selected file, "" if none.
    [[nodiscard]] QString selectedPath() const;
    void select(const QString& path);
    /// The files listed now (search and "Favourites only" applied).
    [[nodiscard]] QStringList listed() const;
    /// Puts @p path on an audio track with its sync point at the playhead: the armed track, else
    /// the first unlocked track with room there, else a new track. False if it cannot be read.
    bool insert(const QString& path);
    /// Reads the folders again (in the background).
    void rescan();

private:
    void filter();
    void selectionChanged();
    void togglePlay();
    void save() const;

    AppContext& m_ctx;
    QStringList m_folders;
    QSet<QString> m_favourites;
    QHash<QString, qint64> m_sync;
    QStringList m_files;
    int m_scan = 0; ///< the newest scan; older results are dropped
    QLineEdit* m_search = nullptr;
    QCheckBox* m_onlyFavourites = nullptr;
    QTreeWidget* m_list = nullptr;
    SoundWaveform* m_wave = nullptr;
    QPushButton* m_play = nullptr;
    QPushButton* m_insert = nullptr;
    QPushButton* m_star = nullptr;
    QLabel* m_status = nullptr;
    QMediaPlayer* m_player = nullptr; ///< made on the first Play
    QAudioOutput* m_output = nullptr;
};

} // namespace kk
