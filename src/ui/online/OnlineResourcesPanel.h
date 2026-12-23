// SPDX-License-Identifier: GPL-3.0-or-later
// The Online Resources panel (Edit and Media page, spec 295): search free stock video, photos
// and audio. It sends nothing until the user searches.
#pragma once

#include "online/OnlineProvider.h"
#include "ui/common/PanelFrame.h"

#include <QHash>
#include <QPointer>

#include <memory>

class QAudioOutput;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QMediaPlayer;
class QPushButton;
class QTabBar;
class QTemporaryDir;
class QVideoSink;

namespace kk {

struct AppContext;

class OnlineResourcesPanel final : public PanelFrame
{
    Q_OBJECT
public:
    explicit OnlineResourcesPanel(AppContext& ctx, QWidget* parent = nullptr);
    ~OnlineResourcesPanel() override;

    /// Searches for the words in the field (Return and the Search button).
    void search();
    [[nodiscard]] const QVector<online::Result>& results() const { return m_results; }

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    [[nodiscard]] const online::Provider* service() const;
    [[nodiscard]] online::Kind kind() const;
    void fillServices();
    void fillFilters();
    void criteriaChanged();
    void clearResults();
    /// @p attempt: how often this page was asked for already (an overloaded service is asked again).
    void fetch(int page, int attempt = 0);
    void onSearchFinished(const QString& error);
    void addResult(const online::Result& result);
    void loadThumbnails();
    void showDetails();
    void playPreview();
    void stopPreview();
    void importSelected();
    void updateNotice();
    [[nodiscard]] const online::Result* selected() const;

    AppContext& m_ctx;
    QLineEdit* m_search = nullptr;
    QTabBar* m_tabs = nullptr;
    QComboBox* m_service = nullptr;
    QHash<int, QString> m_chosenService; ///< by tab (online::Kind); only what the user picked
    QVector<QComboBox*> m_filters;
    QWidget* m_filterRow = nullptr;
    QLabel* m_notice = nullptr;
    QPushButton* m_addKey = nullptr;
    QLabel* m_status = nullptr;
    QListWidget* m_list = nullptr;
    QPushButton* m_more = nullptr;
    QWidget* m_details = nullptr;
    QLabel* m_picture = nullptr;
    QLabel* m_text = nullptr;
    QLabel* m_warning = nullptr;
    QLabel* m_link = nullptr;
    QPushButton* m_play = nullptr;
    QPushButton* m_import = nullptr;

    QVector<online::Result> m_results;
    online::Query m_query; ///< the last search
    QString m_searchedService; ///< who received m_query; empty = nobody yet
    QPointer<QObject> m_searching; ///< the running transfer, or the timer before the next attempt
    int m_attempt = 0; ///< of the running search
    QPointer<QObject> m_previewing;
    QPointer<QObject> m_thumbOwner; ///< parent of the running thumbnail transfers
    int m_thumbsRunning = 0;

    QMediaPlayer* m_player = nullptr;
    QAudioOutput* m_audio = nullptr;
    QVideoSink* m_sink = nullptr;
    std::unique_ptr<QTemporaryDir> m_previewDir;
};

} // namespace kk
