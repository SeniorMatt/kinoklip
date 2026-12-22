// SPDX-License-Identifier: GPL-3.0-or-later
// SmartReframeDialog — Clip > Smart Reframe and Timeline > New Reframed Timeline (spec section
// 300). Not modal: with Object of Interest "Reference Point" the user drags a box on the
// timeline viewer while the dialog is open.
#pragma once

#include "reframe/ReframeJob.h"

#include <QDialog>
#include <QPointer>
#include <QRectF>
#include <QWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;

namespace kk {

struct AppContext;
class ViewerSurface;

/// Transparent layer over the timeline viewer's picture: drag a box around the subject.
class ReframePickOverlay final : public QWidget
{
    Q_OBJECT
public:
    explicit ReframePickOverlay(ViewerSurface* surface);

signals:
    /// The box in fractions of the frame (0..1, y down).
    void picked(const QRectF& box);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    ViewerSurface* m_surface;
    QPoint m_from, m_to;
    bool m_dragging = false;
};

class SmartReframeDialog final : public QDialog
{
    Q_OBJECT
public:
    enum class Purpose {
        Clips, ///< reframe the selected clips in this timeline
        NewTimeline ///< a copy of the timeline in another shape
    };
    SmartReframeDialog(AppContext& ctx, Purpose purpose, QWidget* parent = nullptr);
    ~SmartReframeDialog() override;

    /// Replaces the renderer of the analysed pictures (tests; default: the playback engine).
    void setSource(reframe::ReframeRunner::Source source) { m_source = std::move(source); }
    /// Replaces the "replace your keyframes?" question (tests).
    void setConfirm(std::function<bool()> confirm) { m_confirm = std::move(confirm); }
    /// The box of Reference Point, in fractions of the frame, on the playhead's frame.
    void setReferenceBox(const QRectF& box);
    /// Starts, as the Reframe button does.
    void run();
    [[nodiscard]] bool isRunning() const { return m_runner->isRunning(); }

private:
    void updateRows();
    void onFinished(bool ok, const QString& reason);
    [[nodiscard]] std::vector<quint64> targets() const;
    [[nodiscard]] QSize newSize() const;
    bool applyReference(std::vector<reframe::ClipPlan>& plans);

    AppContext& m_ctx;
    Purpose m_purpose;
    reframe::ReframeRunner* m_runner;
    reframe::ReframeRunner::Source m_source;
    std::function<bool()> m_confirm;
    quint64 m_timelineUid = 0;
    QSize m_size; ///< of the new timeline
    QRectF m_box;
    int64_t m_boxFrame = 0;
    QComboBox* m_shape = nullptr;
    QSpinBox* m_width = nullptr;
    QSpinBox* m_height = nullptr;
    QWidget* m_customRow = nullptr;
    QComboBox* m_interest = nullptr;
    QLabel* m_hint = nullptr;
    QSlider* m_calm = nullptr;
    QCheckBox* m_ai = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_status = nullptr;
    QPushButton* m_start = nullptr;
    QPointer<ReframePickOverlay> m_overlay;
};

} // namespace kk
