// SPDX-License-Identifier: GPL-3.0-or-later
#include "aiframes/FrameService.h"

#include "aiframes/FrameMath.h"
#include "aiframes/FrameModels.h"
#include "core/Preferences.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QThread>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <tuple>

#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace kk::aiframes {

namespace {

constexpr qint64 kCacheLimit = 4LL * 1024 * 1024 * 1024;
constexpr qint64 kMemoryBytes = 512LL * 1024 * 1024;
/// Viewer pictures waiting at once: more would only mean reading back frames that playback has
/// passed long before the model gets to them.
constexpr size_t kViewerQueue = 2;

struct Job
{
    FrameRequest request;
    QString id; ///< disk file name stem
    QImage first, second;
    int waiters = 0; ///< renders blocked on it
};

/// 16-bit pictures are stored as they are: PNG would un-premultiply a premultiplied QImage.
QImage rawView(const QImage& image, QImage::Format format)
{
    return QImage(image.constBits(), image.width(), image.height(), image.bytesPerLine(), format)
        .copy();
}

} // namespace

struct FrameService::Impl
{
    mutable std::mutex mutex;
    std::condition_variable wake; ///< the worker waits here
    std::condition_variable done; ///< waiting renders wait here
    std::unique_ptr<QThread> thread;
    bool stop = false;

    std::deque<std::shared_ptr<Job>> queue;
    std::shared_ptr<Job> running;
    std::atomic<bool> abort {false}; ///< stop the running job
    int tilesDone = 0, tilesTotal = 0;

    std::map<QString, FramePtr> memory; ///< key + sharpness -> picture
    std::deque<QString> order;
    qint64 memoryBytes = 0;
    std::set<QString> failed; ///< job ids

    BackendFactory factory;
    QString cacheRoot;
    qint64 limit = kCacheLimit;
    int tile = 0, overlap = 0;
    QString error[2];
    std::atomic<int> runCount {0};
    std::atomic<bool> resetBackends {false};

    std::unique_ptr<FrameBackend> backend[2]; ///< worker only

    FrameService* owner = nullptr;

    QString root() const
    {
        return cacheRoot.isEmpty()
            ? prefs::effectiveCacheDirectory() + QStringLiteral("/AiFrameCache")
            : cacheRoot;
    }

    static QString idOf(const FrameRequest& r)
    {
        QCryptographicHash h(QCryptographicHash::Sha1);
        h.addData(frameModel(r.model).id.toUtf8());
        h.addData(r.key);
        h.addData(QByteArray::number(double(r.t), 'f', 3) + ' '
            + QByteArray::number(r.outSize.width()) + 'x' + QByteArray::number(r.outSize.height()));
        return QString::fromLatin1(h.result().toHex());
    }

    static QString memoryKey(const QString& id, const FrameRequest& r)
    {
        return id + QLatin1Char('|') + QString::number(double(r.sharpness), 'f', 2);
    }

    FramePtr remember(const QString& key, const QImage& image)
    {
        auto ptr = std::make_shared<const QImage>(image);
        auto [it, inserted] = memory.insert_or_assign(key, ptr);
        Q_UNUSED(it);
        if (inserted) {
            order.push_back(key);
            memoryBytes += image.sizeInBytes();
        }
        while (order.size() > 1 && memoryBytes > kMemoryBytes) {
            const auto old = memory.find(order.front());
            order.pop_front();
            if (old != memory.end()) {
                memoryBytes -= old->second->sizeInBytes();
                memory.erase(old);
            }
        }
        return ptr;
    }

    /// The picture from memory or disk. The lock is held (reading a PNG is quick next to the
    /// model, and only the render thread and the worker come here).
    FramePtr find(const QString& id, const FrameRequest& r)
    {
        const QString key = memoryKey(id, r);
        const auto it = memory.find(key);
        if (it != memory.end())
            return it->second;
        const QString path = root() + QLatin1Char('/') + id + QStringLiteral(".png");
        if (!QFileInfo::exists(path))
            return {};
        QImage stored(path);
        if (stored.isNull()) {
            QFile::remove(path);
            return {};
        }
        stored = stored.convertToFormat(QImage::Format_RGBA64);
        return remember(key,
            sharpened(rawView(stored, QImage::Format_RGBA64_Premultiplied), r.sharpness));
    }

    void store(const QString& id, const QImage& image)
    {
        const QString dir = root();
        QDir().mkpath(dir);
        QSaveFile file(dir + QLatin1Char('/') + id + QStringLiteral(".png"));
        if (!file.open(QIODevice::WriteOnly))
            return;
        if (rawView(image, QImage::Format_RGBA64).save(&file, "PNG", 80))
            file.commit();
        prune(dir);
    }

    void prune(const QString& dir) const
    {
        const QFileInfoList files
            = QDir(dir).entryInfoList({QStringLiteral("*.png")}, QDir::Files, QDir::Time);
        qint64 total = 0;
        for (const QFileInfo& f : files) { // newest first
            total += f.size();
            if (total > limit)
                QFile::remove(f.filePath());
        }
    }

