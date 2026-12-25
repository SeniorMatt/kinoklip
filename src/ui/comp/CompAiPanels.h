// SPDX-License-Identifier: GPL-3.0-or-later
// CompAiPanels — the Compositing Inspector's controls of the Magic Mask node and the Object
// Removal node (spec section 388). They use the same models, consent dialog, caches and fill
// service as the Color page's Magic Mask palette and the Edit page's Object Removal effect.
#pragma once

#include "magicmask/MaskSegmenter.h"

#include <QImage>
#include <QPointer>
#include <QWidget>

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <thread>

class QLabel;
class QPushButton;

namespace kk {

struct AppContext;
struct CompNode;
class CompSession;

/// The picture of a comp frame of one node, asked for from a worker thread: the request is made
/// on the GUI thread (the engine's), the worker waits. Null when cancelled or not drawable.
using CompFrames = std::function<QImage(int frame, const std::atomic<bool>& cancel)>;

/// Tracks the subject in the box of a Magic Mask node through the clip.
class CompMagicMaskPanel : public QWidget
{
    Q_OBJECT
public:
    CompMagicMaskPanel(AppContext& ctx, CompSession* session, QWidget* parent = nullptr);
    ~CompMagicMaskPanel() override;

    void setNode(quint64 nodeId);
    /// The Track button: false with the reason in statusText() when nothing was started.
    bool track();
    void stop();
    void clearMask();
    [[nodiscard]] bool isRunning() const { return m_running; }
    [[nodiscard]] QString statusText() const;

    /// Tests: stand-ins for the model and the renderer.
    using SegmenterFactory
        = std::function<std::unique_ptr<magicmask::MaskSegmenter>(QString* why)>;
    void setSegmenterFactory(SegmenterFactory factory) { m_factory = std::move(factory); }
    void setFramesOverride(CompFrames frames) { m_override = std::move(frames); }

private:
    void refresh();
    void finish(int made, const QString& reason);

    AppContext& m_ctx;
    QPointer<CompSession> m_session;
    SegmenterFactory m_factory;
    CompFrames m_override;
    quint64 m_node = 0;
    quint64 m_runNode = 0;
    bool m_running = false;
    std::shared_ptr<std::atomic<bool>> m_cancel;
    std::thread m_thread;
    QString m_message;
    QPushButton* m_download = nullptr;
    QPushButton* m_track = nullptr;
    QPushButton* m_stop = nullptr;
    QPushButton* m_clear = nullptr;
    QLabel* m_status = nullptr;
};

/// Generate Fill / Generate AI Fill and the clean plate of an Object Removal node.
class CompRemovalPanel : public QWidget
{
    Q_OBJECT
public:
    CompRemovalPanel(AppContext& ctx, CompSession* session, QWidget* parent = nullptr);

    void setNode(quint64 nodeId);
    bool generate();
    [[nodiscard]] QString statusText() const;
    void setFramesOverride(CompFrames frames) { m_override = std::move(frames); }

private:
    void refresh();

    AppContext& m_ctx;
    QPointer<CompSession> m_session;
    CompFrames m_override;
    quint64 m_node = 0;
    QString m_message;
    QPushButton* m_download = nullptr;
    QPushButton* m_generate = nullptr;
    QPushButton* m_cancel = nullptr;
    QPushButton* m_plate = nullptr;
    QLabel* m_status = nullptr;
};

} // namespace kk
