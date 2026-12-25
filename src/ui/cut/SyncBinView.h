// SPDX-License-Identifier: GPL-3.0-or-later
// Sync Bin of the Cut page: every camera of the multicam clip under the playhead, each at the
// same moment. A selected camera is what Source Overwrite places; a double-click switches the
// clip to it.
#pragma once

#include "core/Multicam.h"
#include "ui/timeline/TimelineController.h"

#include <QListWidget>

class QTimer;

namespace kk {

struct AppContext;

class SyncBinView : public QListWidget
{
    Q_OBJECT
public:
    SyncBinView(AppContext& ctx, TimelineController* controller, QWidget* parent = nullptr);

    /// Reads the cameras at the playhead and their pictures.
    void refresh();
    [[nodiscard]] const QVector<multicam::SyncedShot>& shots() const { return m_shots; }
    /// The selected camera as material for a smart edit; empty without a selection.
    [[nodiscard]] QVector<SourceSelection> material() const;

protected:
    void showEvent(QShowEvent* event) override;

private:
    void scheduleRefresh();
    void refreshPictures();

    AppContext& m_ctx;
    TimelineController* m_controller = nullptr;
    QTimer* m_delay = nullptr;
    QVector<multicam::SyncedShot> m_shots;
};

} // namespace kk