    void ensureThread()
    {
        if (thread)
            return;
        thread.reset(QThread::create([this] { loop(); }));
        thread->setObjectName(QStringLiteral("AiFrameWorker"));
        thread->start(QThread::LowestPriority);
    }

    // ---- worker ----

    void loop()
    {
#ifdef __linux__
        // As MatteService: the model's threads inherit the low priority.
        setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), 15);
#endif
        std::unique_lock<std::mutex> lock(mutex);
        while (!stop) {
            // unload(): the models' memory is given back at once, not at the next picture.
            if (queue.empty() && resetBackends.exchange(false)) {
                backend[0].reset();
                backend[1].reset();
            }
            if (queue.empty()) {
                done.notify_all();
                wake.wait(lock);
                continue;
            }
            // Renders that wait come first, then the newest viewer picture.
            auto next = std::find_if(
                queue.begin(), queue.end(), [](const auto& j) { return j->waiters > 0; });
            if (next == queue.end())
                next = std::prev(queue.end());
            running = *next;
            queue.erase(next);
            abort = false;
            tilesDone = tilesTotal = 0;
            const Job& job = *running;
            const BackendFactory make = factory;
            const int customTile = tile, customOverlap = overlap;
            lock.unlock();
            QString why;
            const QImage result = compute(job, make, customTile, customOverlap, &why);
            if (!result.isNull())
                store(job.id, result);
            lock.lock();
            if (!result.isNull()) {
                remember(memoryKey(job.id, job.request),
                    sharpened(result, job.request.sharpness));
            } else if (!abort) {
                failed.insert(job.id);
                error[int(job.request.model)] = why;
            }
            running.reset();
            done.notify_all();
            lock.unlock();
            emit owner->frameComputed();
            lock.lock();
        }
        done.notify_all();
    }

    QImage compute(const Job& job, const BackendFactory& make, int customTile, int customOverlap,
        QString* why)
    {
        if (resetBackends.exchange(false)) {
            backend[0].reset();
            backend[1].reset();
        }
        const FrameModel model = job.request.model;
        auto& session = backend[int(model)];
        if (!session) {
            const QString path = matting::modelPath(frameModel(model));
            session = make ? make(model, path, why) : createOnnxBackend(model, path, why);
            if (!session)
                return {};
        }
        const bool warp = model == FrameModel::SpeedWarp;
        // Motion crosses tile borders, so Speed Warp takes big tiles with wide overlaps.
        const int edge = customTile > 0 ? customTile : warp ? 1024 : 192;
        const int share = customTile > 0 ? customOverlap : warp ? 128 : 16;
        auto step = [this](int i, int total) {
            std::lock_guard<std::mutex> guard(mutex);
            tilesDone = i;
            tilesTotal = total;
            return !abort && !stop;
        };
        auto run = [&](const QRect& r) {
            ++runCount;
            return warp ? session->interpolate(
                              job.first.copy(r), job.second.copy(r), job.request.t)
                        : session->upscale(job.first.copy(r));
        };
        QImage out = runTiled(job.first.size(), edge, share, warp ? 1 : kModelScale, run, step);
        if (out.isNull()) {
            if (!abort) {
                session.reset();
                *why = QCoreApplication::translate(
                    "kk::aiframes", "The AI model could not make the picture.");
            }
            return {};
        }
        if (warp) {
            // Alpha is not the model's business: it changes evenly from frame to frame.
            QImage alpha = job.first.copy();
            for (int y = 0; y < alpha.height(); ++y) {
                auto* a = reinterpret_cast<quint16*>(alpha.scanLine(y));
                const auto* b = reinterpret_cast<const quint16*>(job.second.constScanLine(y));
                for (int x = 0; x < alpha.width(); ++x) {
                    const float from = a[x * 4 + 3], to = b[x * 4 + 3];
                    a[x * 4 + 3] = quint16(from + (to - from) * job.request.t + 0.5f);
                }
            }
            applyAlpha(out, alpha);
        } else {
            if (out.size() != job.request.outSize && !job.request.outSize.isEmpty())
                out = out.scaled(
                    job.request.outSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                          .convertToFormat(QImage::Format_RGBA64_Premultiplied);
            applyAlpha(out, job.first);
        }
        return out;
    }
};

FrameService& FrameService::instance()
{
    static FrameService* service = [] {
        auto* s = new FrameService;
        if (qApp) {
            QObject::connect(qApp, &QCoreApplication::aboutToQuit, s, [s] {
                std::unique_lock<std::mutex> lock(s->d->mutex);
                s->d->stop = true;
                s->d->abort = true;
                s->d->wake.notify_all();
                lock.unlock();
                if (s->d->thread)
                    s->d->thread->wait();
            });
        }
        return s;
    }();
    return *service;
}

FrameService::FrameService()
    : d(std::make_unique<Impl>())
{
    d->owner = this;
}

FrameService::~FrameService()
{
    {
        std::lock_guard<std::mutex> guard(d->mutex);
        d->stop = true;
        d->abort = true;
        d->wake.notify_all();
        d->done.notify_all();
    }
    if (d->thread)
        d->thread->wait();
}

