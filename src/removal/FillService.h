// SPDX-License-Identifier: GPL-3.0-or-later
// FillService — runs one "Generate AI Fill" of Object Removal (spec 354) on a low-priority
// thread: decodes the clip's source frames, runs fillSequence() and puts the pictures in the
// FillStore. One job at a time. Call from the GUI thread.
#pragma once

#include "removal/FillModel.h"

#include <QImage>
#include <QObject>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kk::removal {

struct FillRequest
{
    quint64 fillId = 0;
    QString mediaPath;
    std::vector<int64_t> ms; ///< source time of every frame of the clip, in clip order
    /// What to remove on frame @p i of the list, at @p size (Grayscale8). Runs on the worker.
    std::function<QImage(int i, QSize size)> hole;
    /// False: only background that some frame shows, carried with the camera (no model needed).
    bool useModel = true;
    /// >= 0: fill from this frame of the list, moved with the camera (FillJobInput::plate).
    int plate = -1;
    /// Frame @p i of the list from elsewhere than the media file (a Compositing node's input);
    /// called on the worker, which may be asked to stop.
    std::function<QImage(int i, const std::atomic<bool>& cancel)> frame;
};

class FillService : public QObject
{
    Q_OBJECT
public:
    static FillService& instance();
    ~FillService() override;

    /// False if a job runs already, or the request is empty.
    bool start(FillRequest request);
    void cancel();
    [[nodiscard]] bool isRunning() const;
    [[nodiscard]] quint64 runningId() const;
    [[nodiscard]] int done() const;
    [[nodiscard]] int total() const;
    /// What the last job of @p id ended with ("" while running or never run).
    [[nodiscard]] QString message(quint64 id) const;

    /// Tests: stand-ins for the decoder and the model.
    using FrameSource = std::function<QImage(const QString& path, int64_t ms)>;
    using InpainterFactory = std::function<std::unique_ptr<Inpainter>(QString* why)>;
    void setFrameSource(FrameSource source);
    void setInpainterFactory(InpainterFactory factory);
    [[nodiscard]] bool hasStandInModel() const;

signals:
    void changed(); ///< progress or the end of a job (GUI thread)

private:
    FillService();
    void finish(const QString& message);
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace kk::removal
