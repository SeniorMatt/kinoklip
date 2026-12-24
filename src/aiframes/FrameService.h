// SPDX-License-Identifier: GPL-3.0-or-later
// FrameService — computes and keeps the pictures of the frame models (spec 383). The renderer asks
// for the picture of a key: a finished one is returned at once (memory, then the disk cache). An
// unfinished one is queued for the worker thread (lowest priority) and the renderer shows the
// ordinary picture until then; renders for export and the render cache wait. The input pictures
// are handed over by the renderer, so colours are exactly those of the normal path, and only
// asked for when a job is really queued. The disk cache has a size limit (oldest files go first).
#pragma once

#include "aiframes/FrameBackend.h"

#include <QByteArray>
#include <QObject>
#include <QSize>

#include <atomic>
#include <functional>
#include <memory>
#include <utility>

namespace kk::aiframes {

using FramePtr = std::shared_ptr<const QImage>;

struct FrameRequest
{
    FrameModel model = FrameModel::SpeedWarp;
    /// Everything the result depends on except `sharpness`: source file and frames, weight,
    /// look, sizes. The model's id is added by the service.
    QByteArray key;
    float t = 0.0f; ///< SpeedWarp: position between the two frames
    QSize outSize; ///< SuperScale: size of the result
    float sharpness = 0.0f; ///< SuperScale: unsharp mask over the cached result
};

class FrameService : public QObject
{
    Q_OBJECT
public:
    static FrameService& instance();
    ~FrameService() override;

    /// True if @p model can run now (runtime and file present, or a test stand-in).
    [[nodiscard]] bool available(FrameModel model) const;
    /// Why not (empty when available or before anything was tried).
    [[nodiscard]] QString reason(FrameModel model) const;

    /// The input pictures (RGBA64 premultiplied; the second one only for SpeedWarp).
    using Inputs = std::function<std::pair<QImage, QImage>()>;
    /// The picture of @p request, or null: unavailable, failed, cancelled, or (without @p wait)
    /// not finished yet. @p cancelled ends a wait.
    [[nodiscard]] FramePtr frame(const FrameRequest& request, const Inputs& inputs, bool wait,
        const std::atomic<bool>* cancelled = nullptr);

    struct Progress
    {
        int waiting = 0; ///< pictures queued or being made
        int done = 0, total = 0; ///< tiles of the one being made
    };
    [[nodiscard]] Progress progress() const;
    /// Drops every queued picture and stops the one being made.
    void cancel();
    /// cancel(), then forgets the sessions, the in-memory pictures and the failures.
    void unload();

    [[nodiscard]] qint64 cacheBytes() const;
    void clearCache();
    void setCacheRoot(const QString& root);
    void setCacheLimit(qint64 bytes);

    /// Test hooks: a stand-in model, the tile size, and the number of tiles run so far.
    void setBackendFactory(BackendFactory factory);
    void setTileSize(int tile, int overlap); ///< 0, 0: the models' own
    [[nodiscard]] int runs() const;

signals:
    /// A picture was finished (queued signal: the viewer may draw the frame again).
    void frameComputed();

private:
    FrameService();
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace kk::aiframes