bool FrameService::available(FrameModel model) const
{
    {
        std::lock_guard<std::mutex> guard(d->mutex);
        if (d->factory)
            return true;
    }
    return matting::runtimeCompiledIn() && matting::isInstalled(frameModel(model));
}

QString FrameService::reason(FrameModel model) const
{
    if (!available(model)) {
        if (!matting::runtimeCompiledIn())
            return tr("This build of Kinoklip has no AI runtime.");
        return tr("The AI model is not installed.");
    }
    std::lock_guard<std::mutex> guard(d->mutex);
    return d->error[int(model)];
}

FramePtr FrameService::frame(const FrameRequest& request, const Inputs& inputs, bool wait,
    const std::atomic<bool>* cancelled)
{
    if (!available(request.model))
        return {};
    const QString id = Impl::idOf(request);
    auto same = [&](const std::shared_ptr<Job>& j) {
        return j && j->id == id && j->request.sharpness == request.sharpness;
    };
    std::unique_lock<std::mutex> lock(d->mutex);
    if (FramePtr hit = d->find(id, request))
        return hit;
    if (d->failed.count(id) && !wait)
        return {};
    d->failed.erase(id); // a render tries again
    std::shared_ptr<Job> job;
    if (same(d->running)) {
        job = d->running;
    } else {
        const auto it = std::find_if(d->queue.begin(), d->queue.end(), same);
        if (it != d->queue.end())
            job = *it;
    }
    if (!job) {
        const auto idle = [](const auto& j) { return j->waiters == 0; };
        if (!wait && size_t(std::count_if(d->queue.begin(), d->queue.end(), idle)) >= kViewerQueue)
            return {};
        lock.unlock();
        job = std::make_shared<Job>();
        job->request = request;
        job->id = id;
        std::tie(job->first, job->second) = inputs();
        if (job->first.isNull()
            || (request.model == FrameModel::SpeedWarp && job->second.size() != job->first.size()))
            return {};
        lock.lock();
        d->queue.push_back(job);
    }
    d->ensureThread();
    d->wake.notify_all();
    if (!wait)
        return {};
    ++job->waiters;
    FramePtr result;
    while (!d->stop) {
        if ((result = d->find(id, request)))
            break;
        const bool pending = d->running == job
            || std::find(d->queue.begin(), d->queue.end(), job) != d->queue.end();
        if (!pending) // failed or cancelled
            break;
        if (cancelled && *cancelled) {
            if (job->waiters == 1) {
                d->queue.erase(std::remove(d->queue.begin(), d->queue.end(), job), d->queue.end());
                if (d->running == job)
                    d->abort = true;
            }
            break;
        }
        d->done.wait_for(lock, std::chrono::milliseconds(100));
    }
    --job->waiters;
    return result;
}

FrameService::Progress FrameService::progress() const
{
    std::lock_guard<std::mutex> guard(d->mutex);
    Progress p;
    p.waiting = int(d->queue.size()) + (d->running ? 1 : 0);
    if (d->running) {
        p.done = d->tilesDone;
        p.total = d->tilesTotal;
    }
    return p;
}

void FrameService::cancel()
{
    std::lock_guard<std::mutex> guard(d->mutex);
    // What a render waits for stays: an export always gets the real picture.
    d->queue.erase(std::remove_if(d->queue.begin(), d->queue.end(),
                       [](const auto& j) { return j->waiters == 0; }),
        d->queue.end());
    if (d->running && d->running->waiters == 0)
        d->abort = true;
    d->done.notify_all();
}

void FrameService::unload()
{
    cancel();
    std::lock_guard<std::mutex> guard(d->mutex);
    d->memory.clear();
    d->order.clear();
    d->memoryBytes = 0;
    d->failed.clear();
    d->error[0].clear();
    d->error[1].clear();
    d->resetBackends = true;
    d->wake.notify_all();
}

qint64 FrameService::cacheBytes() const
{
    std::lock_guard<std::mutex> guard(d->mutex);
    qint64 total = 0;
    for (const QFileInfo& f :
        QDir(d->root()).entryInfoList({QStringLiteral("*.png")}, QDir::Files))
        total += f.size();
    return total;
}

void FrameService::clearCache()
{
    unload();
    std::lock_guard<std::mutex> guard(d->mutex);
    const QDir dir(d->root());
    for (const QString& name : dir.entryList({QStringLiteral("*.png")}, QDir::Files))
        QFile::remove(dir.filePath(name));
}

void FrameService::setCacheRoot(const QString& root)
{
    unload();
    std::lock_guard<std::mutex> guard(d->mutex);
    d->cacheRoot = root;
}

void FrameService::setCacheLimit(qint64 bytes)
{
    std::lock_guard<std::mutex> guard(d->mutex);
    d->limit = bytes;
}

void FrameService::setBackendFactory(BackendFactory factory)
{
    unload();
    std::lock_guard<std::mutex> guard(d->mutex);
    d->factory = std::move(factory);
}

void FrameService::setTileSize(int tile, int overlap)
{
    std::lock_guard<std::mutex> guard(d->mutex);
    d->tile = tile;
    d->overlap = overlap;
}

int FrameService::runs() const
{
    return d->runCount;
}

} // namespace kk::aiframes
