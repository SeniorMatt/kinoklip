// SPDX-License-Identifier: GPL-3.0-or-later
// ExportJob — the render/encode/mux loop.
#include "export/ExportJob.h"

#include "core/MemoryGuard.h"
#include "core/TimelineData.h"
#include "export/AudioEncoder.h"
#include "export/EdlExport.h"
#include "export/EncoderCatalog.h"
#include "export/ExportEstimate.h"
#include "export/ExportLog.h"
#include "export/MediaWriter.h"
#include "export/RenderParts.h"
#include "export/SubtitleExport.h"
#include "export/VideoEncoder.h"
#include "render/AudioMixer.h"
#include "render/AudioNormalize.h"
#include "render/Compositor.h"
#include "render/RenderCacheKeys.h"
#include "core/MediaLinks.h"
#include "core/Serialization.h"
#include "render/TruePeakLimiter.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPainter>
#include <QUuid>

#include <cmath>
#include <deque>
#include <future>
#include <vector>

namespace kk {

namespace {
/// Editing / archive codecs: files of hundreds of MB to GB that are edited from disk, not
/// streamed. "faststart" would copy the whole finished file once more just to move the index
/// to the front (about as long as the render itself), so the index stays at the end, which
/// every editor and FFmpeg's own QuickTime muxer default accept.
bool isMasteringCodec(const QString& codec)
{
    return codec == QLatin1String("prores") || codec == QLatin1String("dnxhr")
        || codec == QLatin1String("ffv1");
}
} // namespace

using namespace kk::exporter;

bool ExportJob::gpuYuvAllowed(const QString& backendDescription)
{
    const QString forced = qEnvironmentVariable("KINOKLIP_EXPORT_GPU_YUV");
    if (forced == QLatin1String("0"))
        return false;
    if (forced == QLatin1String("1"))
        return true;
    for (const char* software : {"llvmpipe", "softpipe", "swrast"}) {
        if (backendDescription.contains(QLatin1String(software), Qt::CaseInsensitive))
            return false;
    }
    return true;
}

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::ExportJob", text);
}

/// Audio is mixed in blocks of at most this many 48 kHz sample frames.
constexpr int kMixBlock = 4096;
/// Audio-only jobs advance this many timeline frames per loop iteration.
constexpr int64_t kAudioOnlyStep = 50;
/// Decoder look-ahead: keep this many frames beyond the requested ones prepared, in chunks of
/// kPrepareChunk, assuming kPrepareFrameMs per frame.
constexpr int64_t kPrepareFrames = 60;
constexpr int64_t kPrepareChunk = 40;
constexpr double kPrepareFrameMs = 30.0;
/// Speed is measured over this window.
constexpr double kSpeedWindowSeconds = 1.0;
/// Resumable renders: shortest chunk, and the space beside twice the video that must be free.
constexpr double kChunkSeconds = 2.0;
constexpr int64_t kSpaceMargin = 256LL << 20;

/// Sliding-window speed meter (allocation-free: fixed ring of timestamps).
class SpeedMeter
{
public:
    void start() { m_timer.start(); }
    void add(int64_t framesDone)
    {
        const double now = double(m_timer.nsecsElapsed()) / 1e9;
        m_samples[m_head] = {now, framesDone};
        m_head = (m_head + 1) % kSize;
        m_count = std::min(m_count + 1, kSize);
    }
    [[nodiscard]] double elapsed() const { return double(m_timer.nsecsElapsed()) / 1e9; }
    [[nodiscard]] double fps() const
    {
        if (m_count < 2) {
            return 0.0;
        }
        const Sample& newest = m_samples[(m_head + kSize - 1) % kSize];
        // Oldest sample that is still inside the window (at least one step back).
        int back = 1;
        for (; back < m_count - 1; ++back) {
            const Sample& s = m_samples[(m_head + kSize - 1 - back) % kSize];
            if (newest.seconds - s.seconds >= kSpeedWindowSeconds) {
                break;
            }
        }
        const Sample& oldest = m_samples[(m_head + kSize - 1 - back) % kSize];
        const double dt = newest.seconds - oldest.seconds;
        return dt > 0 ? double(newest.frames - oldest.frames) / dt : 0.0;
    }

private:
    struct Sample
    {
        double seconds = 0;
        int64_t frames = 0;
    };
    static constexpr int kSize = 256;
    Sample m_samples[kSize];
    int m_head = 0;
    int m_count = 0;
    QElapsedTimer m_timer;
};

/// Files of an image sequence pattern for frame numbers [0, count).
QStringList sequenceFiles(const QString& pattern, int64_t count)
{
    QStringList files;
    const QByteArray format = pattern.toUtf8();
    for (int64_t i = 0; i < count; ++i) {
        files << QString::asprintf(format.constData(), int(i));
    }
    return files;
}

void removeFiles(const QStringList& files)
{
    for (const QString& file : files) {
        QFile::remove(file);
    }
}

/// Premultiplied ARGB → opaque RGB32 over black (premultiplied colour = colour over black).
QImage overBlack(const QImage& image)
{
    QImage out(image.size(), QImage::Format_RGB32);
    out.fill(Qt::black);
    QPainter painter(&out);
    painter.drawImage(0, 0, image);
    return out;
}

/// @p picture in the middle of a black image of @p size pixels (bars above and below or beside it).
QImage withBars(const QImage& picture, QSize size)
{
    QImage out(size, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::black);
    QPainter painter(&out);
    painter.setCompositionMode(QPainter::CompositionMode_Source); // keeps its transparency
    painter.drawImage(
        (size.width() - picture.width()) / 2, (size.height() - picture.height()) / 2, picture);
    return out;
}

/// Generous guess of the video stream's size in bytes (the disk check of resumable renders).
int64_t videoBytes(const ExportSettings& s, QSize size, double fps, int64_t frames)
{
    const double seconds = double(frames) / std::max(1.0, fps);
    if (s.video.rateControl == RateControl::Bitrate)
        return int64_t(double(s.video.bitrateKbps) * 1000.0 / 8.0 * seconds * 1.2);
    const double bitsPerPixel = 0.25 * std::pow(2.0, (23 - s.video.quality) / 6.0);
    return int64_t(double(size.width()) * size.height() * fps * seconds * bitsPerPixel / 8.0);
}

} // namespace

