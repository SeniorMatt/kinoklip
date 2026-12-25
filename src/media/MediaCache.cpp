// SPDX-License-Identifier: GPL-3.0-or-later
// MediaCache — thread-pool jobs, memory LRU and disk cache for thumbnails/posters/waveforms.
#include "media/MediaCache.h"

#include "media/RawDevelop.h"

#include "core/MemoryBudget.h"
#include "media/FFmpegUtil.h"
#include "media/MediaLog.h"
#include "media/MediaSource.h"
#include "media/ColorApply.h"
#include "media/VideoDecoder.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>
#include <limits>
#include <cstdlib>
#include <vector>

#ifdef Q_OS_LINUX
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace kk::media {

namespace {

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

/// Memory budgets of the LRU caches, in KiB (QCache cost unit used below).
/// Full size on a machine with 8 GB or more; smaller machines get less (core/MemoryBudget.h).
constexpr int kImageMemoryBudgetKb = 256 * 1024;
constexpr int kWaveformMemoryBudgetKb = 64 * 1024;
constexpr int kMinImageMemoryBudgetKb = 24 * 1024;
constexpr int kMinWaveformMemoryBudgetKb = 8 * 1024;
/// Decoders kept open between thumbnail jobs close after this long without a job: an idle 4K
/// decoder holds its frame pool (tens of MB) for nothing.
constexpr int kIdleDecoderCloseMs = 15000;

/// Thumbnail snapping (see MediaCache::snapThumbnailTimeUs / snapThumbnailHeight).
constexpr int kThumbnailHeightStep = 8;
constexpr int kMinThumbnailHeight = 8;
constexpr int kMaxThumbnailHeight = 2160;
constexpr int kSmallThumbnailMaxHeight = 135;
constexpr int64_t kSmallThumbnailGridUs = 500'000;
constexpr int64_t kLargeThumbnailGridUs = 100'000;

/// Poster frames show the frame at this fraction of the duration (skips black intros).
constexpr int kPosterPositionDivisor = 10;

/// Decoders kept open between thumbnail jobs (sequential thumbnails of one file then decode
/// forward instead of re-opening and seeking). Each costs tens of MB for HD video.
constexpr int kMaxIdleDecodersFull = 4;
/// PreviewDecoding::BySize: pictures up to this many pixels (1920x1200) decode in software.
/// Measured with test_mediaperf filmstripLatency (20 cold 64 px thumbnails): 1080p60 H.264
/// software 0.6 s vs hardware 2.4 s, 2160p30 HEVC software 2.9 s vs hardware 1.3 s.
constexpr int64_t kSoftwarePreviewMaxPixels = int64_t(1920) * 1200;

/// Waveform jobs decode whole files; two in parallel keep the disk and CPU busy enough.
constexpr int kWaveformThreads = 2;

/// JPEG quality of opaque thumbnails on disk (alpha thumbnails are stored as PNG).
constexpr int kThumbnailJpegQuality = 85;

int imageCostKb(const QImage& image)
{
    return int(image.sizeInBytes() / 1024) + 1;
}

/// Loads a disk-cached image stored as either `<base>.jpg` or `<base>.png`.
QImage loadDiskImage(const QString& basePath)
{
    for (const char* suffix : {".jpg", ".png"}) {
        const QString file = basePath + QLatin1String(suffix);
        if (QFileInfo::exists(file)) {
            QImage image(file);
            if (!image.isNull()) {
                return image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            }
        }
    }
    return {};
}

void saveDiskImage(const QString& basePath, const QImage& image, bool hasAlpha)
{
    QDir().mkpath(QFileInfo(basePath).absolutePath());
    QSaveFile file(basePath + QLatin1String(hasAlpha ? ".png" : ".jpg"));
    if (!file.open(QIODevice::WriteOnly)
        || !image.save(&file, hasAlpha ? "PNG" : "JPG", hasAlpha ? -1 : kThumbnailJpegQuality)
        || !file.commit()) {
        qCDebug(lcMedia) << "cannot write thumbnail cache file" << file.fileName();
    }
}

/// Puts the calling thread into (or back out of) the idle scheduling class: it then runs only
/// on cores nothing else wants. QThread::setPriority() does nothing for the normal Linux
/// policy, so the trickle's "lowest priority" would otherwise compete like any other thread.
void setThreadIdle(bool idle)
{
#ifdef Q_OS_LINUX
    sched_param param {};
    sched_setscheduler(pid_t(syscall(SYS_gettid)), idle ? SCHED_IDLE : SCHED_OTHER, &param);
#else
    Q_UNUSED(idle);
#endif
}

} // namespace

// ---- Singleton & lifetime -------------------------------------------------------------------

MediaCache& MediaCache::instance()
{
    static MediaCache* const s_instance = [] {
        QCoreApplication* app = QCoreApplication::instance();
        Q_ASSERT_X(app, "MediaCache::instance", "needs a QCoreApplication");
        auto* cache = new MediaCache;
        if (app) {
            // Live in the main thread even if first used from a worker, so signals are
            // delivered there; owned by the app and shut down before it goes away.
            cache->moveToThread(app->thread());
            cache->setParent(app);
            connect(app, &QCoreApplication::aboutToQuit, cache, &MediaCache::shutdown);
            qAddPostRoutine([] { MediaCache::instance().shutdown(); });
        }
        return cache;
    }();
    return *s_instance;
}

MediaCache::MediaCache(QObject* parent)
    : QObject(parent)
    , m_images(int(membudget::scaledBytes(kImageMemoryBudgetKb, kMinImageMemoryBudgetKb)))
    , m_waveforms(std::numeric_limits<int>::max())
    , m_waveformBudgetKb(int(membudget::scaledBytes(kWaveformMemoryBudgetKb, kMinWaveformMemoryBudgetKb)))
    , m_cacheDirectory(
          QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QLatin1String("/media"))
{
    detail::initFfmpeg();
    m_idleDecoderTimer.setSingleShot(true);
    m_idleDecoderTimer.setInterval(kIdleDecoderCloseMs);
    connect(&m_idleDecoderTimer, &QTimer::timeout, this, &MediaCache::closeIdleDecoders);
    m_imagePool.setMaxThreadCount(std::max(2, QThread::idealThreadCount() / 2));
    m_waveformPool.setMaxThreadCount(kWaveformThreads);
    m_colorPool.setMaxThreadCount(1);
    m_colorPool.setThreadPriority(QThread::LowestPriority);
}

MediaCache::~MediaCache()
{
    shutdown();
}

void MediaCache::shutdown()
{
    m_cancelled = true;
    {
        const QMutexLocker lock(&m_mutex);
        m_deferred.clear();
    }
    m_imagePool.clear();
    m_waveformPool.clear();
    m_colorPool.clear();
    m_imagePool.waitForDone();
    m_waveformPool.waitForDone();
    m_colorPool.waitForDone();
    const std::lock_guard lock(m_decoderMutex);
    m_idleDecoders.clear();
}

// ---- Public getters -------------------------------------------------------------------------

int64_t MediaCache::snapThumbnailTimeUs(int64_t timeUs, int height)
{
    const int64_t grid = snapThumbnailHeight(height) <= kSmallThumbnailMaxHeight
        ? kSmallThumbnailGridUs
        : kLargeThumbnailGridUs;
    return (std::max<int64_t>(timeUs, 0) + grid / 2) / grid * grid;
}

int MediaCache::snapThumbnailHeight(int height)
{
    const int rounded
        = (height + kThumbnailHeightStep - 1) / kThumbnailHeightStep * kThumbnailHeightStep;
    return std::clamp(rounded, kMinThumbnailHeight, kMaxThumbnailHeight);
}

QString MediaCache::decodePathOf(const QString& path)
{
    CameraRaw settings;
    {
        const QMutexLocker lock(&m_mutex);
        settings = m_cameraRaw.value(path);
    }
    return rawThumbnailPath(path, settings);
}

void MediaCache::setCameraRaw(const QHash<QString, CameraRaw>& settings)
{
    QSet<QString> changed;
    {
        const QMutexLocker lock(&m_mutex);
        for (auto it = settings.cbegin(); it != settings.cend(); ++it) {
            if (m_cameraRaw.value(it.key()) != it.value())
                changed.insert(it.key());
        }
        for (auto it = m_cameraRaw.cbegin(); it != m_cameraRaw.cend(); ++it) {
            if (!settings.contains(it.key()))
                changed.insert(it.key());
        }
        m_cameraRaw = settings;
    }
    for (const QString& path : std::as_const(changed)) {
        emit thumbnailReady(path);
        emit posterFrameReady(path);
    }
}

QImage MediaCache::thumbnail(const QString& path, int64_t timeUs, int height)
{
    if (path.isEmpty() || height <= 0) {
        return {};
    }
    ImageRequest request;
    request.kind = ImageKind::Thumbnail;
    request.path = path;
    request.height = snapThumbnailHeight(height);
    request.timeUs = detail::isStillImageSuffix(QFileInfo(path).suffix())
        ? 0
        : snapThumbnailTimeUs(timeUs, height);
    request.decodePath = decodePathOf(path);
    request.key = QStringLiteral("t|%1|%2|%3").arg(request.decodePath).arg(request.height).arg(request.timeUs);
    return requestImage(request);
}

int MediaCache::ladderThumbnailHeight(int height)
{
    int h = 16;
    while (h < height && h < kMaxThumbnailHeight)
        h = (h % 3 == 0) ? h / 3 * 4 : h / 2 * 3; // 16, 24, 32, 48, 64, 96, 128, ...
    return std::min(h, kMaxThumbnailHeight);
}

QImage MediaCache::thumbnailOrNearest(const QString& path, int64_t timeUs, int height)
{
    if (path.isEmpty() || height <= 0)
        return {};
    const int wanted = ladderThumbnailHeight(height);
    QImage exact = thumbnail(path, timeUs, wanted);
    if (!exact.isNull())
        return exact;
    const bool still = detail::isStillImageSuffix(QFileInfo(path).suffix());
    // Candidate heights, closest first (larger before smaller: scaling down looks better).
    std::vector<int> heights;
    for (int h = 16; h <= kSmallThumbnailMaxHeight * 2; h = ladderThumbnailHeight(h + 1))
        heights.push_back(h);
    std::sort(heights.begin(), heights.end(), [wanted](int a, int b) {
        const int da = std::abs(a - wanted) + (a < wanted ? wanted : 0);
        const int db = std::abs(b - wanted) + (b < wanted ? wanted : 0);
        return da < db;
    });
    const QString decodePath = decodePathOf(path);
    auto keyFor = [&](int h, int64_t time) {
        return QStringLiteral("t|%1|%2|%3").arg(decodePath).arg(h).arg(time);
    };
    const QMutexLocker lock(&m_mutex);
    // Same time, any height.
    for (int h : heights) {
        const int64_t t = still ? 0 : snapThumbnailTimeUs(timeUs, h);
        if (const QImage* hit = m_images.object(keyFor(h, t)))
            return *hit;
    }
    // Neighbouring time steps at the wanted height.
    if (!still) {
        const int64_t t0 = snapThumbnailTimeUs(timeUs, wanted);
        const int64_t grid
            = wanted <= kSmallThumbnailMaxHeight ? kSmallThumbnailGridUs : kLargeThumbnailGridUs;
        for (int64_t t : {t0 - grid, t0 + grid}) {
            if (t >= 0) {
                if (const QImage* hit = m_images.object(keyFor(wanted, t)))
                    return *hit;
            }
        }
    }
    return {};
}

QImage MediaCache::frame(const QString& path, int64_t timeUs, int height)
{
    if (path.isEmpty() || height <= 0) {
        return {};
    }
    ImageRequest request;
    request.kind = ImageKind::Frame;
    request.path = path;
    request.height = snapThumbnailHeight(height);
    request.timeUs
        = detail::isStillImageSuffix(QFileInfo(path).suffix()) ? 0 : std::max<int64_t>(timeUs, 0);
    request.decodePath = decodePathOf(path);
    request.key = QStringLiteral("f|%1|%2|%3").arg(request.decodePath).arg(request.height).arg(request.timeUs);
    return requestImage(request);
}

QImage MediaCache::posterFrame(const QString& path, int height)
{
    if (path.isEmpty() || height <= 0) {
        return {};
    }
    ImageRequest request;
    request.kind = ImageKind::Poster;
    request.path = path;
    request.height = snapThumbnailHeight(height);
    request.decodePath = decodePathOf(path);
    request.key = QStringLiteral("p|%1|%2").arg(request.decodePath).arg(request.height);
    return requestImage(request);
}

std::shared_ptr<const WaveformData> MediaCache::waveform(const QString& path)
{
    if (path.isEmpty()) {
        return nullptr;
    }
    QMutexLocker lock(&m_mutex);
    m_waveformUsed.insert(path, nowMs());
    if (const auto* hit = m_waveforms.object(path)) {
        return *hit;
    }
    const QString key = QLatin1String("w|") + path;
    if (m_inFlight.contains(key)) {
        return m_partialWaveforms.value(path); // null until the first part is done
    }
    if (m_cancelled || m_failed.contains(key)) {
        return nullptr;
    }
    m_inFlight.insert(key);
    lock.unlock();
    submit(m_waveformPool, key, [this, path] { runWaveformJob(path); });
    return nullptr;
}

std::shared_ptr<const ColorStripData> MediaCache::colorStrip(const QString& path)
{
    if (path.isEmpty())
        return nullptr;
    QMutexLocker lock(&m_mutex);
    if (const auto* hit = m_colorStrips.object(path))
        return *hit;
    const QString key = QLatin1String("c|") + path;
    if (m_inFlight.contains(key))
        return m_partialColorStrips.value(path);
    if (m_cancelled || m_failed.contains(key))
        return nullptr;
    m_inFlight.insert(key);
    lock.unlock();
    submit(m_colorPool, key, [this, path] { runColorJob(path); });
    return nullptr;
}

QString MediaCache::cacheDirectory() const
{
    const QMutexLocker lock(&m_mutex);
    return m_cacheDirectory;
}

void MediaCache::setCacheDirectory(const QString& directory)
{
    const QMutexLocker lock(&m_mutex);
    m_cacheDirectory = directory;
}

void MediaCache::setColorManagement(
    const cm::ColorManagement& management, const QHash<QString, QString>& inputSpaces)
{
    {
        const QMutexLocker lock(&m_mutex);
        // Unmanaged pictures do not depend on anything else.
        if (management == m_colors && (!management.managed || inputSpaces == m_inputSpaces))
            return;
        const bool visible = management.managed || m_colors.managed;
        m_colors = management;
        m_inputSpaces = inputSpaces;
        if (!visible)
            return;
        ++m_colorRevision;
        m_images.clear();
        m_approximate.clear();
        m_failed.clear();
    }
    emit colorManagementChanged();
}

int MediaCache::colorRevision() const
{
    const QMutexLocker lock(&m_mutex);
    return m_colorRevision;
}

void MediaCache::clearMemoryCache()
{
    {
        const QMutexLocker lock(&m_mutex);
        m_images.clear();
        m_approximate.clear();
        m_waveforms.clear();
        m_waveformUsed.clear();
        m_colorStrips.clear();
        m_failed.clear();
    }
    const std::lock_guard lock(m_decoderMutex);
    m_idleDecoders.clear();
}

void MediaCache::invalidate(const QString& path)
{
    {
        const QMutexLocker lock(&m_mutex);
        const QString thumbPrefix = QStringLiteral("t|%1|").arg(path);
        const QString posterPrefix = QStringLiteral("p|%1|").arg(path);
        const QString framePrefix = QStringLiteral("f|%1|").arg(path);
        const auto isForPath = [&](const QString& key) {
            return key.startsWith(thumbPrefix) || key.startsWith(posterPrefix)
                || key.startsWith(framePrefix) || key == QLatin1String("w|") + path
                || key == QLatin1String("c|") + path;
        };
        const QList<QString> keys = m_images.keys();
        for (const QString& key : keys) {
            if (isForPath(key)) {
                m_images.remove(key);
            }
        }
        m_waveforms.remove(path);
        m_waveformUsed.remove(path);
        m_colorStrips.remove(path);
        const QString trackPrefix = path + QChar(0x1f);
        for (const QString& key : m_waveforms.keys()) {
            if (key.startsWith(trackPrefix))
                m_waveforms.remove(key);
        }
        m_failed.removeIf([&](const QString& key) {
            return isForPath(key) || key.startsWith(QLatin1String("w|") + trackPrefix);
        });
    }
    const std::lock_guard lock(m_decoderMutex);
    m_idleDecoders.remove_if([&](const auto& entry) { return entry.first == path; });
}

// ---- Image jobs -----------------------------------------------------------------------------

QImage MediaCache::requestImage(const ImageRequest& request)
{
    QMutexLocker lock(&m_mutex);
    if (const QImage* hit = m_images.object(request.key)) {
        return *hit;
    }
    if (m_cancelled || m_failed.contains(request.key) || m_inFlight.contains(request.key)) {
        return {};
    }
    m_inFlight.insert(request.key);
    lock.unlock();
    submit(m_imagePool, request.key, [this, request] { runImageJob(request); });
    return {};
}

void MediaCache::submit(QThreadPool& pool, const QString& key, std::function<void()> job)
{
    {
        QMutexLocker lock(&m_mutex);
        if (m_playbackActive) {
            m_deferred.push_back({&pool, key, std::move(job)});
            while (m_deferred.size() > size_t(kMaxDeferredJobs)) {
                m_inFlight.remove(m_deferred.front().key); // scrolled away: ask again if drawn
                m_deferred.pop_front();
            }
            lock.unlock();
            pumpDeferred();
            return;
        }
    }
    // Waiting jobs start newest first: after a fast scroll the pictures on screen do not wait
    // behind those scrolled past. One batch is what was asked for until the event loop ran
    // again (one repaint), and keeps its own order.
    int batch = 0;
    {
        const QMutexLocker lock(&m_mutex);
        if (!m_batchOpen) {
            m_batchOpen = true;
            ++m_batch;
            QMetaObject::invokeMethod(
                this,
                [this] {
                    const QMutexLocker lock(&m_mutex);
                    m_batchOpen = false;
                },
                Qt::QueuedConnection);
        }
        batch = m_batch;
    }
    pool.start(std::move(job), batch);
}

void MediaCache::pumpDeferred()
{
    for (int kind = 0; kind < 2; ++kind) {
        QThreadPool* pool = kind ? &m_waveformPool : &m_imagePool;
        std::function<void()> job;
        {
            const QMutexLocker lock(&m_mutex);
            if (!m_playbackActive || m_trickleRunning[kind] >= m_trickleLimit) {
                continue;
            }
            const auto it = std::find_if(m_deferred.rbegin(), m_deferred.rend(),
                [pool](const Deferred& d) { return d.pool == pool; });
            if (it == m_deferred.rend()) {
                continue;
            }
            job = std::move(it->job);
            m_deferred.erase(std::next(it).base());
            const int now = ++m_trickleRunning[kind];
            int peak = m_tricklePeak[kind];
            while (now > peak && !m_tricklePeak[kind].compare_exchange_weak(peak, now)) { }
        }
        pool->start([this, kind, job = std::move(job)] {
            QThread* thread = QThread::currentThread();
            thread->setPriority(QThread::LowestPriority);
            setThreadIdle(true);
            job();
            setThreadIdle(false);
            thread->setPriority(QThread::NormalPriority);
            {
                const QMutexLocker lock(&m_mutex);
                --m_trickleRunning[kind];
            }
            pumpDeferred();
        });
    }
}

void MediaCache::setPlaybackActive(bool active)
{
    std::deque<Deferred> toStart;
    {
        const QMutexLocker lock(&m_mutex);
        m_playbackActive = active;
        if (!active) {
            toStart.swap(m_deferred);
        }
    }
    // Newest first: those are the tiles the view shows now.
    for (auto it = toStart.rbegin(); it != toStart.rend(); ++it) {
        it->pool->start(std::move(it->job));
    }
    if (!active) {
        dropApproximateImages();
    }
}

void MediaCache::dropApproximateImages()
{
    QSet<QString> paths;
    {
        const QMutexLocker lock(&m_mutex);
        for (auto it = m_approximate.cbegin(); it != m_approximate.cend(); ++it) {
            m_images.remove(it.key());
            paths.insert(it.value());
        }
        m_approximate.clear();
    }
    // The views ask again for what they still draw; those jobs render the exact frame.
    if (!m_cancelled) {
        for (const QString& path : paths) {
            emit thumbnailReady(path);
        }
    }
}

int MediaCache::deferredJobCount() const
{
    const QMutexLocker lock(&m_mutex);
    return int(m_deferred.size());
}

int MediaCache::pendingImageCount() const
{
    const QMutexLocker lock(&m_mutex);
    return int(m_inFlight.size());
}

int MediaCache::idleDecoderCount()
{
    const std::lock_guard lock(m_decoderMutex);
    return int(m_idleDecoders.size());
}

int MediaCache::cachedImageCount()
{
    const QMutexLocker lock(&m_mutex);
    return int(m_images.size());
}

int64_t MediaCache::cachedImageBytes()
{
    const QMutexLocker lock(&m_mutex);
    return int64_t(m_images.totalCost()) * 1024;
}

int64_t MediaCache::cachedWaveformBytes()
{
    const QMutexLocker lock(&m_mutex);
    return int64_t(m_waveforms.totalCost()) * 1024;
}

void MediaCache::runImageJob(const ImageRequest& jobRequest)
{
    ImageRequest request = jobRequest;
    request.approximate = request.kind == ImageKind::Thumbnail && m_playbackActive;
    cm::ColorManagement colors;
    QString inputSpace;
    {
        const QMutexLocker lock(&m_mutex);
        colors = m_colors;
        inputSpace = m_inputSpaces.value(request.path);
        request.colorRevision = m_colorRevision;
    }
    QImage image;
    if (!m_cancelled) {
        // Exact frames are transient previews: memory cache only.
        const QString directory
            = request.kind == ImageKind::Frame ? QString() : diskDirectory(request.decodePath, "thumbs");
        QString basePath;
        if (!directory.isEmpty()) {
            basePath = directory
                + (request.kind == ImageKind::Poster
                        ? QStringLiteral("/poster_%1").arg(request.height)
                        : QStringLiteral("/%1_%2").arg(request.height).arg(request.timeUs / 1000));
            // Converted pictures are kept under a name of their own.
            if (colors.managed)
                basePath += QStringLiteral("_cm_%1_%2_%3_%4")
                                .arg(colors.timeline, colors.output)
                                .arg(int(colors.toneMapping))
                                .arg(inputSpace);
            image = loadDiskImage(basePath);
        }
        if (image.isNull() && !m_cancelled) {
            bool hasAlpha = false;
            image = renderImage(request, &hasAlpha, colors, inputSpace);
            if (!image.isNull() && !basePath.isEmpty() && !request.approximate) {
                saveDiskImage(basePath, image, hasAlpha);
            }
        }
    }
    QMetaObject::invokeMethod(
        this, [this, request, image] { finishImage(request, image); }, Qt::QueuedConnection);
}

QImage MediaCache::renderImage(const ImageRequest& request, bool* hasAlpha,
    const cm::ColorManagement& colors, const QString& inputSpace)
{
    std::unique_ptr<VideoDecoder> decoder = acquireDecoder(request.decodePath, request.approximate);
    if (!decoder) {
        return {};
    }
    const MediaInfo& info = decoder->info();
    int64_t timeUs = request.timeUs;
    if (request.kind == ImageKind::Poster) {
        timeUs = info.isStillImage ? 0 : info.durationUs / kPosterPositionDivisor;
    }
    decoder->setRawColor(colors.managed);
    QImage image = decoder->frameAt(timeUs, QSize(0, request.height),
        request.approximate ? VideoDecoder::Accuracy::NearestKeyframe
                            : VideoDecoder::Accuracy::Exact);
    if (const auto input = cm::inputTransform(
            colors, inputSpace, sourceTag(HdrMapping(decoder->lastImageMapping()))))
        applyColorTransform(*input, image);
    if (const auto output = cm::outputTransform(colors))
        applyColorTransform(*output, image);
    *hasAlpha = info.hasAlpha;
    releaseDecoder(request.decodePath, std::move(decoder));
    return image;
}

void MediaCache::finishImage(const ImageRequest& request, const QImage& image)
{
    {
        const QMutexLocker lock(&m_mutex);
        m_inFlight.remove(request.key);
        if (request.colorRevision != m_colorRevision) {
            // Made with the previous colour settings: not kept; the view asks again.
        } else if (image.isNull()) {
            m_failed.insert(request.key);
            return;
        }
        // A keyframe tile that finished after playback stopped is not kept: the view asks again
        // and gets the exact frame.
        if (request.colorRevision == m_colorRevision
            && (!request.approximate || m_playbackActive)) {
            m_images.insert(request.key, new QImage(image), imageCostKb(image));
            if (request.approximate) {
                m_approximate.insert(request.key, request.path);
            }
        }
    }
    if (m_cancelled) {
        // A job that was already running when shutdown() was called: keep its result, but stay
        // silent — receivers may already be gone and "nothing after shutdown" is the contract.
        return;
    }
    if (request.kind == ImageKind::Poster) {
        emit posterFrameReady(request.path);
    } else if (request.kind == ImageKind::Frame) {
        emit frameReady(request.path);
    } else {
        emit thumbnailReady(request.path);
    }
}

std::unique_ptr<VideoDecoder> MediaCache::acquireDecoder(const QString& path, bool softwareOnly)
{
    {
        const std::lock_guard lock(m_decoderMutex);
        const auto it
            = std::find_if(m_idleDecoders.begin(), m_idleDecoders.end(), [&](const auto& entry) {
                  return entry.first == path
                      && (!softwareOnly || entry.second->activeHwAccel() == HwAccelMode::Off);
              });
        if (it != m_idleDecoders.end()) {
            std::unique_ptr<VideoDecoder> decoder = std::move(it->second);
            m_idleDecoders.erase(it);
            return decoder;
        }
    }
    const PreviewDecoding mode = m_previewDecoding.load();
    auto open = [&path](HwAccelMode hw) -> std::unique_ptr<VideoDecoder> {
        auto decoder = std::make_unique<VideoDecoder>();
        decoder->setThreadCount(1); // parallelism comes from the pool, not from each decoder
        decoder->setHwAccel(hw);
        QString error;
        if (!decoder->open(path, &error)) {
            qCDebug(lcMedia) << "no thumbnail for" << path << ":" << error;
            return nullptr;
        }
        return decoder;
    };
    auto decoder = open(
        mode == PreviewDecoding::Hardware && !softwareOnly ? HwAccelMode::Auto : HwAccelMode::Off);
    // BySize: a software open is cheap (no device), so large pictures are simply reopened on
    // the hardware decoder, where seeking to a 4K HEVC frame is about twice as fast.
    if (decoder && mode == PreviewDecoding::BySize && !softwareOnly
        && int64_t(decoder->info().width) * decoder->info().height > kSoftwarePreviewMaxPixels) {
        if (auto hw = open(HwAccelMode::Auto))
            decoder = std::move(hw);
    }
    return decoder;
}

void MediaCache::setPreviewDecoding(PreviewDecoding mode)
{
    m_previewDecoding = mode;
    // Idle decoders keep the backend they were opened with; drop them so the mode applies.
    const std::lock_guard lock(m_decoderMutex);
    m_idleDecoders.clear();
}

void MediaCache::releaseDecoder(const QString& path, std::unique_ptr<VideoDecoder> decoder)
{
    const std::lock_guard lock(m_decoderMutex);
    if (m_cancelled) {
        return;
    }
    m_idleDecoders.emplace_front(path, std::move(decoder));
    const size_t most = size_t(membudget::scaledCount(kMaxIdleDecodersFull, 1));
    while (m_idleDecoders.size() > most) {
        m_idleDecoders.pop_back();
    }
    // Close them (and give the heap back) once no job has come for a while. Started from
    // the thread that owns the cache: this runs on the job threads.
    QMetaObject::invokeMethod(this, [this] { m_idleDecoderTimer.start(); }, Qt::QueuedConnection);
}

void MediaCache::closeIdleDecoders()
{
    {
        const std::lock_guard lock(m_decoderMutex);
        m_idleDecoders.clear();
    }
    membudget::trimHeap();
}

// ---- Waveform jobs --------------------------------------------------------------------------

void MediaCache::runWaveformJob(const QString& requested)
{
    QString path;
    int audioTrack = -1;
    splitWaveformPath(requested, &path, &audioTrack);
    std::shared_ptr<WaveformData> data;
    if (!m_cancelled) {
        const QString directory = diskDirectory(path, "waveforms");
        const QString name = audioTrack < 0 ? QStringLiteral("waveform.cwwf")
                                            : QStringLiteral("waveform-a%1.cwwf").arg(audioTrack);
        const QString file = directory.isEmpty() ? QString() : directory + QLatin1Char('/') + name;
        if (!file.isEmpty()) {
            data = loadWaveform(file);
        }
        if (!data) {
            QString error;
            const auto onPart = [this, requested](std::shared_ptr<const WaveformData> part) {
                {
                    const QMutexLocker lock(&m_mutex);
                    // A drawn waveform never shrinks: keep the fuller one.
                    const auto old = m_partialWaveforms.value(requested);
                    if (!old || part->size() >= old->size())
                        m_partialWaveforms.insert(requested, std::move(part));
                }
                QMetaObject::invokeMethod(
                    this, [this, requested] { if (!m_cancelled) emit waveformReady(requested); },
                    Qt::QueuedConnection);
            };
            data = computeWaveform(path, &m_cancelled, &error, audioTrack, onPart);
            if (!data) {
                qCDebug(lcMedia) << "no waveform for" << path << ":" << error;
            } else if (!file.isEmpty() && QDir().mkpath(directory)) {
                saveWaveform(*data, file);
            }
        }
    }
    std::shared_ptr<const WaveformData> result = std::move(data);
    QMetaObject::invokeMethod(
        this, [this, requested, result] { finishWaveform(requested, result); },
        Qt::QueuedConnection);
}

void MediaCache::setWaveformBudgetKb(int kb, int keepMs)
{
    const QMutexLocker lock(&m_mutex);
    m_waveformBudgetKb = kb;
    m_waveformKeepMs = keepMs;
    trimWaveforms();
}

void MediaCache::trimWaveforms()
{
    // Waveforms of long clips are 25 MB each: three on the timeline overflowed the old hard
    // budget, every finished one evicted another, and the timeline flickered between clips as
    // each was reloaded in turn. Only waveforms nobody asked for lately are dropped now.
    const qint64 now = nowMs();
    while (m_waveforms.totalCost() > m_waveformBudgetKb) {
        QString oldest;
        qint64 oldestUsed = std::numeric_limits<qint64>::max();
        for (const QString& key : m_waveforms.keys()) {
            const qint64 used = m_waveformUsed.value(key, 0);
            if (used < oldestUsed) {
                oldestUsed = used;
                oldest = key;
            }
        }
        if (oldest.isEmpty() || now - oldestUsed < m_waveformKeepMs)
            break;
        m_waveforms.remove(oldest);
        m_waveformUsed.remove(oldest);
    }
}

void MediaCache::finishWaveform(
    const QString& path, const std::shared_ptr<const WaveformData>& data)
{
    {
        const QMutexLocker lock(&m_mutex);
        const QString key = QLatin1String("w|") + path;
        m_inFlight.remove(key);
        m_partialWaveforms.remove(path);
        if (!data) {
            m_failed.insert(key);
            return;
        }
        // QCache refuses (and deletes) an object dearer than its whole budget, which left a
        // long file without any waveform: keep it, alone if need be.
        m_waveformUsed.insert(path, nowMs());
        m_waveforms.insert(
            path, new std::shared_ptr<const WaveformData>(data), int(data->memoryBytes() / 1024) + 1);
        trimWaveforms();
    }
    if (m_cancelled) {
        return; // finished after shutdown(): cached, but no signal (see finishImage())
    }
    emit waveformReady(path);
}

// ---- Colour strip jobs ----------------------------------------------------------------------

void MediaCache::runColorJob(const QString& path)
{
    std::shared_ptr<const ColorStripData> result;
    if (!m_cancelled) {
        const QString directory = diskDirectory(path, "colors");
        const QString file
            = directory.isEmpty() ? QString() : directory + QLatin1String("/colors.kkcs");
        if (!file.isEmpty())
            result = loadColorStrip(file);
        if (!result) {
            // Playback needs the cores: wait between samples while it runs.
            const auto keepGoing = [this] {
                while (m_playbackActive && !m_cancelled)
                    QThread::msleep(100);
                return !m_cancelled.load();
            };
            const auto onPart = [this, path](std::shared_ptr<const ColorStripData> part) {
                {
                    const QMutexLocker lock(&m_mutex);
                    m_partialColorStrips.insert(path, std::move(part));
                }
                QMetaObject::invokeMethod(
                    this, [this, path] { if (!m_cancelled) emit colorStripReady(path); },
                    Qt::QueuedConnection);
            };
            const auto data = computeColorStrip(path, keepGoing, onPart);
            if (data && !file.isEmpty() && QDir().mkpath(directory))
                saveColorStrip(*data, file);
            result = data;
        }
    }
    QMetaObject::invokeMethod(
        this,
        [this, path, result] {
            {
                const QMutexLocker lock(&m_mutex);
                const QString key = QLatin1String("c|") + path;
                m_inFlight.remove(key);
                m_partialColorStrips.remove(path);
                if (!result) {
                    m_failed.insert(key);
                    return;
                }
                m_colorStrips.insert(path, new std::shared_ptr<const ColorStripData>(result));
            }
            if (!m_cancelled)
                emit colorStripReady(path);
        },
        Qt::QueuedConnection);
}

// ---- Disk layout ----------------------------------------------------------------------------

QString MediaCache::diskDirectory(const QString& path, const char* kind) const
{
    // <cache>/<kind>/<sha1(absolute path, mtime, size)>: a changed file gets a new directory.
    // Embedded media (single-file projects): container, entry, CRC and size instead.
    const QString file = splitRawPath(path);
    const MediaSource source = MediaSource::resolve(file);
    if (!source.exists()) {
        return {};
    }
    const QFileInfo fileInfo(file);
    const QByteArray identity = source.isEmbedded()
        ? (source.identity() + path.mid(file.size())).toUtf8()
        : fileInfo.absoluteFilePath().toUtf8() + path.mid(file.size()).toUtf8() + '\n'
            + QByteArray::number(fileInfo.lastModified().toMSecsSinceEpoch()) + '\n'
            + QByteArray::number(fileInfo.size());
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(identity, QCryptographicHash::Sha1).toHex().left(24));
    return cacheDirectory() + QLatin1Char('/') + QLatin1String(kind) + QLatin1Char('/') + hash;
}

} // namespace kk::media
