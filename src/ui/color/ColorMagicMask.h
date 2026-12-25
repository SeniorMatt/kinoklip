// SPDX-License-Identifier: GPL-3.0-or-later
// ColorMagicMask — the Magic Mask palette of the Color page (spec 226; Optional AI). The user
// clicks on a person or object in the viewer (Add Point), clicks on what does not belong to it
// (Remove Point) or drags a box around it (Draw Box); a local segmentation model (SAM 2.1, or
// MobileSAM without it; run with ONNX Runtime) outlines it on that frame. Track Forward / Track Reverse then follow it
// through the clip frame by frame (magicmask/MaskPropagation.h). The mask pictures live in the
// MagicMaskStore; the selected node keeps only their id (GradeMagicMask) and limits itself to the
// subject, like a power window does. Invert and Softness shape that limit; Clear removes the mask.
// The pictures the model sees are the program frame without grades, 960 px wide, like the Tracker.
// Thread-safety: GUI thread; the model runs on a worker thread and reports back through queued
// calls.
#pragma once

#include "magicmask/MaskPropagation.h"
#include "magicmask/MaskSegmenter.h"
#include "ui/color/ColorTracker.h"

#include <QPointer>
#include <QWidget>

#include <atomic>
#include <functional>
#include <future>
#include <memory>

class QCheckBox;
class QLabel;
class QProgressBar;
class QToolButton;
class QVBoxLayout;

namespace kk {

class ColorSession;
class PlaybackEngine;
class Project;
class ValueField;

class ColorMagicMaskPanel : public QWidget
{
    Q_OBJECT
public:
    ColorMagicMaskPanel(
        ColorSession* session, PlaybackEngine* engine, Project* project, QWidget* parent = nullptr);
    ~ColorMagicMaskPanel() override;

    /// Tests: the picture source (as the Tracker's) and a stand-in model.
    void setFrameSourceOverride(ColorTrackerPanel::FrameSource source)
    {
        m_override = std::move(source);
    }
    using SegmenterFactory = std::function<std::unique_ptr<magicmask::MaskSegmenter>(QString* why)>;
    void setSegmenterFactory(SegmenterFactory factory);

    enum class Tool {
        None,
        AddPoint,
        RemovePoint,
        Box
    };
    [[nodiscard]] Tool tool() const;
    /// True while a viewer tool is on: the page lets the viewer pick for the panel.
    [[nodiscard]] bool toolActive() const { return tool() != Tool::None; }
    /// A click (empty rect, the point is the top left) or drag (a rectangle) in the viewer, in
    /// fractions of the program frame. Adds a prompt for the playhead frame and outlines the
    /// subject there. False if nothing was started (the reason is in status()).
    bool addPrompt(const QRectF& frameRect);
    /// Outlines the subject at the playhead from the prompts so far (as addPrompt() does).
    bool outlineHere();
    /// Track Forward / Track Reverse from the playhead; uses the prompts of this frame, else
    /// the mask already there.
    bool trackFromPlayhead(bool forward);
    void stop();
    [[nodiscard]] bool isRunning() const { return m_running; }
    /// Removes the node's mask and its pictures.
    void clearMask();
    /// Forgets the prompts of the playhead frame (not the mask).
    void clearPrompts();
    [[nodiscard]] QString status() const { return statusText(); }
    /// A click or box held for the playhead frame, in fractions of the program frame (the
    /// viewer draws them); empty when the playhead is on another frame.
    struct PromptView
    {
        QPointF pos;
        bool positive = true;
        QRectF box;
    };
    [[nodiscard]] QVector<PromptView> promptsForViewer() const;
    /// Number of prompts held for the playhead frame.
    [[nodiscard]] int promptCount() const;
    /// Sets the controls back (Reset of the palette): same as Clear.
    void resetAll()
    {
        clearMask();
        setNodeDepth(tr("Reset Depth Range"), [](GradeDepthRange& d) { d = GradeDepthRange {}; });
    }

    [[nodiscard]] QToolButton* addButton() const { return m_add; }
    [[nodiscard]] QToolButton* removeButton() const { return m_remove; }
    [[nodiscard]] QToolButton* boxButton() const { return m_box; }
    [[nodiscard]] QToolButton* forwardButton() const { return m_forward; }
    [[nodiscard]] QToolButton* reverseButton() const { return m_reverse; }
    [[nodiscard]] QToolButton* stopButton() const { return m_stop; }
    [[nodiscard]] QToolButton* clearButton() const { return m_clear; }
    [[nodiscard]] QToolButton* downloadButton() const { return m_download; }
    [[nodiscard]] QCheckBox* invertBox() const { return m_invert; }
    [[nodiscard]] QCheckBox* refineBox() const { return m_refine; }
    [[nodiscard]] ValueField* softnessField() const { return m_softness; }
    [[nodiscard]] QProgressBar* progressBar() const { return m_progress; }
    [[nodiscard]] QCheckBox* depthBox() const { return m_depthOn; }
    [[nodiscard]] ValueField* depthFarField() const { return m_depthFar; }

signals:
    /// The viewer tool was switched on or off (the page turns the viewer's pick mode on or off).
    void toolChanged();
    /// The pictures of a mask changed (the page redraws).
    void maskChanged();

private:
    struct Run;
    /// The Depth Range rows under the Magic Mask controls (spec 382).
    void buildDepthRows(QVBoxLayout* layout);
    void refreshDepth();
    void setNodeDepth(const QString& label, const std::function<void(GradeDepthRange&)>& edit);
    void refresh();
    void setStatus(const QString& text);
    [[nodiscard]] QString statusText() const;
    bool modelsReady(QString* why) const;
    bool start(magicmask::Direction direction, int firstFrame, int lastFrame,
        const magicmask::PromptSet& prompts, bool single);
    void onProgress(int done, int total);
    void onFinished(int made, const QString& reason);
    void setNodeMask(const QString& label, const std::function<void(GradeMagicMask&)>& edit);

    QPointer<ColorSession> m_session;
    QPointer<PlaybackEngine> m_engine;
    Project* m_project = nullptr;
    ColorTrackerPanel::FrameSource m_override;
    SegmenterFactory m_factory;

    QToolButton* m_add = nullptr;
    QToolButton* m_remove = nullptr;
    QToolButton* m_box = nullptr;
    QToolButton* m_forward = nullptr;
    QToolButton* m_reverse = nullptr;
    QToolButton* m_stop = nullptr;
    QToolButton* m_clear = nullptr;
    QToolButton* m_download = nullptr;
    QCheckBox* m_invert = nullptr;
    QCheckBox* m_refine = nullptr;
    ValueField* m_softness = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_status = nullptr;
    QLabel* m_ai = nullptr;
    QCheckBox* m_depthOn = nullptr;
    QCheckBox* m_depthInvert = nullptr;
    ValueField* m_depthNear = nullptr;
    ValueField* m_depthFar = nullptr;
    ValueField* m_depthSoft = nullptr;
    QToolButton* m_depthDownload = nullptr;
    QLabel* m_depthStatus = nullptr;

    // Prompts of the frame they were given on (fractions of the program frame).
    struct PromptFraction
    {
        QPointF pos;
        bool positive = true;
    };
    QVector<PromptFraction> m_points;
    QRectF m_boxFraction; ///< null = no box
    int64_t m_promptFrame = -1;

    std::shared_ptr<std::atomic<bool>> m_cancel;
    std::shared_ptr<Run> m_run;
    bool m_running = false;
    bool m_refreshing = false;
};

} // namespace kk