bool ExportJob::canResume(const ExportSettings& s)
{
    // Two passes and parameters of the user's own can change how the encoder cuts its stream.
    if (s.video.usesTwoPasses() || (s.video.usesTuning() && !s.video.tuning.extra.isEmpty()))
        return false;
    return s.kind() == OutputKind::Movie && s.hasVideo() && !s.individualClips
        && (s.video.codec == QLatin1String("h264") || s.video.codec == QLatin1String("hevc"));
}

std::vector<QByteArray> ExportJob::frameKeys(const ExportSettings& s, const TimelineData& tl,
    const MediaPathMap& media, const ProxyMap* proxies)
{
    // What the renderer reads: the file (or its proxy), identified by size and time.
    MediaKeyMap mediaKeys;
    for (auto it = media.begin(); it != media.end(); ++it) {
        QString path = it.value();
        if (proxies && proxies->contains(it.key()))
            path = proxies->value(it.key()).path;
        const SourceFingerprint f = SourceFingerprint::of(path);
        mediaKeys.insert(it.key(),
            path.toUtf8() + ':' + QByteArray::number(f.size) + ':' + QByteArray::number(f.mtimeMs));
    }
    CacheKeyOptions options;
    options.format = QStringLiteral("export");
    options.chunkFrames = 1;
    options.lengthFreeClips = true;
    const std::vector<CacheChunk> chunks = renderCacheChunks(tl, mediaKeys, options);

    // Burnt-in captions are part of the picture but not of the render cache's keys.
    std::vector<std::pair<const ClipData*, QByteArray>> captions;
    if (s.burnsInSubtitles()) {
        for (const TrackData& track : tl.subtitleTracks) {
            if (!track.enabled)
                continue;
            const QByteArray style
                = QJsonDocument(serialization::paramSetToJson(track.subtitleStyle))
                      .toJson(QJsonDocument::Compact);
            for (const ClipData& clip : track.clips) {
                captions.emplace_back(&clip,
                    style
                        + QJsonDocument(serialization::clipToJson(clip))
                              .toJson(QJsonDocument::Compact));
            }
        }
    }

    const auto [first, end] = s.frameRange(tl);
    std::vector<QByteArray> keys;
    keys.reserve(size_t(std::max<int64_t>(0, end - first)));
    for (int64_t f = first; f < end; ++f) {
        QByteArray key = f >= 0 && f < int64_t(chunks.size()) ? chunks[size_t(f)].key
                                                             : QByteArray(40, '0');
        QByteArray extra;
        for (const auto& [clip, bytes] : captions) {
            if (f >= clip->start && f < clip->end())
                extra += bytes;
        }
        if (!extra.isEmpty())
            key = QCryptographicHash::hash(key + extra, QCryptographicHash::Sha1).toHex();
        keys.push_back(key);
    }
    return keys;
}

int64_t ExportJob::firstChange(
    const std::vector<QByteArray>& before, const std::vector<QByteArray>& after)
{
    const size_t common = std::min(before.size(), after.size());
    for (size_t i = 0; i < common; ++i) {
        if (before[i] != after[i])
            return int64_t(i);
    }
    return before.size() == after.size() ? -1 : int64_t(common);
}

QString ExportJob::resumeBlocker(
    const ExportSettings& s, const TimelineData& before, const TimelineData& after)
{
    if (s.outputSize(before) != s.outputSize(after) || s.pictureSize(before) != s.pictureSize(after))
        return tr("The picture size changed. Render the job from the start.");
    if (before.fps.num != after.fps.num || before.fps.den != after.fps.den)
        return tr("The frame rate changed. Render the job from the start.");
    if (s.frameRange(before).first != s.frameRange(after).first)
        return tr("The start of the render range changed. Render the job from the start.");
    return {};
}

void ExportJob::setPaused(bool paused)
{
    {
        const std::lock_guard lock(m_pauseMutex);
        m_paused.store(paused);
    }
    m_pauseChanged.notify_all();
}

void ExportJob::cancel()
{
    {
        const std::lock_guard lock(m_pauseMutex);
        m_cancel.store(true, std::memory_order_relaxed);
    }
    m_pauseChanged.notify_all();
}

void ExportJob::waitWhilePaused(ExportProgress& state, const ProgressCallback& progress)
{
    if (!m_paused.load())
        return;
    state.paused = true;
    state.fps = 0;
    state.etaSeconds = -1;
    if (progress)
        progress(state);
    {
        std::unique_lock lock(m_pauseMutex);
        m_pauseChanged.wait(lock, [this] { return !m_paused.load() || isCancelled(); });
    }
    state.paused = false;
    if (progress && !isCancelled())
        progress(state);
}

ExportJob::ExportJob(ExportSettings settings, std::shared_ptr<const TimelineData> timeline,
    std::shared_ptr<const MediaPathMap> media)
    : m_settings(std::move(settings))
    , m_timeline(std::move(timeline))
    , m_media(std::move(media))
{
    // Colour managed: the project's output color space decides the file's colours, not the
    // Deliver page's color space tag and gamma (which would convert the picture again).
    if (outputSpace()) {
        m_settings.video.colorSpace = ColorSpaceTag::Rec709;
        m_settings.video.gamma = GammaTag::Rec709;
    }
}

const cm::ColorSpace* ExportJob::outputSpace() const
{
    if (!m_timeline || !m_settings.colorTags || !m_timeline->colorManagement.managed)
        return nullptr;
    const cm::ColorSpace* space = cm::colorSpace(m_timeline->colorManagement.output);
    return space ? space : cm::colorSpace(QStringLiteral("rec709"));
}

ExportJob::~ExportJob() = default;

ExportResult ExportJob::run(const ProgressCallback& progress)
{
    ExportResult result;
    QString error;
    if (!m_timeline) {
        result.error = tr("No timeline to render.");
        return result;
    }
    if (!m_settings.validate(&error)) {
        result.error = error;
        return result;
    }
    if (m_settings.hasVideo() && !m_compositor) {
        result.error = tr("No renderer available.");
        return result;
    }
    const QFileInfo out(m_settings.outputPath);
    if (!QDir().mkpath(out.absolutePath())) {
        result.error = tr("Cannot create the folder %1.").arg(out.absolutePath());
        return result;
    }
    // Advanced encoder settings the encoder refuses stop here, before anything is written.
    if (m_settings.hasVideo() && m_settings.video.usesTuning()) {
        error = exporter::checkEncoderTuning(
            m_settings.video, m_settings.outputSize(*m_timeline), m_timeline->fps);
        if (!error.isEmpty()) {
            result.error = error;
            return result;
        }
    }
    QElapsedTimer timer;
    timer.start();
    memguard::markRenderStart(m_settings.outputPath);
    m_requested = m_settings.toJson();
    m_noParts = false;
    m_restartNote.clear();
    // Runs the render; once more when the kept video cannot be continued.
    const auto streams = [&] {
        m_partsBroken = false;
        ExportResult r = runStreams(progress);
        while (m_partsBroken && !isCancelled()) {
            m_partsBroken = false;
            r = runStreams(progress);
        }
        return r;
    };
    result = m_settings.kind() == OutputKind::Still ? runStill() : streams();
    // A hardware encoder that opened but then failed (a driver fault, out of surfaces): once more
    // with the software encoder, so the render does not simply fail.
    if (!result.ok && !result.cancelled && result.videoEncodeFailed
        && result.videoBackend != EncoderBackend::Software && !isCancelled()) {
        const QString failedEncoder = result.videoEncoder;
        const QString why = result.error;
        qCWarning(lcExport).noquote() << "hardware encoder" << failedEncoder << "failed:" << why
                                      << "- rendering again with the software encoder";
        EncoderCatalog::markFailed(failedEncoder, why);
        RenderParts::discard(result.partsFolder, result.partsToken); // the new encoder starts over
        const EncoderBackend wanted = m_settings.video.encoder;
        m_settings.video.encoder = EncoderBackend::Software;
        result = streams();
        m_settings.video.encoder = wanted;
        if (result.ok) {
            result.fallbackNote
                = tr("The hardware encoder %1 failed (%2). The render was done again "
                     "with the software encoder %3.")
                      .arg(failedEncoder, why, result.videoEncoder);
        }
    }
    memguard::markRenderEnd();
    result.seconds = double(timer.nsecsElapsed()) / 1e9;
    if (result.ok) {
        qCInfo(lcExport).noquote() << summaryLine(result, m_settings.kind());
    } else if (!result.cancelled) {
        qCWarning(lcExport).noquote() << "render failed:" << result.error;
    }
    return result;
}

QString ExportJob::summaryLine(const ExportResult& result, OutputKind kind)
{
    QString what = result.videoEncoder;
    if (what.isEmpty())
        what = kind == OutputKind::Audio ? QStringLiteral("audio only")
            : kind == OutputKind::Still  ? QStringLiteral("picture")
                                         : QStringLiteral("no encoder");
    return QStringLiteral("rendered %1 frames to %2 in %3 s (%4 fps, %5)")
        .arg(QString::number(result.frames), result.outputPath,
            QString::number(result.seconds, 'f', 2), QString::number(result.averageFps(), 'f', 1),
            what);
}

ExportResult ExportJob::runStill()
{
    ExportResult result;
    result.outputPath = m_settings.outputPath;
    const auto [first, end] = m_settings.frameRange(*m_timeline);
    Q_UNUSED(end);
    const QSize size = m_settings.outputSize(*m_timeline);
    const QSize pictureSize = m_settings.pictureSize(*m_timeline);
    RenderRequest request {m_timeline, m_media, first, pictureSize, Quality::Full, OutputImage};
    request.exportDecode = true;
    request.subtitles = m_settings.burnsInSubtitles();
    request.proxies = m_proxies;
    request.waitForAi = true;
    const RenderedFramePtr frame = m_compositor->renderAsync(std::move(request)).get();
    if (!frame || !frame->ok || frame->image.isNull()) {
        result.error = tr("Rendering frame %1 failed.").arg(first);
        return result;
    }
    const bool jpeg = m_settings.video.codec == QLatin1String("mjpeg");
    QImage image = (jpeg || !m_settings.keepsAlpha()) ? overBlack(frame->image) : frame->image;
    if (pictureSize != size)
        image = withBars(image, size);
    // JPEG quality: map the qscale-like setting (2 best .. 31 worst) onto Qt's 100..0.
    const int quality = jpeg ? std::clamp(100 - (m_settings.video.quality - 2) * 3, 1, 100) : -1;
    if (!image.save(m_settings.outputPath, jpeg ? "JPEG" : "PNG", quality)) {
        result.error = tr("Cannot write %1.").arg(m_settings.outputPath);
        QFile::remove(m_settings.outputPath);
        return result;
    }
    result.ok = true;
    result.frames = 1;
    result.files = {m_settings.outputPath};
    return result;
}

bool ExportJob::analysePass(const QString& statsFile, bool globalHeader,
    const ProgressCallback& progress, QString* error)
{
    const ExportSettings& s = m_settings;
    const TimelineData& tl = *m_timeline;
    const auto [first, end] = s.frameRange(tl);
    const int64_t total = end - first;
    const QSize size = s.outputSize(tl);
    const QSize pictureSize = s.pictureSize(tl);

    VideoEncoderConfig config;
    config.encoderName = s.video.codec == QLatin1String("h264") ? QStringLiteral("libx264")
                                                                : QStringLiteral("libx265");
    config.backend = EncoderBackend::Software;
    config.settings = s.video;
    config.space = outputSpace();
    config.size = size;
    config.fps = tl.fps;
    config.globalHeader = globalHeader;
    config.pass = 1;
    config.statsFile = statsFile;
    VideoEncoder encoder;
    if (!encoder.open(config, error))
        return false;

    const PacketSink discard = [](AVPacket*) { return true; };
    ExportProgress state;
    state.totalFrames = total * 2;
    QElapsedTimer timer;
    timer.start();
    std::deque<std::future<RenderedFramePtr>> inFlight;
    int64_t requested = 0;
    QImage converted;
    for (int64_t done = 0; done < total; ++done) {
        if (isCancelled() || !memguard::waitForMemory([this] { return isCancelled(); },
                [&](bool paused) {
                    state.memoryLow = paused;
                    if (progress)
                        progress(state);
                }))
            return false;
        while (int64_t(inFlight.size()) < kFramesInFlight && requested < total) {
            RenderRequest request {m_timeline, m_media, first + requested, pictureSize,
                Quality::Full, OutputImage};
            request.subtitles = s.burnsInSubtitles();
            request.proxies = m_proxies;
            request.waitForAi = true;
            request.exportDecode = true;
            inFlight.push_back(m_compositor->renderAsync(std::move(request)));
            ++requested;
        }
        const RenderedFramePtr frame = inFlight.front().get();
        inFlight.pop_front();
        if (!frame || !frame->ok || frame->image.isNull()) {
            *error = tr("Rendering frame %1 failed.").arg(first + done);
            return false;
        }
        const QImage* image = &frame->image;
        if (pictureSize != size) {
            converted = withBars(frame->image, size);
            image = &converted;
        } else if (image->format() != QImage::Format_ARGB32_Premultiplied
            || image->size() != size) {
            converted = frame->image.convertToFormat(QImage::Format_ARGB32_Premultiplied)
                            .scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            image = &converted;
        }
        if (!encoder.encode(*image, done, discard, error)) {
            *error = tr("Video encoding failed: %1").arg(*error);
            return false;
        }
        if (progress) {
            state.framesDone = done + 1;
            state.elapsedSeconds = double(timer.nsecsElapsed()) / 1e9;
            state.fps = double(done + 1) / std::max(state.elapsedSeconds, 1e-3);
            state.etaSeconds = double(state.totalFrames - state.framesDone) / state.fps;
            progress(state);
        }
    }
    if (!encoder.flush(discard, error)) {
        *error = tr("Video encoding failed: %1").arg(*error);
        return false;
    }
    return true;
}

ExportResult ExportJob::runStreams(const ProgressCallback& progress)
{
    ExportResult result;
    const ExportSettings& s = m_settings;
    const TimelineData& tl = *m_timeline;
    const ContainerInfo* container = s.containerInfo();
    const auto [first, end] = s.frameRange(tl);
    const int64_t total = end - first;
    if (total <= 0) {
        result.error = tr("Nothing to render: the render range is empty.");
        return result;
    }
    const bool sequence = s.kind() == OutputKind::ImageSequence;
    result.outputPath = sequence ? sequencePattern(s.outputPath) : s.outputPath;
    const QSize size = s.outputSize(tl);

    // Normalize audio to (spec 134): measure the whole mix of the range first, then one gain
    // (and a limiter only if the true peak ceiling needs it) is applied to every block.
    double normalizeGain = 1.0;
    bool normalizeLimit = false;
    double limitCeilingDb = -1.0;
    if (s.hasAudio() && s.audio.normalize) {
        const double ceiling = s.audio.normalizeTarget.truePeakDb();
        // Mono and 7.1 files are measured as they are written; 5.1 on its stereo downmix.
        const int fileChannels = s.audio.effectiveChannels(tl.mixer.format);
        const audionorm::NormalizePlan plan = audionorm::planNormalize(tl, m_media, first, end,
            s.audio.normalizeTarget.lufs(), std::max(ceiling, kLimiterMinCeilingDb), &m_cancel, {},
            fileChannels == 6 ? 2 : fileChannels);
        if (isCancelled()) {
            result.cancelled = true;
            result.error = tr("Cancelled.");
            return result;
        }
        if (plan.valid) {
            normalizeGain = AudioMixer::dbToGain(plan.gainDb);
            result.audioMeasuredLufs = plan.measuredLufs;
            result.audioGainDb = plan.gainDb;
            result.audioResultLufs = plan.resultLufs;
            normalizeLimit = plan.limited;
            limitCeilingDb = plan.limiterCeilingDb;
            result.audioLimited = plan.limited;
            result.audioTargetMissed = !plan.reached;
            result.audioHeavyLimiting = plan.limited && plan.heavyLimiting;
            const double target = s.audio.normalizeTarget.lufs();
            if (!plan.reached) {
                result.audioNotice
                    = tr("Normalize audio: the target of %1 LUFS cannot be reached under the "
                         "%2 dBTP ceiling; the mix reaches %3 LUFS.")
                          .arg(target, 0, 'f', 1)
                          .arg(ceiling, 0, 'f', 1)
                          .arg(plan.resultLufs, 0, 'f', 1);
            } else if (result.audioHeavyLimiting) {
                result.audioNotice
                    = tr("Normalize audio: reaching %1 LUFS needs heavy limiting (up to %2 dB "
                         "off the peaks).")
                          .arg(target, 0, 'f', 1)
                          .arg(plan.maxReductionDb, 0, 'f', 1);
            }
            if (!result.audioNotice.isEmpty())
                qWarning().noquote() << result.audioNotice;
        }
    }

    MediaWriter writer;
    QString error;
    if (!writer.open(container->muxer, result.outputPath, &error)) {
        result.error = error;
        return result;
    }

    // ---- Resumable render (spec 338): the video goes into chunks next to the output ----
    RenderParts parts;
    PartsManifest stored;
    PartsManifest manifest;
    bool chunked = m_resumable && !m_noParts && canResume(s);
    if (chunked) {
        const int64_t need = 2 * videoBytes(s, size, tl.fps.toDouble(), total) + kSpaceMargin;
        const int64_t free = m_freeSpace ? m_freeSpace(result.outputPath)
                                         : RenderParts::freeBytes(result.outputPath);
        if (free >= 0 && free < need) {
            qCInfo(lcExport) << "not enough space to keep the video in chunks:" << free << need;
            chunked = false;
        } else {
            chunked = parts.open(result.outputPath);
        }
    }
    if (chunked) {
        manifest.token = QUuid::createUuid().toString(QUuid::WithoutBraces);
        manifest.settings = m_requested;
        manifest.width = size.width();
        manifest.height = size.height();
        manifest.pictureWidth = s.pictureSize(tl).width();
        manifest.pictureHeight = s.pictureSize(tl).height();
        manifest.tbNum = int(tl.fps.den);
        manifest.tbDen = int(tl.fps.num);
        manifest.first = first;
        manifest.proxies = m_proxies && !m_proxies->isEmpty();
        manifest.keys = frameKeys(s, tl, m_media ? *m_media : MediaPathMap {}, m_proxies.get());
        stored = parts.manifest();
        if (stored.token.isEmpty() || stored.settings != manifest.settings
            || stored.width != manifest.width || stored.height != manifest.height
            || stored.pictureWidth != manifest.pictureWidth
            || stored.pictureHeight != manifest.pictureHeight || stored.tbNum != manifest.tbNum
            || stored.tbDen != manifest.tbDen || stored.first != manifest.first
            || stored.proxies != manifest.proxies) {
            stored = {};
            parts.truncate(0);
        } else {
            int64_t keep = m_keepBefore;
            if (keep < 0) {
                const int64_t changed = firstChange(stored.keys, manifest.keys);
                keep = changed < 0 ? total : changed;
            }
            parts.truncate(std::min(keep, total));
            if (parts.chunks().empty())
                stored = {};
        }
    }

    // ---- Two passes (spec 345): the first one only writes the encoder's statistics ----
    QTemporaryDir statsDir;
    const QString statsFile = statsDir.filePath(QStringLiteral("stats.log"));
    const bool twoPasses = s.hasVideo() && s.video.usesTwoPasses();
    double firstPassSeconds = 0;
    if (twoPasses) {
        QElapsedTimer passTimer;
        passTimer.start();
        QString passError = statsDir.isValid() ? QString() : statsDir.errorString();
        const bool passed = passError.isEmpty()
            && analysePass(statsFile, writer.needsGlobalHeader(), progress, &passError);
        if (!passed) {
            writer.abort();
            QFile::remove(result.outputPath);
            result.cancelled = isCancelled();
            result.error = result.cancelled ? tr("Cancelled.") : passError;
            return result;
        }
        firstPassSeconds = double(passTimer.nsecsElapsed()) / 1e9;
    }

    // ---- Video encoder: first candidate that opens at the real size ----
    VideoEncoder video;
    if (s.hasVideo()) {
        // Rec.2020 / PQ / HLG are 10-bit: software encoders only for now (hardware encoders
        // write 8-bit NV12; 10-bit P010 is a later slice of the 1.13 HDR export).
        // The advanced settings are x264's and x265's own.
        const cm::ColorSpace* space = outputSpace();
        const bool tenBit = s.video.wideGamut()
            || (space && cm::isDisplayReferred(space->transfer) && codecCarriesHdr(s.video.codec));
        QList<EncoderChoice> choices = EncoderCatalog::candidates(s.video.codec,
            tenBit || s.video.usesTuning() ? EncoderBackend::Software : s.video.encoder);
        if (choices.isEmpty()) {
            result.error = tr("No encoder for %1 is available.").arg(s.video.codec);
            return result;
        }
        // The kept video goes on with the encoder that made it.
        if (!stored.token.isEmpty()) {
            QList<EncoderChoice> same;
            for (const EncoderChoice& choice : std::as_const(choices)) {
                if (choice.encoderName == stored.encoder)
                    same << choice;
            }
            if (same.isEmpty()) {
                m_restartNote = tr("The encoder of the kept video is not available. Rendered "
                                   "from the start.");
                stored = {};
                parts.truncate(0);
            } else {
                choices = same;
            }
        }
        bool opened = false;
        QStringList failures;
        for (const EncoderChoice& choice : std::as_const(choices)) {
            VideoEncoderConfig config;
            config.encoderName = choice.encoderName;
            config.backend = choice.backend;
            config.settings = s.video;
            config.space = outputSpace();
            config.size = size;
            config.fps = tl.fps;
            if (twoPasses) {
                config.pass = 2;
                config.statsFile = statsFile;
            }
            config.alpha = s.keepsAlpha();
            config.globalHeader = writer.needsGlobalHeader();
            config.closedGop = chunked;
            BufferRefPtr device;
            if (choice.backend == EncoderBackend::Vaapi) {
                device.reset(EncoderCatalog::vaapiDevice(choice.encoderName, &config.lowPower));
                config.hwDevice = device.get();
            }
            if (video.open(config, &error)) {
                result.videoEncoder = choice.encoderName;
                result.videoBackend = choice.backend;
                opened = true;
                break;
            }
            qCWarning(lcExport).noquote()
                << "falling back from" << choice.encoderName << ":" << error;
            failures << error;
        }
        if (!opened) {
            if (!stored.token.isEmpty()) {
                m_restartNote = tr("The encoder of the kept video is not available. Rendered "
                                   "from the start.");
                parts.truncate(0);
                m_partsBroken = true;
            }
            result.error
                = tr("Cannot start the video encoder: %1").arg(failures.join(QStringLiteral("; ")));
            return result;
        }
    }
    int64_t startFrame = 0; // frames taken from the chunks of an earlier run
    QByteArray extradata;
    if (chunked) {
        const AVCodecContext* ctx = video.context();
        extradata = QByteArray(
            reinterpret_cast<const char*>(ctx->extradata), ctx->extradata_size);
        if (!stored.token.isEmpty() && stored.extradata != extradata) {
            // Joining two different streams would give a broken file.
            m_restartNote = tr("The encoder does not continue the kept video exactly. Rendered "
                               "from the start.");
            parts.truncate(0);
        }
        manifest.encoder = result.videoEncoder;
        manifest.extradata = extradata;
        if (!parts.writeManifest(manifest)) {
            parts.discard();
            m_noParts = m_partsBroken = true;
            return result;
        }
        parts.beginWriting(std::llround(tl.fps.toDouble() * kChunkSeconds),
            video.context()->time_base, extradata);
        startFrame = parts.framesStored();
        result.framesReused = startFrame;
        result.partsFolder = parts.folder();
        result.partsToken = manifest.token;
    }
    result.resumeNote = m_restartNote;
    const int videoStream = s.hasVideo() ? writer.addStream(video.context(), &error) : -1;
    // The record timecode of the first rendered frame (a "tmcd" track in QuickTime, a tag in
    // Matroska and others), so the file starts at the timeline's timecode as in Resolve. Not in
    // MP4: "tmcd" is a QuickTime track that ISO MP4 does not define, `-map 0 -c copy` cannot
    // copy it, and FFmpeg 4.x writes a broken timecode packet when remuxing such a file (#28).
    if (videoStream >= 0 && !sequence && container->muxer != QLatin1String("mp4"))
        writer.setStreamMetadata(
            videoStream, "timecode", edl::timecode(first + tl.startTimecode, tl.fps));

    // A 5.1 / 7.1 master bus is rendered as six / eight channels when the codec can carry them;
    // otherwise (MP3, ...) AudioMixer::mix() gives the ITU stereo downmix. Mono is one channel.
    const int exportChannels = s.audio.effectiveChannels(tl.mixer.format);
    // The plan was made on the stereo downmix; a single speaker of a 5.1 file can be louder than
    // that. The limiter does nothing below the ceiling, so it always runs on a normalised 5.1 file.
    if (exportChannels == 6 && s.hasAudio() && s.audio.normalize && normalizeGain != 1.0 && !normalizeLimit) {
        normalizeLimit = true;
        limitCeilingDb = std::max(s.audio.normalizeTarget.truePeakDb(), kLimiterMinCeilingDb);
    }
    AudioEncoder audio;
    int audioStream = -1;
    if (s.hasAudio()) {
        if (!audio.open(s.audio, writer.needsGlobalHeader(), &error, exportChannels)) {
            result.error = tr("Cannot start the audio encoder: %1").arg(error);
            return result;
        }
        audioStream = writer.addStream(audio.context(), &error);
    }
    if ((s.hasVideo() && videoStream < 0) || (s.hasAudio() && audioStream < 0)) {
        result.error = error;
        return result;
    }

    // ---- Subtitles: one embedded stream per enabled subtitle track with captions ----
    const QVector<SubtitleTrackExport> captionTracks = s.subtitles.enabled
        ? collectSubtitleTracks(tl, first, end)
        : QVector<SubtitleTrackExport> {};
    const QString subtitleCodec = s.embeddedSubtitleCodec();
    std::vector<std::unique_ptr<SubtitleEncoder>> subtitleEncoders;
    std::vector<int> subtitleStreams;
    if (!subtitleCodec.isEmpty() && !sequence) {
        for (const SubtitleTrackExport& track : captionTracks) {
            auto encoder = std::make_unique<SubtitleEncoder>();
            if (!encoder->open(subtitleCodec, size.width(), size.height(),
                    writer.needsGlobalHeader(), &error)) {
                result.error = error;
                return result;
            }
            const int stream = writer.addStream(encoder->context(), &error);
            if (stream < 0) {
                result.error = error;
                return result;
            }
            writer.setStreamMetadata(
                stream, "language", containerLanguage(track.language, s.container));
            writer.setStreamMetadata(stream, "title", track.name);
            subtitleStreams.push_back(stream);
            subtitleEncoders.push_back(std::move(encoder));
        }
    }
    bool outputStarted = false;
    // Opens the output and queues the captions. A resumable render does it at the end, so an
    // earlier file of the same name stays until the video is complete.
    auto startOutput = [&]() -> bool {
        outputStarted = true;
        if (!writer.writeHeader(container->faststart && !isMasteringCodec(s.video.codec), 0, &error))
            return false;
        // Captions are tiny: all of them are queued right away; the interleaving writer holds
        // them until the picture and sound reach their time.
        for (size_t i = 0; i < subtitleEncoders.size(); ++i) {
            const int stream = subtitleStreams[i];
            const AVRational tb = subtitleEncoders[i]->context()->time_base;
            for (const SubtitleCue& cue : captionTracks[int(i)].cues) {
                const bool ok = subtitleEncoders[i]->encode(
                    cue, [&](AVPacket* p) { return writer.write(p, stream, tb, &error); }, &error);
                if (!ok) {
                    error = tr("Subtitle encoding failed: %1").arg(error);
                    return false;
                }
            }
        }
        return true;
    };
    if (!chunked && !startOutput()) {
        result.error = error;
        writer.abort();
        QFile::remove(result.outputPath);
        return result;
    }

    // From here on every failure path must delete what was written. Kept chunks stay.
    auto failWith = [&](const QString& message, bool cancelled) {
        writer.abort();
        if (outputStarted) {
            removeFiles(sequence ? sequenceFiles(result.outputPath, total)
                                 : QStringList {result.outputPath});
        }
        result.ok = false;
        result.cancelled = cancelled;
        result.error = cancelled ? tr("Cancelled.") : message;
        if (chunked)
            result.framesKept = parts.framesStored();
        return result;
    };

    QString writeError;
    const AVRational videoTb = s.hasVideo() ? video.context()->time_base : AVRational {1, 1};
    const AVRational audioTb = s.hasAudio() ? audio.context()->time_base : AVRational {1, 1};
    double writeMs = 0;
    const PacketSink videoSink = [&](AVPacket* p) {
        QElapsedTimer wt;
        wt.start();
        const bool ok = chunked ? parts.add(p, &writeError)
                                : writer.write(p, videoStream, videoTb, &writeError);
        writeMs += double(wt.nsecsElapsed()) / 1e6;
        return ok;
    };
    const PacketSink audioSink
        = [&](AVPacket* p) { return writer.write(p, audioStream, audioTb, &writeError); };

    AudioMixer mixer;
    mixer.setMediaPaths(m_media);
    // Normalize audio to: the look-ahead true-peak limiter delays the audio by latency()
    // frames; the first ones are dropped and the last ones come out of silence at the end.
    dsp::TruePeakLimiter limiter(
        normalizeLimit ? limitCeilingDb : 0.0, 2.0, 120.0, 48000.0, exportChannels);
    int limiterSkip = normalizeLimit ? limiter.latency() : 0;
    std::vector<float> mixBuffer(size_t(kMixBlock) * size_t(exportChannels));
    const int64_t audioBase = framesToSamples48k(first, tl.fps);
    int64_t audioDone = 0; ///< 48 kHz sample frames mixed so far (relative to audioBase)
    // Mixes and encodes the audio up to (exclusive) range-relative timeline frame @p frameEnd.
    auto encodeAudioUntil = [&](int64_t frameEnd) {
        const int64_t target = framesToSamples48k(first + frameEnd, tl.fps) - audioBase;
        while (audioDone < target) {
            const int n = int(std::min<int64_t>(kMixBlock, target - audioDone));
            if (exportChannels == 2)
                mixer.mix(tl, audioBase + audioDone, n, mixBuffer.data());
            else
                mixer.mixBus(tl, audioBase + audioDone, n, mixBuffer.data());
            if (normalizeGain != 1.0) {
                for (int i = 0; i < n * exportChannels; ++i)
                    mixBuffer[size_t(i)] *= float(normalizeGain);
            }
            const float* encodeFrom = mixBuffer.data();
            int encodeFrames = n;
            if (normalizeLimit) {
                limiter.process(mixBuffer.data(), mixBuffer.data(), n);
                const int skip = std::min(limiterSkip, n);
                limiterSkip -= skip;
                encodeFrom += size_t(skip) * size_t(exportChannels);
                encodeFrames -= skip;
            }
            if (encodeFrames > 0 && !audio.encode(encodeFrom, encodeFrames, audioSink, &error)) {
                return false;
            }
            audioDone += n;
        }
        return true;
    };

    SpeedMeter meter;
    meter.start();
    // Time left: weighs the frames still to render by what is on them (keys, effects, layers)
    // and follows the recent speed, see export/ExportEstimate.h.
    exportestimate::Estimator estimator(s.hasVideo()
            ? exportestimate::frameCosts(tl, first + startFrame, total - startFrame)
            : std::vector<double>(size_t(total), 1.0));
    ExportProgress state;
    const int64_t passFrames = twoPasses ? total : 0; // already rendered once
    state.totalFrames = total + passFrames;
    state.framesDone = passFrames + startFrame;
    state.resumable = chunked;
    state.note = m_restartNote;
    if (chunked && progress)
        progress(state);
    std::deque<std::future<RenderedFramePtr>> inFlight;
    int64_t requested = startFrame;
    int64_t preparedEnd = startFrame; ///< frames (range-relative) the look-ahead has covered
    int64_t done = startFrame;
    // A stopped resumable render keeps what the encoder still holds, so it goes on from there.
    auto stop = [&] {
        if (chunked && !parts.joinBroken()) {
            if (done > startFrame && !(video.flush(videoSink, &error) && parts.finishWriting(&error)))
                qCWarning(lcExport).noquote() << "could not keep the last frames:" << error;
        }
        return failWith({}, true);
    };
    auto videoFailed = [&] {
        if (chunked && parts.joinBroken()) {
            // The encoder's stream cannot be cut or joined: render again, from the start if this
            // run continued an earlier one, else without chunks.
            qCWarning(lcExport).noquote() << writeError;
            if (startFrame > 0) {
                m_restartNote = tr("The encoder does not continue the kept video exactly. "
                                   "Rendered from the start.");
            } else {
                m_noParts = true;
            }
            parts.discard();
            chunked = false;
            m_partsBroken = true;
            return failWith(writeError, false);
        }
        result.videoEncodeFailed = true;
        return failWith(
            writeError.isEmpty() ? tr("Video encoding failed: %1").arg(error) : writeError, false);
    };
    QImage converted; // reused when the compositor delivers another format
    // The GPU converts the picture to the encoder's YUV format before the readback: no RGBA
    // readback and no colour conversion on the CPU (KINOKLIP_EXPORT_GPU_YUV=0 turns it off).
    // Not with black bars: they are added to the finished picture here.
    const QSize pictureSize = s.pictureSize(tl);
    const YuvFormat gpuYuv = s.hasVideo() && pictureSize == size && m_compositor->isGpu() && gpuYuvAllowed(m_compositor->backendDescription())
        ? video.gpuYuvFormat()
        : YuvFormat::None;
    const bool traceFrames = qEnvironmentVariableIsSet("KINOKLIP_EXPORT_TRACE");
    double audioMs = 0, waitMs = 0, sumRender = 0, sumDecode = 0, sumUpload = 0, sumComposite = 0,
           sumOutput = 0;
    while (done < total) {
        waitWhilePaused(state, progress);
        if (isCancelled()) {
            return stop();
        }
        // Pause while the machine is nearly out of memory instead of being killed by the kernel.
        if (!memguard::waitForMemory([this] { return isCancelled(); },
                [&](bool paused) {
                    state.memoryLow = paused;
                    if (progress)
                        progress(state);
                })) {
            return stop();
        }
        int64_t step = 1;
        if (s.hasVideo()) {
            // Look-ahead: open and position the decoders of the clips that come into view in the
            // next frames on worker threads, so a cut does not stall the whole pipeline while
            // the new file opens and seeks (the playback scheduler does the same).
            while (preparedEnd < total && requested + kPrepareFrames > preparedEnd) {
                RenderRequest request;
                request.timeline = m_timeline;
                request.media = m_media;
                request.proxies = m_proxies;
                request.frame = first + preparedEnd;
                PrepareRange range;
                range.previous = preparedEnd > 0 ? first + preparedEnd - 1 : -1;
                range.first = first + preparedEnd;
                range.end = first + std::min<int64_t>(total, preparedEnd + kPrepareChunk);
                range.frameMs = kPrepareFrameMs;
                range.firstDueMs
                    = double(std::max<int64_t>(0, preparedEnd - requested)) * kPrepareFrameMs;
                request.prepare = range;
                request.exportDecode = true;
                preparedEnd = range.end - first;
                (void)m_compositor->renderAsync(std::move(request));
            }
            while (int64_t(inFlight.size()) < kFramesInFlight && requested < total) {
                RenderRequest request {m_timeline, m_media, first + requested, pictureSize,
                    Quality::Full,
                    gpuYuv != YuvFormat::None ? OutputYuv : OutputImage};
                request.yuv = gpuYuv;
                request.subtitles = s.burnsInSubtitles();
                request.proxies = m_proxies; // nullptr unless "Use proxy media" was chosen
                request.waitForAi = true;
                request.exportDecode = true;
                inFlight.push_back(m_compositor->renderAsync(std::move(request)));
                ++requested;
            }
            QElapsedTimer waitTimer;
            waitTimer.start();
            const RenderedFramePtr frame = inFlight.front().get();
            inFlight.pop_front();
            const double waitedMs = double(waitTimer.nsecsElapsed()) / 1e6;
            waitMs += waitedMs;
            if (frame && traceFrames)
                fprintf(stderr,
                    "TRACE %lld wait %.1f render %.1f decode %.1f upload %.1f comp %.1f out %.1f\n",
                    (long long)done, waitedMs, frame->renderMs, frame->decodeMs, frame->uploadMs,
                    frame->compositeMs, frame->outputMs);
            if (frame) {
                sumRender += frame->renderMs;
                sumDecode += frame->decodeMs;
                sumUpload += frame->uploadMs;
                sumComposite += frame->compositeMs;
                sumOutput += frame->outputMs;
            }
            const bool isYuv = frame && frame->yuv.format != YuvFormat::None;
            if (!frame || !frame->ok || (!isYuv && frame->image.isNull())) {
                return failWith(tr("Rendering frame %1 failed.").arg(first + done), false);
            }
            const QImage* image = &frame->image;
            if (!isYuv && pictureSize != size) {
                converted = withBars(frame->image, size);
                image = &converted;
            } else if (!isYuv
                && (image->format() != QImage::Format_ARGB32_Premultiplied
                    || image->size() != size)) {
                converted = frame->image.convertToFormat(QImage::Format_ARGB32_Premultiplied)
                                .scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                image = &converted;
            }
            if (!(isYuv ? video.encodeYuv(frame->yuv, done, videoSink, &error)
                        : video.encode(*image, done, videoSink, &error))) {
                return videoFailed();
            }
        } else {
            step = std::min(kAudioOnlyStep, total - done);
        }
        QElapsedTimer audioTimer;
        audioTimer.start();
        // Resumable renders mix the sound at the end, from the final timeline.
        const bool audioOk = chunked || !s.hasAudio() || encodeAudioUntil(done + step);
        audioMs += double(audioTimer.nsecsElapsed()) / 1e6;
        if (!audioOk) {
            return failWith(
                writeError.isEmpty() ? tr("Audio encoding failed: %1").arg(error) : writeError,
                false);
        }
        done += step;
        meter.add(done);
        if (progress) {
            state.framesDone = passFrames + done;
            state.elapsedSeconds = firstPassSeconds + meter.elapsed();
            state.fps = meter.fps();
            estimator.update(done - startFrame, meter.elapsed());
            state.etaSeconds = estimator.etaSeconds() >= 0.0
                ? estimator.etaSeconds()
                : (state.fps > 0 ? double(total - done) / state.fps : -1.0);
            progress(state);
        }
    }
    if (s.hasVideo() && done > startFrame && !video.flush(videoSink, &error)) {
        return videoFailed();
    }
    if (chunked) {
        // Join the chunks with the sound.
        if (!parts.finishWriting(&writeError))
            return videoFailed();
        if (parts.framesStored() != total)
            return failWith(tr("Video encoding failed: %1")
                                .arg(QStringLiteral("%1 / %2").arg(parts.framesStored()).arg(total)),
                false);
        if (!startOutput())
            return failWith(error, false);
        const bool joined = parts.forEachPacket(
            [&](AVPacket* p, int64_t index) {
                if (isCancelled())
                    return false;
                if (!writer.write(p, videoStream, videoTb, &writeError))
                    return false;
                return !s.hasAudio() || encodeAudioUntil(index + 1);
            },
            &writeError);
        if (!joined) {
            return failWith(
                writeError.isEmpty() ? tr("Audio encoding failed: %1").arg(error) : writeError,
                isCancelled());
        }
    }
    if (s.hasAudio() && normalizeLimit) {
        // The audio the limiter still holds.
        std::vector<float> tail(size_t(limiter.latency()) * size_t(exportChannels), 0.0f);
        limiter.process(tail.data(), tail.data(), limiter.latency());
        if (!audio.encode(tail.data(), limiter.latency(), audioSink, &error)) {
            return failWith(
                writeError.isEmpty() ? tr("Audio encoding failed: %1").arg(error) : writeError,
                false);
        }
    }
    if (s.hasAudio() && !audio.flush(audioSink, &error)) {
        return failWith(
            writeError.isEmpty() ? tr("Audio encoding failed: %1").arg(error) : writeError, false);
    }
    if (isCancelled()) {
        return failWith({}, true);
    }
    if (!writer.finish(&error)) {
        removeFiles(
            sequence ? sequenceFiles(result.outputPath, total) : QStringList {result.outputPath});
        result.error = error;
        if (chunked)
            result.framesKept = parts.framesStored();
        return result;
    }
    if (chunked) {
        parts.discard();
        result.partsFolder.clear();
        result.partsToken.clear();
    }
    if (s.hasVideo()) {
        qCDebug(lcExport) << "per frame ms: write" << writeMs / double(total) << "audio"
                          << audioMs / double(total) << "wait" << waitMs / double(total) << "render"
                          << sumRender / double(total) << "decode" << sumDecode / double(total)
                          << "upload" << sumUpload / double(total) << "composite"
                          << sumComposite / double(total) << "output" << sumOutput / double(total);
        qCDebug(lcExport) << "pixel conversion" << video.convertMs() / double(total)
                          << "ms/frame, encoder" << video.encodeMs() / double(total) << "ms/frame";
    }
    result.ok = true;
    result.frames = total;
    result.files
        = sequence ? sequenceFiles(result.outputPath, total) : QStringList {result.outputPath};
    // Separate subtitle files next to the render (Resolve: "As a separate file").
    if (s.subtitles.enabled && s.subtitles.mode == SubtitleExportMode::Sidecar
        && !writeSidecars(
            s.outputPath, captionTracks, s.subtitles.sidecarFormat, &result.files, &error)) {
        result.ok = false;
        result.error = error;
    }
    return result;
}

} // namespace kk
