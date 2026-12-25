// SPDX-License-Identifier: GPL-3.0-or-later
// GlRenderer — per-frame orchestration of the GPU compositor.
//
// Per frame:  evaluate tracks → decode visible media in parallel → for each video track
// (V1 first): draw its clip, or its two transition sides into temporaries + transition pass,
// premultiplied-over into an RGBA16F accumulator → copy to an 8-bit output (slot texture
// and/or PBO readback).
//
// Per clip (drawClip):
//   direct path (no active effects): the source (YUV planes / title texture / solid colour) is
//     drawn straight into the target through the full transform with crop + opacity — one pass;
//   layer path (effects, masks): the source is first drawn upright into a "layer" target (layer
//     resolution, optional transparent margin), the effects ping-pong over pooled targets, and
//     the layer is then drawn through the transform with opacity.
#include "core/VideoEffectKeys.h"
#include "render/GlRenderer.h"

#include "core/GradeGroups.h"
#include "core/EditBehaviour.h"

#include "core/CompLinks.h"
#include "core/CompOps.h"
#include "core/OutputBlanking.h"
#include "core/Sizing.h"
#include "media/RawDevelop.h"
#include "plugins/OfxRegistry.h"
#include "plugins/PluginRegistry.h"
#include "core/NodeRegistry.h"
#include "core/ParamKeys.h"
#include "core/Retime.h"
#include "render/BurnInPainter.h"
#include "render/CaptionRenderer.h"
#include "render/CompMediaIn.h"
#include "matting/DepthMap.h"
#include "media/HwAccel.h"
#include "render/GlApi.h"
#include "render/GlInfo.h"
#include "render/GlPluginEffect.h"
#include "render/RenderLog.h"
#include "render/TimeEffects.h"

#include <QElapsedTimer>
#include <QOffscreenSurface>
#include <QOpenGLContext>

#include <QSet>

#include <algorithm>
#include <cmath>
#include <latch>

namespace kk::render {

namespace {

/// The Magic Mask a clip's grade carries (spec 354), 0 without.
quint64 firstMagicMask(const ClipData& clip)
{
    for (const GradeNode& n : clip.grade.nodes)
        if (n.magic.id != 0)
            return n.magic.id;
    return 0;
}


/// Largest texture/target edge we allocate (GL 3.3 guarantees 1024; real GPUs do ≥ 8192).
constexpr int kMaxTargetEdge = 8192;
/// Title textures kept in the cache (each is the text's bounding box, typically < 2 MB).
constexpr int kTitleCacheSize = 24;
/// Default colour of a Solid clip without a colour (solid_color descriptor default).
const QColor kDefaultSolid(0x30, 0x30, 0x34);
/// Worker threads for decoding the clips of one frame in parallel.
constexpr int kDecodeThreads = 4;
/// Deepest nesting rendered (a timeline cannot contain itself, see compound::canNest(); this
/// only guards against damaged data).
constexpr int kMaxNestingDepth = 16;
/// In-between weights closer than this to a source frame show that frame (no interpolation).
constexpr float kMinRetimeWeight = 1.0f / 128.0f;
/// Time one decode-ahead slice may spend on the reverse cache (VideoDecoder::prefetchReverse()).
constexpr int kReverseSliceMs = 10;
/// A nested timeline is composited at the size it occupies in the output, times its zoom up
/// to this factor (sharper when zoomed in, bounded memory).
constexpr double kMaxNestedZoom = 2.0;

/// Quantises a zoom factor for title rasterisation so that animated zooms re-rasterise only at
/// a few steps (the texture is then scaled by at most ~1.5× by the GPU).
double titleRasterZoom(double zoom)
{
    if (zoom <= 1.0)
        return std::max(0.25, std::ceil(zoom * 4.0) / 4.0);
    constexpr double kSteps[] = {1.5, 2.0, 3.0, 4.0};
    for (const double s : kSteps) {
        if (zoom <= s)
            return s;
    }
    return 4.0;
}

/// Zoom factor for sizing a per-frame render target, rounded up to a quarter step and clamped to
/// [1, maxZoom]. Keyframed zooms would otherwise give every frame its own target size, and the
/// target pool (keyed by size) would hold one unused full-size texture per frame.
double targetZoom(double zoom, double maxZoom)
{
    return std::clamp(std::ceil(zoom * 4.0 - 1e-9) / 4.0, 1.0, maxZoom);
}

/// Crop rectangle (normalised content coordinates) of @p clip for a source of @p sourcePx.
QRectF cropRect(const ClipData& clip, int64_t localFrame, QSizeF sourcePx)
{
    const ParamSet& p = clip.transform;
    const double l = std::max(0.0, p.value(keys::CropL, localFrame)) / sourcePx.width();
    const double r = std::max(0.0, p.value(keys::CropR, localFrame)) / sourcePx.width();
    const double t = std::max(0.0, p.value(keys::CropT, localFrame)) / sourcePx.height();
    const double b = std::max(0.0, p.value(keys::CropB, localFrame)) / sourcePx.height();
    return QRectF(QPointF(l, t), QPointF(1.0 - r, 1.0 - b));
}

/// Unit quad → whole target (normalised device coordinates).
const QTransform kFullscreenNdc(2, 0, 0, 2, -1, -1);

/// True if @p tf shows an adjustment clip (alone or as a side of a transition).
bool showsAdjustment(const TrackFrame& tf)
{
    auto adjustment
        = [](const ClipData* c) { return c && c->enabled && c->kind == ClipKind::Adjustment; };
    if (tf.single)
        return adjustment(tf.single);
    return tf.transition
        && (adjustment(tf.transition->outgoing) || adjustment(tf.transition->incoming));
}

/// @p crop (content coordinates) expressed in the coordinates of sub-rectangle @p quad.
QRectF cropInQuad(const QRectF& crop, const QRectF& quad)
{
    return QRectF((crop.left() - quad.left()) / quad.width(),
        (crop.top() - quad.top()) / quad.height(), crop.width() / quad.width(),
        crop.height() / quad.height());
}

} // namespace

/// What a clip draws this frame. Content = the clip's picture at zoom 1 in timeline pixels.
struct GlRenderer::ClipSource
{
    enum class Kind {
        Video,
        Texture,
        Solid
    };
    Kind kind = Kind::Solid;
    QSizeF content; ///< timeline pixels (display orientation)
    QSizeF sourcePx; ///< source pixels covering the content (crop units, native resolution)
    QRectF quad = QRectF(0, 0, 1, 1); ///< part of the content the source covers (content uv)
    /// The texture already has output resolution (adjustment clip source): layers never need
    /// more detail than that.
    bool outputSized = false;
    /// Video: draw VideoFrame::extended, the highlights above 1.0 (spec 368).
    bool extended = false;
    const DecodedClip* video = nullptr;
    PlaneTextures* planes = nullptr;
    GLuint texture = 0;
    float color[4] = {0, 0, 0, 0}; ///< premultiplied
};

GlRenderer::GlRenderer(QOffscreenSurface* surface)
    : m_surface(surface)
{
    // The look-ahead's preparations come on top: they must not hold up a frame's decodes.
    m_decodeThreads.setMaxThreadCount(kDecodeThreads + DecoderPool::kMaxPrepareRunning);
    m_decoders.setPrepareThreads(&m_decodeThreads);
    m_decodeThreads.setObjectName(QStringLiteral("kk.render.decode"));
}

GlRenderer::~GlRenderer()
{
    shutdown();
}

bool GlRenderer::initialize(QString* why)
{
    m_context = std::make_unique<QOpenGLContext>();
    // The surface carries the API chosen at startup (GlApi.h): desktop 3.3 core or ES 3.0.
    m_context->setFormat(contextFormat(m_surface->format()));
    QOpenGLContext* share = QOpenGLContext::globalShareContext();
    if (share)
        m_context->setShareContext(share);
    if (!m_context->create()) {
        *why = QStringLiteral("cannot create an OpenGL context");
        return false;
    }
    if (share && m_context->shareContext() != share)
        qCWarning(lcRender) << "context sharing failed: viewers must use readback images";
    if (!m_context->makeCurrent(m_surface)) {
        *why = QStringLiteral("cannot make the OpenGL context current on the render thread");
        return false;
    }
    const QSurfaceFormat actual = m_context->format();
    const bool es = m_context->isOpenGLES();
    if (es ? actual.majorVersion() < 3 : actual.version() < qMakePair(3, 3)) {
        *why = QStringLiteral("OpenGL %1.%2%3 is too old (needs 3.3 core or ES 3.0)")
                   .arg(actual.majorVersion())
                   .arg(actual.minorVersion())
                   .arg(es ? QStringLiteral(" ES") : QString());
        return false;
    }
    if (!hasRenderableFloat(m_context.get())) {
        *why = QStringLiteral("OpenGL ES without float render targets (EXT_color_buffer_float)");
        return false;
    }
    m_gl = m_context->extraFunctions();
    if (!m_gl) {
        *why = QStringLiteral("OpenGL functions unavailable");
        return false;
    }
    const auto renderer = reinterpret_cast<const char*>(m_gl->glGetString(GL_RENDERER));
    {
        // Kept for Help > Report a Bug (shown to the user, shared only if they choose to).
        auto glString = [this](GLenum name) {
            const auto* s = reinterpret_cast<const char*>(m_gl->glGetString(name));
            return s ? QString::fromLatin1(s) : QString();
        };
        rememberGlDriverInfo({glString(GL_VENDOR), glString(GL_RENDERER), glString(GL_VERSION)});
        media::setRendererIsNvidia(glString(GL_VENDOR).contains(u"NVIDIA", Qt::CaseInsensitive));
    }
    m_description = QStringLiteral("OpenGL%1 %2.%3 (%4)")
                        .arg(es ? QStringLiteral(" ES") : QString())
                        .arg(actual.majorVersion())
                        .arg(actual.minorVersion())
                        .arg(QString::fromLatin1(renderer ? renderer : "unknown"));

    m_kit = std::make_unique<GlKit>(m_gl);
    if (!m_kit->initialize(why) || !m_video.initialize(*m_kit, why)
        || !m_masks.initialize(*m_kit, why) || !m_generators.initialize(*m_kit, why)
        || !m_comp.initialize(*m_kit, why) || !m_grade.initialize(*m_kit, why))
        return false;
    m_output = std::make_unique<GlOutput>(*m_kit);
    setUpZeroCopy();
    {
        QString log;
        m_retimeOk = m_retime.initialize(*m_kit, &log);
        if (!m_retimeOk)
            qCWarning(lcRender).noquote() << "frame interpolation disabled:" << log;
    }

    // Only the fallback is built now; every other transition builds its program the first
    // time it is drawn (transitionFor()), so a start-up does not compile ~100 shaders it may
    // never use.
    if (!transitionFor(QStringLiteral("cross_dissolve"))) {
        *why = QStringLiteral("cross_dissolve shader failed");
        return false;
    }
    m_comp.setShared([this](const QString& id) { return effectFor(id); }, &m_masks, &m_generators);
    m_grade.setEffectLookup([this](const QString& id) { return effectFor(id); });
    m_fallbackTransition = m_transitions.value(QStringLiteral("cross_dissolve")).get();

    // Plane textures live with their decoder; delete them when the pool closes it.
    m_decoders.setCloseHook([this](DecoderPool::Entry& e) {
        if (auto planes = std::static_pointer_cast<PlaneTextures>(e.userData))
            GlVideo::release(*m_kit, *planes);
    });
    // One list per depth, allocated up front: a deeper level must never reallocate the
    // outer vector while a shallower level iterates its list.
    m_trackFrames.resize(size_t(kMaxNestingDepth) + 1);
    m_trackFrames[0].reserve(16);
    m_nested.reserve(4);
    m_generated.reserve(4);
    m_activeEffects.reserve(16);
    m_activeInstances.reserve(16);
    const GLenum error = m_gl->glGetError();
    if (error != GL_NO_ERROR) {
        *why = QStringLiteral("GL error 0x%1 during initialisation").arg(error, 0, 16);
        return false;
    }
    return true;
}

void GlRenderer::setUpZeroCopy()
{
    const QByteArray env = qgetenv("KINOKLIP_ZEROCOPY").trimmed().toLower();
    if (env == "0" || env == "off" || env == "no" || env == "false") {
        qCInfo(lcRender) << "zero-copy decoding (VAAPI -> EGL DMA-BUF): off (KINOKLIP_ZEROCOPY)";
        return;
    }
    QString why;
    if (!m_dmaBuf.probe(m_context.get(), &why)) {
        qCInfo(lcRender).noquote()
            << "zero-copy decoding (VAAPI -> EGL DMA-BUF) unavailable:" << why
            << "- hardware frames are downloaded to system memory";
        return;
    }
    m_zeroCopyGate = std::make_shared<std::atomic<bool>>(true);
    m_decoders.setZeroCopyGate(m_zeroCopyGate);
    m_video.setDmaBufImporter(&m_dmaBuf);
    qCInfo(lcRender) << "zero-copy decoding (VAAPI -> EGL DMA-BUF): ready on the" << m_description
                     << "renderer (used when a VAAPI decoder opens)";
}

void GlRenderer::checkZeroCopy()
{
    if (!m_zeroCopyGate)
        return;
    if (!m_loggedFirstImport && m_video.importedFrames() > 0) {
        m_loggedFirstImport = true;
        qCInfo(lcRender) << "zero-copy decoding: the first DMA-BUF frame was imported by the GPU";
    }
    if (m_zeroCopyGate->load() && !m_dmaBuf.usable()) {
        m_zeroCopyGate->store(false);
        qCWarning(lcRender).noquote()
            << "zero-copy decoding switched off, frames are downloaded from now on:"
            << m_video.lastImportError();
    }
}

GlEffect* GlRenderer::effectFor(const QString& id)
{
    if (const auto it = m_effects.constFind(id); it != m_effects.constEnd())
        return it->get();
    if (m_failedEffects.contains(id))
        return nullptr;
    const GlEffectFactory* factory = findGlEffectFactory(id);
    std::shared_ptr<GlEffect> effect;
    if (factory)
        effect = factory->create();
    else if (isPluginId(id))
        effect = makePluginEffect(id); // a plugin effect: null when its plugin is off or gone
    if (!effect)
        return nullptr;
    QString log;
    if (!effect->initialize(*m_kit, &log)) {
        m_failedEffects.insert(id);
        qCWarning(lcRender).noquote() << "effect" << id << "disabled:" << log;
        return nullptr;
    }
    return m_effects.insert(id, std::move(effect))->get();
}

void GlRenderer::refreshPlugins()
{
    const quint64 generation = plugins::PluginRegistry::instance().generation()
        + (plugins::OfxRegistry::instance().generation() << 32);
    if (generation == m_pluginGeneration)
        return;
    m_pluginGeneration = generation;
    for (auto it = m_effects.begin(); it != m_effects.end();) {
        if (isPluginId(it.key())) {
            it.value()->destroy(*m_kit);
            it = m_effects.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_transitions.begin(); it != m_transitions.end();) {
        if (isPluginId(it.key())) {
            it.value()->destroy(*m_kit);
            it = m_transitions.erase(it);
        } else {
            ++it;
        }
    }
    for (auto* failed : {&m_failedEffects, &m_failedTransitions}) {
        for (auto it = failed->begin(); it != failed->end();)
            it = isPluginId(*it) ? failed->erase(it) : std::next(it);
    }
}

GlTransition* GlRenderer::transitionFor(const QString& id)
{
    if (const auto it = m_transitions.constFind(id); it != m_transitions.constEnd())
        return it->get();
    if (m_failedTransitions.contains(id))
        return nullptr;
    const GlTransitionFactory* factory = findGlTransitionFactory(id);
    std::shared_ptr<GlTransition> transition;
    if (factory)
        transition = factory->create();
    else if (isPluginId(id))
        transition = makePluginTransition(id);
    if (!transition)
        return nullptr; // not a GPU transition (unknown id): the caller falls back
    QString log;
    if (!transition->initialize(*m_kit, &log)) {
        m_failedTransitions.insert(id); // reported once, the fallback draws it from now on
        qCWarning(lcRender).noquote() << "transition" << id << "disabled:" << log;
        return nullptr;
    }
    return m_transitions.insert(id, std::move(transition))->get();
}

ResourceStats GlRenderer::resources() const
{
    ResourceStats s;
    s.decoders = m_decoders.openCount();
    s.titleTextures = int(m_titles.size());
    s.targetBytes = m_kit ? m_kit->targets().bytes() : 0;
    if (m_output) {
        const GlOutput::SlotStats o = m_output->slotStats();
        s.outputSlots = o.allocated;
        s.outputSlotsInUse = o.inUse;
        s.outputSlotBytes = o.bytes;
        s.outputSlotsStolen = o.stolen;
    }
    // Video memory use (GL_NVX_gpu_memory_info: NVIDIA; other drivers do not say, see MemoryReport for DRM fdinfo).
    if (m_context && QOpenGLContext::currentContext() == m_context.get()) {
        constexpr GLenum kNvxAvailable = 0x9049, kNvxCurrentAvailable = 0x904A;
        while (m_gl->glGetError() != GL_NO_ERROR) { }
        GLint total = 0, now = 0;
        if (m_context->hasExtension("GL_NVX_gpu_memory_info")) {
            m_gl->glGetIntegerv(kNvxAvailable, &total);
            m_gl->glGetIntegerv(kNvxCurrentAvailable, &now);
            if (m_gl->glGetError() == GL_NO_ERROR && total > 0) {
                s.gpuTotalMiB = total / 1024;
                s.gpuUsedMiB = (total - now) / 1024;
            }
        }
    }
    return s;
}

void GlRenderer::releaseIdle()
{
    if (!m_context || !m_kit || !m_context->makeCurrent(m_surface))
        return;
    finishPending(false);
    m_decoders.stopPreparing();
    m_decodeThreads.waitForDone();
    m_decoders.clear();
    for (const TitleTexture& t : std::as_const(m_titles))
        m_gl->glDeleteTextures(1, &t.texture);
    m_titles.clear();
    m_comp.releaseCaches(*m_kit);
    m_kit->targets().trimAll();
    m_gl->glFlush();
}

void GlRenderer::shutdown()
{
    if (!m_context)
        return;
    m_decoders.stopPreparing();
    m_decodeThreads.waitForDone();
    if (m_kit && m_context->makeCurrent(m_surface)) {
        if (m_output)
            m_output->destroy();
        m_decoders.clear();
        for (const TitleTexture& t : std::as_const(m_titles))
            m_gl->glDeleteTextures(1, &t.texture);
        m_titles.clear();
        for (auto& e : m_effects)
            e->destroy(*m_kit);
        for (auto& t : m_transitions)
            t->destroy(*m_kit);
        m_retimeTargets.clear();
        m_retime.destroy(*m_kit);
        m_video.destroy(*m_kit);
        m_masks.destroy(*m_kit);
        m_grade.destroy(*m_kit);
        m_outputColors.destroy(*m_kit);
        m_generators.destroy(*m_kit);
        m_comp.destroy(*m_kit);
        m_generated.clear();
        m_kit->destroy();
        m_context->doneCurrent();
    }
    m_effects.clear();
    m_transitions.clear();
    m_output.reset();
    m_comp.dropPictures(); // also when the context could not be made current above
    m_kit.reset();
    m_context.reset();
}

bool GlRenderer::hasPending() const
{
    return m_output && m_output->hasPending();
}

void GlRenderer::finishPending(bool keepNewest)
{
    if (m_output)
        m_output->finishPending(keepNewest);
}

// ---- Decoding ----

namespace {

/// The Mask effects standing next to each other from index @p first (below @p count), the
/// instances' masks in stack order into @p run; returns the index of the last one (issue 48).
template<typename Instances>
size_t collectMaskRun(
    const Instances& instances, size_t first, size_t count, std::vector<const MaskData*>& run)
{
    run.clear();
    size_t last = first;
    for (size_t j = first; j < count && instances[j]->mask; ++j) {
        run.push_back(&*instances[j]->mask);
        last = j;
    }
    return last;
}

/// An OpenFX plugin gets the picture together with its time and may keep what it computed for
/// that time: it must never see a neighbour's picture (scrubbing, GlRenderer::m_hurry).
bool drawsWithOfx(const ClipData& clip)
{
    const QLatin1String prefix(plugins::kOfxIdPrefix);
    for (const EffectInstance& e : clip.effects) {
        if (e.enabled && e.type.startsWith(prefix))
            return true;
    }
    if (clip.composition) {
        for (const CompNode& n : clip.composition->nodes) {
            if (n.type.startsWith(prefix))
                return true;
        }
    }
    return false;
}

/// True if @p clip shows an EXR file (or sequence) through effects or a grade.
bool mayExtendRange(const ClipData& clip, const QString& path)
{
    if (!path.section(QLatin1Char('#'), 0, 0).endsWith(QLatin1String(".exr"), Qt::CaseInsensitive)
        && !media::isRawPath(path))
        return false;
    bool effects = false;
    for (const EffectInstance& e : clip.effects)
        effects = effects || e.enabled;
    return effects || !clip.grade.isEmpty();
}

} // namespace

void GlRenderer::queueDecode(const ClipData* clip, int64_t frame, int64_t nextFrame,
    const TimelineData& tl, const NestedTimelines& nested, const MediaPathMap* media, int depth)
{
    if (!clip || !clip->enabled)
        return;
    queueDecodeAt(clip, frame, nextFrame, tl, nested, media, depth);
    // Time effects (Echo, Strobe) also draw the clip at other frames: decode those too.
    bool timed = false;
    for (const EffectInstance& e : clip->effects)
        timed = timed || (e.enabled && timefx::isTimeEffect(e.type));
    if (!timed)
        return;
    const int64_t local = clip->localFrame(frame);
    const std::vector<int64_t> frames = timefx::clipFrames(*clip, local);
    for (size_t i = 1; i < frames.size(); ++i) {
        const int64_t at = frame + (frames[i] - local);
        queueDecodeAt(clip, at, at + 1, tl, nested, media, depth);
    }
}

void GlRenderer::queueDecodeAt(const ClipData* clip, int64_t frame, int64_t nextFrame,
    const TimelineData& tl, const NestedTimelines& nested, const MediaPathMap* media, int depth)
{
    if (clip->composition) {
        queueCompositionDecodes(clip, frame, nextFrame, tl, nested, media, depth);
        // Its MediaIn reads other frames of the clip (spec 343): this one is not needed.
        if (!compops::isPassThrough(*clip->composition) && ownPictureOnlyTimed(*clip))
            return;
    }
    queueSourceAt(clip, frame, nextFrame, tl, nested, media, depth);
}

void GlRenderer::queueSourceAt(const ClipData* clip, int64_t frame, int64_t nextFrame,
    const TimelineData& tl, const NestedTimelines& nested, const MediaPathMap* media, int depth)
{
    if (clip->kind == ClipKind::Nested) {
        const TimelineData* n = nested.findClip(*clip);
        if (!n || depth >= kMaxNestingDepth)
            return;
        queueTimeline(*n, nestedFrameAt(*clip, frame, tl.fps, n->fps),
            nestedFrameAt(*clip, nextFrame, tl.fps, n->fps), nested, media, depth + 1);
        return;
    }
    if (clip->kind != ClipKind::Media)
        return;
    const int64_t timeUs = clampedSourceTimeUs(*clip, frame, tl.fps);
    if (decoded(clip, timeUs))
        return;
    // A proxy / optimized file stands in for the original's video (same timing, original
    // geometry: ProxyRef::displaySize); export passes no proxies.
    const ProxyRef* proxy = nullptr;
    if (m_proxies) {
        const auto it = m_proxies->constFind(clip->mediaId);
        if (it != m_proxies->constEnd())
            proxy = &it.value();
    }
    // An EXR clip with effects or a grade decodes the original: a proxy has no highlights above
    // 1.0, and the preview would differ from the export (spec 368).
    if (proxy && media && mayExtendRange(*clip, media->value(clip->mediaId)))
        proxy = nullptr;
    // A proxy is made with the default development and read as Rec.709 video: the clip's own
    // settings and colour management need the original.
    if (proxy && media && (m_colors.managed || clip->attributes.cameraRaw.decode == RawDecode::Clip)
        && media::isRawPath(media->value(clip->mediaId)))
        proxy = nullptr;
    QString path = proxy ? proxy->path : media ? media->value(clip->mediaId) : QString();
    if (path.isEmpty())
        return; // unknown media id: the clip is offline and draws nothing
    if (!proxy) // Camera Raw settings travel to the decoder in the path
        path = media::rawRenderPath(
            path, clip->attributes.cameraRaw, m_fastDecode, m_exportDecode);
    DecoderPool::Entry* entry = m_decoders.acquire(path, timeUs);
    if (!entry)
        return;
    DecodedClip d;
    d.clip = clip;
    d.entry = entry;
    d.path = path;
    d.timeUs = timeUs;
    d.nextTimeUs = clampedSourceTimeUs(*clip, nextFrame, tl.fps);
    if (proxy) // decode the proxy, keep the original's geometry (crop units, fit)
        d.displayOverride = proxy->displaySize;
    d.process = m_retimeOk ? retime::effectiveProcess(*clip, tl) : RetimeProcess::Nearest;
    if (d.process != RetimeProcess::Nearest) {
        // The in-between needs the next source frame too: a second decoder positioned one
        // source frame later (both then decode forward, never back and forth).
        const double fps = entry->decoder->info().frameRate.toDouble();
        const int64_t frameUs = fps > 0 ? int64_t(1e6 / fps) : 40000;
        d.entryB = m_decoders.acquire(path, timeUs + frameUs);
        if (!d.entryB)
            d.process = RetimeProcess::Nearest;
    }
    m_decoded.push_back(std::move(d));
}

void GlRenderer::queueTimeline(const TimelineData& tl, int64_t frame, int64_t nextFrame,
    const NestedTimelines& nested, const MediaPathMap* media, int depth)
{
    for (const TrackData& track : tl.videoTracks) {
        if (!track.enabled)
            continue;
        const TrackFrame tf = evaluateTrack(track, frame);
        if (tf.single) {
            queueDecode(tf.single, frame, nextFrame, tl, nested, media, depth);
        } else if (tf.transition) {
            queueDecode(tf.transition->outgoing, frame, nextFrame, tl, nested, media, depth);
            queueDecode(tf.transition->incoming, frame, nextFrame, tl, nested, media, depth);
        }
    }
}

void GlRenderer::decodeQueued()
{
    const int n = int(m_decoded.size());
    if (n == 0)
        return;
    for (DecodedClip& d : m_decoded) {
        d.entry->waitAhead(); // usually already done: it ran while the last frame was drawn
        if (d.entryB)
            d.entryB->waitAhead();
    }
    // Every queued clip has its own decoder (DecoderPool hands out a decoder once per frame),
    // so the decodes are independent: run all but the first on worker threads.
    std::latch done(n - 1);
    for (int i = 1; i < n; ++i) {
        DecodedClip* d = &m_decoded[size_t(i)];
        const bool playback = m_playbackRequest;
        const bool exportAhead = m_waitForAi;
        m_decodeThreads.start([this, d, playback, exportAhead, &done] {
            decodeOne(*d, playback, exportAhead);
            done.count_down();
        });
    }
    decodeOne(m_decoded[0], m_playbackRequest, m_waitForAi);
    done.wait();
}

void GlRenderer::decodeOne(DecodedClip& d, bool playback, bool exportAhead) const
{
    // Playback going backwards may use the reverse decode-ahead helper; an export (waitForAi)
    // needs every frame exact.
    d.entry->decoder->setReverseAhead(playback && d.nextTimeUs < d.timeUs);
    d.entry->decoder->setReverseExact(exportAhead && !playback && d.nextTimeUs < d.timeUs);
    d.nearby = false;
    if (m_hurry && !drawsWithOfx(*d.clip)) {
        bool exact = true;
        d.frame = d.entry->decoder->decodeFrameNear(d.timeUs, m_hurry, &exact);
        d.nearby = !exact;
    } else {
        d.frame = d.entry->decoder->decodeFrame(d.timeUs);
    }
    d.frameB.reset();
    d.weightB = 0.0f;
    if (d.nearby)
        return; // no in-between of a picture that is only shown for a moment
    if (!d.frame || !d.entryB || d.process == RetimeProcess::Nearest)
        return;
    // Where the exact source time falls between this frame and the next one.
    int64_t frameUs = d.frame->durationUs;
    if (frameUs <= 0) {
        const double fps = d.entry->decoder->info().frameRate.toDouble();
        frameUs = fps > 0 ? int64_t(1e6 / fps) : 0;
    }
    if (frameUs <= 0)
        return;
    const float w = float(double(d.timeUs - d.frame->ptsUs) / double(frameUs));
    if (w < kMinRetimeWeight || w > 1.0f - kMinRetimeWeight)
        return;
    auto next = d.entryB->decoder->decodeFrame(d.frame->ptsUs + frameUs);
    if (!next || next == d.frame || next->ptsUs <= d.frame->ptsUs)
        return; // last frame of the media: nothing to interpolate towards
    d.frameB = std::move(next);
    d.weightB = std::clamp(w, 0.0f, 1.0f);
}

void GlRenderer::startDecodeAhead()
{
    // Playback and export ask for frame + 1 next. Decoding it now, on a worker thread, overlaps
    // the decode with this frame's upload/drawing/output and with the time until the next
    // request arrives; the decoder then returns the cached frame. Only for decoders that are
    // moving forward one frame at a time (not for scrubbing, reverse play or stills).
    for (const DecodedClip& d : m_decoded) {
        DecoderPool::Entry* entry = d.entry;
        if (!d.frame || d.nearby || entry->ahead.valid() || entry->previousTimeUs < 0)
            continue;
        const int64_t nextUs = d.nextTimeUs;
        const int64_t step = nextUs - d.timeUs;
        const int64_t lastStep = d.timeUs - entry->previousTimeUs;
        if (step < 0 && lastStep < 0) {
            // Reverse play: the frame is in the decoder's reverse cache; use the time before the
            // next request to decode the stretch below the cache in slices (spec 143).
            if (!m_playbackRequest && !m_waitForAi)
                continue; // a paused step or scrub: no helper
            auto done = std::make_shared<std::promise<void>>();
            entry->ahead = done->get_future();
            media::VideoDecoder* decoder = entry->decoder.get();
            m_decodeThreads.start([decoder, done] {
                decoder->prefetchReverse(kReverseSliceMs);
                done->set_value();
            });
            continue;
        }
        if (step <= 0 || lastStep <= 0 || lastStep > 2 * step + 1)
            continue;
        auto done = std::make_shared<std::promise<void>>();
        entry->ahead = done->get_future();
        media::VideoDecoder* decoder = entry->decoder.get();
        m_decodeThreads.start([decoder, nextUs, done] {
            (void)decoder->decodeFrame(nextUs);
            done->set_value();
        });
    }
}

const GlRenderer::DecodedClip* GlRenderer::decoded(const ClipData* clip, int64_t timeUs) const
{
    for (const DecodedClip& d : m_decoded) {
        if (d.clip == clip && d.timeUs == timeUs)
            return &d;
    }
    return nullptr;
}

// ---- Frame ----

void GlRenderer::render(RenderJob& job)
{
    QElapsedTimer timer;
    timer.start();
    const RenderRequest& rq = job.request;
    m_playbackRequest = rq.realtime; // only the playback scheduler: every other request is exact
    auto invalid = [&job] {
        auto frame = std::make_shared<RenderedFrame>();
        frame->frame = job.request.frame;
        job.promise.set_value(std::move(frame));
    };
    if (!rq.timeline || rq.timeline->width <= 0 || rq.timeline->height <= 0) {
        invalid();
        return;
    }
    refreshPlugins();
    const TimelineData& tl = *rq.timeline;
    const QSize requested = rq.outSize.isEmpty() ? QSize(tl.width, tl.height) : rq.outSize;
    const QSize out = scaledRenderSize(requested, rq.quality);
    if (out.width() > kMaxTargetEdge || out.height() > kMaxTargetEdge) {
        qCWarning(lcRender) << "output size too large:" << out;
        invalid();
        return;
    }

    FrameContext fc;
    fc.timeline = &tl;
    fc.frame = rq.frame;
    fc.outSize = out;
    fc.sx = double(out.width()) / tl.width;
    fc.sy = double(out.height()) / tl.height;

    fc.nested = &tl.nested;
    fc.subtitles = rq.subtitles;
    fc.burnIn = rq.burnIn;
    fc.grades = !rq.bypassGrades;
    fc.dynamicZoom = rq.dynamicZoom;

    // 1 + 2. Decode every visible media clip, including the clips inside visible nested
    //        timelines (in parallel when there are several).
    m_decoders.beginFrame();
    m_decoded.clear();
    m_nested.clear();
    m_compClips.clear();
    m_proxies = rq.proxies.get();
    m_media = job.media.get();
    m_waitForAi = rq.waitForAi;
    m_exportDecode = rq.exportDecode;
    m_aiCancelled = rq.cancelled;
    m_fastDecode = rq.realtime || rq.nearAfterMs > 0;
    m_decoders.setCatchUp(rq.catchUp);
    m_colors = tl.colorManagement;
    m_mediaSpaces = tl.mediaColorSpaces;
    m_decoders.setRawColor(m_colors.managed);
    m_hurry = {};
    if (rq.nearAfterMs > 0 || rq.hurry) {
        QElapsedTimer since;
        since.start();
        m_hurry = [since, limit = rq.nearAfterMs, hurry = rq.hurry] {
            const qint64 ms = since.elapsed();
            return (limit > 0 && ms >= limit)
                || (hurry && ms >= RenderRequest::kMinNearMs && hurry->load(std::memory_order_relaxed));
        };
    }
    // Compositing page viewer: one node of one clip's composition instead of the timeline.
    const ClipData* compClipOwner = nullptr;
    std::optional<ClipData> defaultOwner;
    std::optional<TransitionSpan> viewSpan; // set: the node belongs to a transition's graph
    int ownerTrack = -1;
    if (rq.compositionNode) {
        for (const TrackData& track : tl.videoTracks) {
            const int i = track.indexOfClip(rq.compositionNode->clipId);
            if (i >= 0) {
                compClipOwner = &track.clips[size_t(i)];
                ownerTrack = int(&track - tl.videoTracks.data());
                if (rq.compositionNode->transition)
                    viewSpan = ownTransition(track, i, rq.compositionNode->transition == 2);
            }
        }
        if (rq.compositionNode->transition) {
            compClipOwner = nullptr;
            if (viewSpan) {
                fc.frame = viewSpan->start
                    + std::clamp<int64_t>(
                        rq.compositionNode->compFrame, 0, std::max<int64_t>(0, viewSpan->length() - 1));
                queueDecode(viewSpan->outgoing, fc.frame, fc.frame + 1, tl, tl.nested, job.media.get(), 0);
                queueDecode(viewSpan->incoming, fc.frame, fc.frame + 1, tl, tl.nested, job.media.get(), 0);
            }
        }
        // No stored graph: the default MediaIn -> MediaOut, the clip's own picture (not the
        // tracks above it; issue #7).
        if (compClipOwner && !compClipOwner->composition && !rq.compositionNode->transition) {
            defaultOwner = *compClipOwner;
            defaultOwner->composition = compops::defaultComposition();
            compClipOwner = &*defaultOwner;
        }
        if (compClipOwner) {
            fc.frame = compClipOwner->start + rq.compositionNode->compFrame;
            if (compClipOwner->kind == ClipKind::Adjustment)
                // Its MediaIn is the picture of the tracks below it (issue #19): decode those.
                queueTimeline(tl, fc.frame, fc.frame + 1, tl.nested, job.media.get(), 0);
            else
                queueDecode(compClipOwner, fc.frame, fc.frame + 1, tl, tl.nested, job.media.get(), 0);
        }
    } else {
        queueTimeline(tl, rq.frame, rq.frame + 1, tl.nested, job.media.get(), 0);
    }
    decodeQueued();
    const qint64 decodedNs = timer.nsecsElapsed();
    startDecodeAhead();
    m_uploadNs = 0;

    // 3. Composite (V1 = index 0 is the bottom layer, drawn first).
    PooledTarget accumulator;
    if (rq.compositionNode) {
        accumulator = m_kit->acquire(out);
        m_kit->bindTarget(*accumulator);
        m_kit->clearTransparent();
        if (viewSpan) {
            PooledTarget a, b;
            drawTransitionSides(*viewSpan, fc, a, b);
            const RenderTarget* node = transitionCompositionTarget(*viewSpan, fc,
                a ? a->texture : m_kit->transparentTexture(),
                b ? b->texture : m_kit->transparentTexture(), rq.compositionNode->nodeId,
                fc.frame - viewSpan->start);
            if (node) {
                m_kit->bindTarget(*accumulator);
                m_kit->setBlendOver(false);
                m_kit->blit(node->texture, kFullscreenNdc);
            }
        } else if (compClipOwner && compClipOwner->composition) {
            // An adjustment clip's MediaIn: the composite of the tracks below it, as on the
            // timeline (issue #19: the viewer was black).
            PooledTarget below;
            if (compClipOwner->kind == ClipKind::Adjustment && ownerTrack >= 0) {
                FrameContext under = fc;
                under.tracksBelow = ownerTrack;
                below = compositeTimeline(under);
                fc.below = below->texture;
            }
            const RenderTarget* node
                = compositionTarget(*compClipOwner, rq.compositionNode->compFrame, fc, 1.0,
                    rq.compositionNode->nodeId, out, std::min(fc.sx, fc.sy));
            if (node) {
                m_kit->bindTarget(*accumulator);
                m_kit->setBlendOver(false);
                m_kit->blit(node->texture, kFullscreenNdc);
            }
        }
        if (const auto outputColors = cm::outputTransform(m_colors)) {
            if (PooledTarget converted
                = m_outputColors.apply(*m_kit, *accumulator, *outputColors))
                accumulator = std::move(converted);
        }
    } else {
        accumulator = compositeTimeline(fc);
        // Output tone mapping (Project Settings > Color Management): after the timeline grade,
        // before the captions; nothing is touched while it is off.
        if (fc.grades && tl.toneMap.agx) {
            const ClipGrade toneMap = gradeops::toneMapGrade(tl.toneMap);
            grademath::PictureGeometry g;
            g.width = fc.outSize.width();
            g.height = fc.outSize.height();
            if (PooledTarget mapped
                = m_grade.apply(*m_kit, *accumulator, prepareGrade(toneMap, fc.frame, g)))
                accumulator = std::move(mapped);
        }
        // Output color space (colour managed projects), before the sizing and the captions.
        if (const auto out = cm::outputTransform(m_colors)) {
            if (PooledTarget converted = m_outputColors.apply(*m_kit, *accumulator, *out))
                accumulator = std::move(converted);
        }
        // Output Sizing (Color page > Sizing): pan, tilt, zoom, rotation and flip of the whole
        // picture, before the captions; nothing is touched while it is off.
        if (const QTransform sized = sizing::outputTransform(tl.outputSizing, fc.frame,
                QSizeF(fc.outSize), QSizeF(tl.width, tl.height));
            !sized.isIdentity()) {
            PooledTarget moved = m_kit->acquire(fc.outSize);
            m_kit->bindTarget(*moved);
            m_kit->clearTransparent();
            m_kit->setBlendOver(false);
            m_kit->blit(accumulator->texture,
                QTransform::fromScale(fc.outSize.width(), fc.outSize.height()) * sized
                    * GlKit::pixelToNdc(fc.outSize));
            accumulator = std::move(moved);
        }
        if (fc.subtitles && !tl.subtitleTracks.empty())
            drawSubtitles(fc, *accumulator);
        // Output Blanking (Timeline menu): black bars over everything, last.
        if (outputblanking::blanks(fc.outSize, tl.outputBlanking)) {
            m_kit->bindTarget(*accumulator);
            m_kit->blankOutside(outputblanking::pictureRect(fc.outSize, tl.outputBlanking), fc.outSize);
        }
        if (fc.burnIn)
            drawBurnIn(fc, *accumulator);
    }
    m_nested.clear(); // the nested composites were consumed by the draws above
    m_generated.clear();
    m_retimeTargets.clear(); // ... and the in-between pictures of retimed clips

    // 4. Output.
    const qint64 compositedNs = timer.nsecsElapsed();
    PooledTarget scratch;
    GLuint readFbo = 0;
    GLuint readTexture = 0;
    std::shared_ptr<RenderedFrame> result = m_output->produce(
        *accumulator, (rq.outputs & OutputTexture) != 0, scratch, &readFbo, &readTexture);
    result->frame = rq.frame;
    result->fromCache = job.fromCache;
    // The decoded pictures behind this frame (stills have no timeline of their own: skipped).
    result->sourceId = 0;
    for (const DecodedClip& d : m_decoded) {
        if (d.frame && (d.frame->avFrame || d.frame->dmabuf))
            result->sourceId = mixSourceId(result->sourceId, d.frame->ptsUs);
        if (d.frameB && (d.frameB->avFrame || d.frameB->dmabuf))
            result->sourceId = mixSourceId(result->sourceId, d.frameB->ptsUs);
    }
    for (const DecodedClip& d : m_decoded) {
        if (!d.nearby || !d.frame)
            continue;
        // Source time -> timeline frames: the clip's own step (its speed, backwards < 0).
        const int64_t step = d.nextTimeUs - d.timeUs;
        const double frameUs = step != 0 ? double(step) : 1e6 / std::max(1.0, tl.fps.toDouble());
        double off = double(d.timeUs - d.frame->ptsUs) / frameUs;
        if (std::abs(off) < 0.01)
            off = 0.01; // perhaps the right one already, not known yet: never 0
        if (std::abs(off) > std::abs(result->offFrames))
            result->offFrames = off;
    }
    result->decodeMs = double(decodedNs) / 1e6;
    result->uploadMs = double(m_uploadNs) / 1e6;
    result->compositeMs = double(compositedNs - decodedNs - m_uploadNs) / 1e6;
    result->outputMs = double(timer.nsecsElapsed() - compositedNs) / 1e6; // + readback below
    if ((rq.outputs & OutputYuv) && rq.yuv != YuvFormat::None
        && m_output->startYuvReadback(job, result, readTexture, rq.yuv, timer)) {
        // the converted planes arrive in finishPending()
    } else if (rq.outputs & (OutputImage | OutputYuv)) {
        m_output->startReadback(job, std::move(result), readFbo, timer);
    } else {
        result->renderMs = double(timer.nsecsElapsed()) / 1e6;
        job.promise.set_value(std::move(result));
    }

    // Housekeeping (cheap loops; actual deletions are rare).
    m_comp.trim(*m_kit);
    m_kit->targets().trim();
    m_decoders.collectIdle();
    trimTitleCache();
}

PooledTarget GlRenderer::compositeTimeline(const FrameContext& fc)
{
    std::vector<TrackFrame>& frames = m_trackFrames[size_t(fc.depth)];
    frames.clear();
    for (size_t t = 0; t < fc.timeline->videoTracks.size(); ++t) {
        const TrackData& track = fc.timeline->videoTracks[t];
        if (fc.tracksBelow >= 0 && int(t) >= fc.tracksBelow)
            break;
        if (!track.enabled)
            continue;
        TrackFrame tf = evaluateTrack(track, fc.frame);
        if (!tf.isEmpty())
            frames.push_back(tf);
    }
    PooledTarget accumulator = m_kit->acquire(fc.outSize);
    m_kit->bindTarget(*accumulator);
    m_kit->clearTransparent();
    // Index loop: a nested clip composites at depth + 1 and never touches this list.
    for (size_t i = 0; i < frames.size(); ++i) {
        if (showsAdjustment(frames[i])) {
            drawAdjustment(frames[i], fc, accumulator);
            continue;
        }
        if (transitionSplitsModes(frames[i])) {
            // Issue #76: each clip's share of the transition with its own composite mode.
            for (int side = 0; side < 2; ++side) {
                TrackFrame half = frames[i];
                const ClipData* own = side == 0 ? half.transition->outgoing : half.transition->incoming;
                (side == 0 ? half.transition->incoming : half.transition->outgoing) = nullptr;
                const int sideMode = clipCompositeMode(own);
                if (sideMode == 0) {
                    drawTrack(half, fc, *accumulator);
                    continue;
                }
                PooledTarget layer = m_kit->acquire(fc.outSize);
                m_kit->bindTarget(*layer);
                m_kit->clearTransparent();
                drawTrack(half, fc, *layer);
                PooledTarget blended = m_kit->acquire(fc.outSize);
                m_kit->bindTarget(*blended);
                m_comp.blendLayers(*m_kit, accumulator->texture, layer->texture, sideMode);
                accumulator = std::move(blended);
            }
            continue;
        }
        const int mode = compositeModeIndex(frames[i], fc.frame);
        if (mode == 0) {
            drawTrack(frames[i], fc, *accumulator);
            continue;
        }
        // Composite mode (spec 24.19): the track into a layer of its own, then the Merge
        // node's blend of that layer with everything below.
        PooledTarget layer = m_kit->acquire(fc.outSize);
        m_kit->bindTarget(*layer);
        m_kit->clearTransparent();
        drawTrack(frames[i], fc, *layer);
        PooledTarget blended = m_kit->acquire(fc.outSize);
        m_kit->bindTarget(*blended);
        m_comp.blendLayers(*m_kit, accumulator->texture, layer->texture, mode);
        accumulator = std::move(blended);
    }
    // The timeline grade (Color page): over the composite of every track, before the captions.
    if (fc.grades && fc.tracksBelow < 0 && !fc.timeline->grade.isEmpty()
        && !gradeops::isIdentity(fc.timeline->grade, fc.frame)) {
        grademath::PictureGeometry g;
        g.width = fc.outSize.width();
        g.height = fc.outSize.height();
        PreparedGrade prepared = prepareGrade(fc.timeline->grade, fc.frame, g);
        prepared.effectScale = fc.outSize.width() / double(std::max(1, fc.timeline->width));
        prepared.fps = fc.timeline->fps.isValid() ? fc.timeline->fps.toDouble() : 25.0;
        if (PooledTarget graded = m_grade.apply(*m_kit, *accumulator, prepared))
            accumulator = std::move(graded);
    }
    return accumulator;
}

bool GlRenderer::hasActiveEffect(const ClipData& clip, int64_t local)
{
    for (const EffectInstance& e : clip.effects) {
        if (!e.enabled)
            continue;
        const GlEffect* effect = effectFor(e.type);
        if (effect && !effect->isIdentity(e.params, local))
            return true;
    }
    return false;
}

void GlRenderer::drawAdjustment(
    const TrackFrame& tf, const FrameContext& fc, PooledTarget& accumulator)
{
    // What has been composited so far (every track below) is the adjustment clip's source.
    FrameContext adjust = fc;
    if (tf.single) {
        const ClipData& clip = *tf.single;
        const int64_t local = clip.localFrame(fc.frame);
        if (hasIdentityFootprint(clip, local, fc.dynamicZoom)) {
            // The common case (a grade or blur over everything): nothing to do without an
            // active effect; otherwise the layer path reads the accumulator into its layer and
            // the result overwrites it - no copy, no footprint pass.
            ClipGrade joined;
            if (!hasActiveEffect(clip, local)
                && (!fc.grades
                    || gradeops::isIdentity(
                        gradegroups::renderGrade(*fc.timeline, clip, joined), local))
                && (!clip.composition || compops::isPassThrough(*clip.composition)))
                return; // (a Compositing page graph is not "nothing": issue #19 follow-up)
            adjust.below = accumulator->texture;
            drawClip(clip, adjust, *accumulator, ClipBlend::Replace);
            return;
        }
    }
    // General case: the accumulator is copied into a fresh target (a texture cannot be sampled
    // while it is drawn to), then drawTrack() replaces the clip's footprint with the processed
    // picture: masks, crop, transform and opacity < 100 % leave the tracks below visible
    // where the adjustment does not reach. Cost: one full-frame copy and one footprint pass.
    PooledTarget below = std::move(accumulator);
    accumulator = m_kit->acquire(fc.outSize);
    m_kit->bindTarget(*accumulator);
    m_kit->setBlendOver(false);
    m_kit->blit(below->texture, kFullscreenNdc);
    adjust.below = below->texture;
    drawTrack(tf, adjust, *accumulator);
}

const RenderTarget* GlRenderer::nestedComposite(
    const TimelineData& tl, int64_t frame, QSize size, const FrameContext& parent)
{
    for (const NestedComposite& n : m_nested) {
        if (n.timeline == &tl && n.frame == frame && n.size == size)
            return n.target.get();
    }
    FrameContext fc;
    fc.timeline = &tl;
    fc.frame = frame;
    fc.outSize = size;
    fc.sx = double(size.width()) / tl.width;
    fc.sy = double(size.height()) / tl.height;
    fc.nested = parent.nested;
    fc.depth = parent.depth + 1;
    fc.grades = parent.grades;
    fc.dynamicZoom = parent.dynamicZoom;
    PooledTarget target = compositeTimeline(fc);
    m_nested.push_back({&tl, frame, size, std::move(target)});
    return m_nested.back().target.get();
}

void GlRenderer::drawTrack(
    const TrackFrame& tf, const FrameContext& fc, const RenderTarget& accumulator)
{
    if (tf.single) {
        m_kit->bindTarget(accumulator);
        if (tf.single->kind == ClipKind::Adjustment && fc.below) {
            // Inside its footprint the processed picture REPLACES the tracks below (mixed by
            // opacity), outside it they stay untouched: erase the footprint, then add.
            const int64_t local = tf.single->localFrame(fc.frame);
            if (tf.single->enabled && movesPicture(*tf.single, local)) {
                // The tracks below are one picture that gets moved / scaled: what lies outside
                // it is empty, not the original clips again (issue #93).
                const float a = float(clipOpacity(*tf.single, local));
                const float c[4] = {a, a, a, a};
                applyBlend(ClipBlend::Erase);
                m_kit->fill(kFullscreenNdc, c);
                applyBlend(ClipBlend::Over);
            } else {
                drawClip(*tf.single, fc, accumulator, ClipBlend::Erase);
            }
            drawClip(*tf.single, fc, accumulator, ClipBlend::Add);
            return;
        }
        drawClip(*tf.single, fc, accumulator);
        return;
    }
    // Transition: render both sides (already transformed) into temporaries, then combine them
    // with the transition shader over the accumulator.
    const TransitionSpan& span = *tf.transition;
    PooledTarget a, b;
    drawTransitionSides(span, fc, a, b);
    if (span.transition->type == kCompositionTransition) {
        // Built on the Compositing page (spec 128): evaluate its graph with the two sides as
        // MediaIn1 / MediaIn2 and draw the result over the tracks below.
        const RenderTarget* result = transitionCompositionTarget(span, fc,
            a ? a->texture : m_kit->transparentTexture(),
            b ? b->texture : m_kit->transparentTexture(), 0, fc.frame - span.start);
        if (result) {
            m_kit->bindTarget(accumulator);
            m_kit->setBlendOver(true);
            m_kit->blit(result->texture, kFullscreenNdc);
        }
        return;
    }
    GlTransition* transition = transitionFor(span.transition->type);
    if (!transition)
        transition = m_fallbackTransition;
    TransitionInput in;
    in.a = a ? a->texture : m_kit->transparentTexture();
    in.b = b ? b->texture : m_kit->transparentTexture();
    in.progress = span.progress(fc.frame);
    in.params = &span.transition->params;
    in.localFrame = fc.frame - span.start;
    in.size = fc.outSize;
    in.target = &accumulator;
    in.retime = m_retimeOk ? &m_retime : nullptr;
    m_kit->bindTarget(accumulator);
    m_kit->setBlendOver(true);
    transition->draw(*m_kit, in);
}

void GlRenderer::drawTransitionSides(
    const TransitionSpan& span, const FrameContext& fc, PooledTarget& a, PooledTarget& b)
{
    // Past the media's end (or before its start) a side holds its edge frame with the freeze
    // preference on; off, it is left out and the track below shows (#52). Lengths never change.
    const bool hold = EditBehaviour::transitionFreezeFramesLive();
    const auto drawn = [&](const ClipData* clip) {
        return clip && clip->enabled
            && (hold || transitionSideHasMedia(*clip, fc.frame, fc.timeline->fps));
    };
    if (drawn(span.outgoing)) {
        a = m_kit->acquire(fc.outSize);
        m_kit->bindTarget(*a);
        m_kit->clearTransparent();
        drawClip(*span.outgoing, fc, *a);
    }
    if (drawn(span.incoming)) {
        b = m_kit->acquire(fc.outSize);
        m_kit->bindTarget(*b);
        m_kit->clearTransparent();
        drawClip(*span.incoming, fc, *b);
    }
}

namespace {
/// CompSources of a transition's composition: MediaIn1 and MediaIn2 are the two sides.
class TransitionHost final : public CompSources
{
public:
    TransitionHost(GlKit* kit, GLuint a, GLuint b, std::function<GLuint(const TitleStyle&, QRectF*)> title)
        : m_kit(kit)
        , m_a(a)
        , m_b(b)
        , m_title(std::move(title))
    { }
    bool drawMediaIn(const CompNode& node, int64_t, const RenderTarget& target) override
    {
        if (node.transitionSide == 0)
            return false;
        m_kit->bindTarget(target);
        m_kit->setBlendOver(false);
        m_kit->blit(node.transitionSide == 1 ? m_a : m_b, QTransform(2, 0, 0, 2, -1, -1));
        return true;
    }
    GLuint titleTexture(const TitleStyle& style, QRectF* rect) override
    {
        return m_title(style, rect);
    }

private:
    GlKit* m_kit;
    GLuint m_a, m_b;
    std::function<GLuint(const TitleStyle&, QRectF*)> m_title;
};
} // namespace

const RenderTarget* GlRenderer::transitionCompositionTarget(const TransitionSpan& span,
    const FrameContext& fc, GLuint a, GLuint b, quint64 node, int64_t compFrame)
{
    Composition fallback;
    const Composition* comp = nullptr;
    if (span.transition->composition) {
        comp = &*span.transition->composition;
    } else {
        fallback = compops::defaultTransitionComposition(span.length());
        comp = &fallback;
    }
    Composition linked;
    if (complinks::hasLinks(*comp)) {
        linked = complinks::resolved(*comp, double(compFrame),
            fc.timeline->fps.isValid() ? fc.timeline->fps.toDouble() : 25.0,
            double(span.start + fc.timeline->startTimecode));
        comp = &linked;
    }
    TransitionHost host(m_kit.get(), a, b, [this](const TitleStyle& style, QRectF* rect) -> GLuint {
        const TitleTexture* t = titleTexture(style);
        if (!t)
            return 0;
        *rect = t->rect;
        return t->texture;
    });
    CompEval ev;
    ev.comp = comp;
    ev.compFrame = compFrame;
    ev.frame = QSizeF(fc.timeline->width, fc.timeline->height);
    ev.size = fc.outSize;
    ev.scale = double(fc.outSize.width()) / fc.timeline->width;
    ev.fps = fc.timeline->fps.isValid() ? fc.timeline->fps.toDouble() : 25.0;
    ev.sources = &host;
    PooledTarget target = m_comp.evaluate(*m_kit, ev, node ? node : comp->mediaOutId);
    m_generated.push_back(std::move(target));
    return m_generated.back().get();
}

bool GlRenderer::resolveSource(const ClipData& clip, int64_t localFrame, const FrameContext& fc,
    double maxZoomValue, ClipSource& src, bool useComposition)
{
    const QSizeF frameSize(fc.timeline->width, fc.timeline->height);
    if (useComposition && clip.composition && !compops::isPassThrough(*clip.composition)) {
        // The composition's output replaces the clip's picture: a frame-sized texture at the
        // resolution the frame covers in the output (x zoom up to 2, like generators), so
        // the clip's crop (timeline px), effects, masks and transform apply on top of it.
        const double scale = std::max(fc.sx, fc.sy) * targetZoom(maxZoomValue, kMaxNestedZoom);
        QSize size(std::max(1, int(std::ceil(frameSize.width() * scale))),
            std::max(1, int(std::ceil(frameSize.height() * scale))));
        if (size.width() > kMaxTargetEdge || size.height() > kMaxTargetEdge)
            size.scale(kMaxTargetEdge, kMaxTargetEdge, Qt::KeepAspectRatio);
        const RenderTarget* target = compositionTarget(
            clip, localFrame, fc, maxZoomValue, 0, size, double(size.width()) / frameSize.width());
        if (!target)
            return false;
        src.kind = ClipSource::Kind::Texture;
        src.content = frameSize;
        src.sourcePx = frameSize; // crop in timeline pixels
        src.texture = target->texture;
        return true;
    }
    switch (clip.kind) {
    case ClipKind::Media: {
        const DecodedClip* d
            = decoded(&clip, clampedSourceTimeUs(clip, fc.frame, fc.timeline->fps));
        if (!d || !d->frame)
            return false;
        auto planes = std::static_pointer_cast<PlaneTextures>(d->entry->userData);
        if (!planes) {
            planes = std::make_shared<PlaneTextures>();
            d->entry->userData = planes;
        }
        QElapsedTimer uploadTimer;
        uploadTimer.start();
        m_video.upload(*m_kit, *planes, d->frame);
        checkZeroCopy();
        m_uploadNs += uploadTimer.nsecsElapsed();
        const media::VideoFrame& f = *d->frame;
        src.kind = ClipSource::Kind::Video;
        // Clip Attributes: pixel aspect override and extra rotation change the display size
        // (crop units and the fit); a proxy keeps the original's size, turned with the extra
        // rotation (its pixel aspect is already square).
        const ClipAttributes& attributes = clip.attributes;
        if (d->displayOverride.isEmpty()) {
            src.sourcePx = displaySize(f.width, f.height,
                effectivePixelAspect(attributes, f.sampleAspectRatio),
                normalizedRotation(f.rotation + attributes.rotation));
        } else {
            src.sourcePx = attributes.rotation % 180 != 0 ? d->displayOverride.transposed()
                                                          : d->displayOverride;
        }
        src.content = fitSize(src.sourcePx, frameSize);
        src.video = d;
        src.planes = planes.get();
        // Super Scale (which makes a retimed clip's in-between picture itself), else the
        // in-between picture of a retimed clip; either is drawn like a texture.
        GLuint texture = 0;
        if (attributes.superScale != 0 && !d->nearby && d->displayOverride.isEmpty()
            && !f.extended)
            texture = superScalePicture(*d, src.sourcePx, src.content);
        if (!texture && d->frameB && d->weightB > 0.0f) {
            // Retimed between two source frames: the in-between picture at the size the clip
            // covers in the output (never above the source).
            const double scale = std::max(fc.sx, fc.sy) * targetZoom(maxZoomValue, 8.0);
            QSize size = (src.content * scale).toSize().boundedTo(src.sourcePx.toSize());
            size = size.boundedTo(QSize(kMaxTargetEdge, kMaxTargetEdge)).expandedTo(QSize(1, 1));
            if (d->process == RetimeProcess::SpeedWarp)
                texture = speedWarpPicture(*d, uprightSize(f, clip));
            if (!texture)
                texture = retimedPicture(*d, size);
        }
        if (texture) {
            src.kind = ClipSource::Kind::Texture;
            src.texture = texture;
            src.video = nullptr;
            src.planes = nullptr;
        }
        return true;
    }
    case ClipKind::Title: {
        const double rasterScale = std::max(fc.sx, fc.sy) * titleRasterZoom(maxZoomValue);
        const QSize canvas(std::max(1, int(std::lround(frameSize.width() * rasterScale))),
            std::max(1, int(std::lround(frameSize.height() * rasterScale))));
        const TitleTexture* t
            = titleTexture(resolveTitleStyle(clip, localFrame, canvas, rasterScale,
                fc.timeline->fps.isValid() ? fc.timeline->fps.toDouble() : 25.0));
        if (!t)
            return false;
        src.kind = ClipSource::Kind::Texture;
        src.content = frameSize;
        src.sourcePx = frameSize; // crop is given in timeline pixels for generated clips
        src.texture = t->texture;
        src.quad = QRectF(t->rect.x() / canvas.width(), t->rect.y() / canvas.height(),
            t->rect.width() / canvas.width(), t->rect.height() / canvas.height());
        return true;
    }
    case ClipKind::Nested: {
        // The nested timeline is composited into its own target at the size it covers in
        // the output (fitted like media: aspect kept), then drawn like a texture source, so
        // the instance's transform, crop, opacity, effects and transitions apply to the
        // whole nested picture.
        const TimelineData* n = fc.nested ? fc.nested->findClip(clip) : nullptr;
        if (!n || n->width <= 0 || n->height <= 0 || fc.depth + 1 > kMaxNestingDepth)
            return false;
        const QSizeF native(n->width, n->height);
        const QSizeF content = fitSize(native, frameSize);
        const double scale = std::max(fc.sx, fc.sy) * content.width() / native.width()
            * targetZoom(maxZoomValue, kMaxNestedZoom);
        QSize size(std::max(1, int(std::ceil(native.width() * scale))),
            std::max(1, int(std::ceil(native.height() * scale))));
        if (size.width() > kMaxTargetEdge || size.height() > kMaxTargetEdge)
            size.scale(kMaxTargetEdge, kMaxTargetEdge, Qt::KeepAspectRatio);
        const RenderTarget* target = nestedComposite(
            *n, nestedFrameAt(clip, fc.frame, fc.timeline->fps, n->fps), size, fc);
        if (!target)
            return false;
        src.kind = ClipSource::Kind::Texture;
        src.content = content;
        src.sourcePx = native; // crop in nested timeline pixels
        src.texture = target->texture;
        return true;
    }
    case ClipKind::Adjustment: {
        // The composite of the tracks below (see compositeTimeline()), covering the frame.
        if (!fc.below)
            return false;
        src.kind = ClipSource::Kind::Texture;
        src.content = frameSize;
        src.sourcePx = frameSize; // crop in timeline pixels
        src.texture = fc.below;
        src.outputSized = true;
        return true;
    }
    case ClipKind::Generator: {
        const RenderTarget* target = generatorTarget(clip, localFrame, fc, maxZoomValue);
        if (!target)
            return false;
        src.kind = ClipSource::Kind::Texture;
        src.content = frameSize;
        src.sourcePx = frameSize;
        src.texture = target->texture;
        return true;
    }
    case ClipKind::Subtitle:
        return false; // drawn over the picture by drawSubtitles(), never as a layer
    case ClipKind::Solid: {
        const QColor c = clip.solidColor.isValid() ? clip.solidColor : kDefaultSolid;
        const float a = float(c.alphaF());
        src.kind = ClipSource::Kind::Solid;
        src.content = frameSize;
        src.sourcePx = frameSize;
        src.color[0] = float(c.redF()) * a;
        src.color[1] = float(c.greenF()) * a;
        src.color[2] = float(c.blueF()) * a;
        src.color[3] = a;
        return true;
    }
    }
    return false;
}

std::pair<PooledTarget, PooledTarget> GlRenderer::retimeInputs(const DecodedClip& d, QSize size)
{
    auto planesOf = [](DecoderPool::Entry* e) {
        auto planes = std::static_pointer_cast<PlaneTextures>(e->userData);
        if (!planes) {
            planes = std::make_shared<PlaneTextures>();
            e->userData = planes;
        }
        return planes;
    };
    const auto planesB = planesOf(d.entryB);
    QElapsedTimer uploadTimer;
    uploadTimer.start();
    m_video.upload(*m_kit, *planesB, d.frameB);
    checkZeroCopy();
    m_uploadNs += uploadTimer.nsecsElapsed();
    const auto planesA = planesOf(d.entry); // uploaded by resolveSource()
    // Both frames upright (display orientation), unblended, into RGBA16F targets.
    auto toRgb = [&](const PlaneTextures& planes, const media::VideoFrame& frame) {
        PooledTarget t = m_kit->acquire(size);
        m_kit->bindTarget(*t);
        m_kit->clearTransparent();
        m_kit->setBlendOver(false);
        m_video.draw(*m_kit, planes, frame, GlKit::quadToNdc(QRectF(QPointF(0, 0), size), size),
            QRectF(0, 0, 1, 1), 1.0f, GlVideo::lookFor(frame, d.clip->attributes, m_colors));
        return t;
    };
    PooledTarget a = toRgb(*planesA, *d.frame);
    PooledTarget b = toRgb(*planesB, *d.frameB);
    return {std::move(a), std::move(b)};
}

GLuint GlRenderer::retimedPicture(const DecodedClip& d, QSize size)
{
    auto [a, b] = retimeInputs(d, size);
    // Speed Warp without its picture (yet) looks like Optical Flow.
    PooledTarget out = d.process == RetimeProcess::FrameBlend
        ? m_retime.blend(*m_kit, *a, *b, d.weightB)
        : m_retime.interpolate(*m_kit, *a, *b, d.weightB);
    if (!out)
        return 0;
    const GLuint texture = out->texture;
    m_retimeTargets.push_back(std::move(out));
    return texture;
}

void GlRenderer::drawSource(
    const ClipSource& src, const QTransform& quadToNdc, const QRectF& crop, float opacity)
{
    switch (src.kind) {
    case ClipSource::Kind::Video: {
        VideoLook look
            = GlVideo::lookFor(*src.video->frame, src.video->clip->attributes, m_colors);
        look.extended = src.extended;
        if (look.extended)
            m_video.uploadExtended(*m_kit, *src.planes, *src.video->frame);
        m_video.draw(*m_kit, *src.planes, *src.video->frame, quadToNdc, crop, opacity, look);
        break;
    }
    case ClipSource::Kind::Texture:
        m_kit->blit(src.texture, quadToNdc, opacity, crop);
        break;
    case ClipSource::Kind::Solid: {
        const float c[4] = {src.color[0] * opacity, src.color[1] * opacity, src.color[2] * opacity,
            src.color[3] * opacity};
        m_kit->fill(quadToNdc, c, crop);
        break;
    }
    }
}

void GlRenderer::applyBlend(ClipBlend blend)
{
    m_kit->setBlendOver(true);
    switch (blend) {
    case ClipBlend::Over:
        m_gl->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        break;
    case ClipBlend::Erase:
        m_gl->glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
        break;
    case ClipBlend::Add:
        m_gl->glBlendFunc(GL_ONE, GL_ONE);
        break;
    case ClipBlend::Replace:
        m_kit->setBlendOver(false);
        break;
    }
}

void GlRenderer::drawClip(
    const ClipData& clip, const FrameContext& fc, const RenderTarget& target, ClipBlend blend)
{
    if (!clip.enabled)
        return;
    const int64_t local = clip.localFrame(fc.frame);
    const float opacity = float(clipOpacity(clip, local));
    if (opacity <= 0.0f)
        return;
    const double zoom = maxZoom(clip, local, fc.dynamicZoom);
    ClipSource src;
    if (zoom <= 0.0 || !resolveSource(clip, local, fc, zoom, src))
        return;
    const bool erase = blend == ClipBlend::Erase;
    if (erase) {
        // The footprint: an opaque white picture of the same size through the same crop,
        // masks and transform.
        src.kind = ClipSource::Kind::Solid;
        src.quad = QRectF(0, 0, 1, 1);
        std::fill(std::begin(src.color), std::end(src.color), 1.0f);
    }
    const QRectF crop = cropRect(clip, local, src.sourcePx);
    if (crop.width() <= 0 || crop.height() <= 0)
        return;

    // Content (centred, timeline px) → timeline frame px → output px.
    const QTransform toOutput
        = clipTransform(clip, local, QSizeF(fc.timeline->width, fc.timeline->height),
              fc.dynamicZoom, fc.timeline->fps)
        * QTransform::fromScale(fc.sx, fc.sy);
    const QTransform outputToNdc = GlKit::pixelToNdc(fc.outSize);
    const double cw = src.content.width();
    const double ch = src.content.height();

    // Active effects of this clip (known, enabled, not a no-op with the current values).
    m_activeEffects.clear();
    m_activeInstances.clear();
    double padding = 0.0;
    // Lens Correction > Distortion works on the source picture, before every effect.
    if (!erase && clip.transform.value(keys::LensDistortion, local, 0.0) != 0.0) {
        EffectInstance& lensFx = m_clipLens[clip.id]; // a node map: the address stays
        lensFx.type = QLatin1String(fxid::LensCorrection);
        lensFx.params = clip.transform;
        if (GlEffect* effect = effectFor(lensFx.type)) {
            m_activeEffects.push_back(effect);
            m_activeInstances.push_back(&lensFx);
        }
    }
    for (const EffectInstance& e : clip.effects) {
        if (!e.enabled || erase)
            continue;
        GlEffect* effect = effectFor(e.type);
        if (!effect) {
            if (!m_warnedEffects.contains(e.type)) {
                m_warnedEffects.insert(e.type);
                qCWarning(lcRender) << "no GPU implementation for effect" << e.type;
            }
            continue;
        }
        if (effect->isIdentity(e.params, local))
            continue;
        m_activeEffects.push_back(effect);
        m_activeInstances.push_back(&e);
        padding += effect->contentPaddingPx(e.params, local, src.content);
    }

    // Masks cut the clip's own picture (after its effects, before its transform), so they
    // need the layer path too; so does the Color page grade (after the effects, before the
    // masks).
    const bool masked = GlMasks::hasActiveMasks(clip);
    // The input LUT of the media (Media Pool > 3D LUT) is part of the picture, not of the grade:
    // it shows whatever the grade bypass (Shift+D) says.
    const bool inputLut = !erase && clip.attributes.hasInputLut();
    ClipGrade joined; // Group Pre-Clip > Clip > Group Post-Clip
    const ClipGrade& grade = gradegroups::renderGrade(*fc.timeline, clip, joined);
    const bool graded = inputLut
        || (!erase && fc.grades && !grade.isEmpty() && !gradeops::isIdentity(grade, local));
    if (m_activeEffects.empty() && !masked && !graded) {
        // Direct path: one pass from the source into the target.
        const QTransform quad(src.quad.width() * cw, 0, 0, src.quad.height() * ch,
            (src.quad.x() - 0.5) * cw, (src.quad.y() - 0.5) * ch);
        m_kit->bindTarget(target);
        applyBlend(blend);
        drawSource(src, quad * toOutput * outputToNdc, cropInQuad(crop, src.quad), opacity);
        if (blend != ClipBlend::Over)
            applyBlend(ClipBlend::Over);
        return;
    }

    // Layer path. Layer resolution: output resolution at the clip's zoom, but never more
    // detailed than the source itself (zooming into a 720p clip does not need a 4K layer).
    const double base = std::max(fc.sx, fc.sy);
    const double native = src.sourcePx.width() / cw; // source pixels per timeline pixel
    const double nativeLimit = src.kind == ClipSource::Kind::Video ? native / base
        : src.outputSized                                          ? 1.0
                                                                   : 4.0;
    double layerScale = base * std::min(zoom, std::max(1.0, nativeLimit));
    const double padPx = std::ceil(padding * layerScale);
    QSize layerSize(
        int(std::ceil(cw * layerScale + 2 * padPx)), int(std::ceil(ch * layerScale + 2 * padPx)));
    if (layerSize.width() > kMaxTargetEdge || layerSize.height() > kMaxTargetEdge) {
        const double shrink
            = double(kMaxTargetEdge) / std::max(layerSize.width(), layerSize.height());
        layerScale *= shrink;
        layerSize = QSize(std::min(kMaxTargetEdge, int(layerSize.width() * shrink)),
            std::min(kMaxTargetEdge, int(layerSize.height() * shrink)));
    }
    layerSize = layerSize.expandedTo(QSize(1, 1));

    // A float source with highlights (EXR): carried above 1.0 through the effects and the grade
    // when one of them can bring the highlights back; clipped again before compositing.
    if (src.kind == ClipSource::Kind::Video && src.video->frame->extended) {
        src.extended = graded;
        for (const GlEffect* effect : m_activeEffects)
            src.extended = src.extended || effect->extendsRange();
    }

    PooledTarget layer = m_kit->acquire(layerSize);
    m_kit->bindTarget(*layer);
    m_kit->clearTransparent();
    m_kit->setBlendOver(false);
    const QRectF sourceRect(padPx + src.quad.x() * cw * layerScale,
        padPx + src.quad.y() * ch * layerScale, src.quad.width() * cw * layerScale,
        src.quad.height() * ch * layerScale);
    drawSource(src, GlKit::quadToNdc(sourceRect, layerSize), cropInQuad(crop, src.quad), 1.0f);

    bool timed = false;
    for (const EffectInstance* e : m_activeInstances)
        timed = timed || timefx::isTimeEffect(e->type);
    if (timed) {
        // Time effects read the clip at other frames: the job keeps its own copy of the
        // active lists (drawing another frame may draw nested clips, reusing the scratch).
        LayerJob job;
        job.clip = &clip;
        job.fc = &fc;
        job.local = local;
        job.zoom = zoom;
        job.size = layerSize;
        job.scale = layerScale;
        job.padPx = padPx;
        job.content = QSizeF(cw, ch);
        job.effects = m_activeEffects;
        job.instances = m_activeInstances;
        job.extended = src.extended;
        applyEffects(job, local, job.effects.size(), layer);
    } else {
        for (size_t i = 0; i < m_activeEffects.size(); ++i) {
            EffectInput in;
            in.layer = layer.get();
            in.scale = layerScale;
            in.localFrame = local;
            in.params = &m_activeInstances[i]->params;
            in.instance = (quint64(clip.id) << 32) ^ m_activeInstances[i]->id;
            in.paddingPx = padPx;
            in.fps = fc.timeline->fps.isValid() ? fc.timeline->fps.toDouble() : 25.0;
            in.sourceSeconds = fc.timeline->fps.isValid()
                ? double(clip.sourceTimeUsAt(clip.start + local, fc.timeline->fps)) / 1e6
                : 0.0;
            in.mediaPath = m_media ? m_media->value(clip.mediaId) : QString();
            in.waitForAi = m_waitForAi;
            in.extended = src.extended;
            in.magicMask = firstMagicMask(clip);
            in.mask = m_activeInstances[i]->mask ? &*m_activeInstances[i]->mask : nullptr;
            std::vector<const MaskData*> maskRun;
            size_t consumed = i;
            if (in.mask) {
                consumed = collectMaskRun(m_activeInstances, i, m_activeEffects.size(), maskRun);
                in.maskRun = &maskRun;
            }
            PooledTarget next = m_activeEffects[i]->apply(*m_kit, in);
            if (next)
                layer = std::move(next);
            i = consumed;
        }
    }
    if (graded) {
        // Picture fractions (windows) map onto the content inside the layer's margin.
        grademath::PictureGeometry g;
        g.originX = g.originY = padPx;
        g.width = cw * layerScale;
        g.height = ch * layerScale;
        const bool withGrade = fc.grades && !grade.isEmpty();
        PreparedGrade prepared = prepareClipGrade(
            withGrade ? grade : ClipGrade {}, clip.attributes, local, g);
        prepared.effectScale = layerScale;
        prepared.fps = fc.timeline->fps.isValid() ? fc.timeline->fps.toDouble() : 25.0;
        prepared.extended = src.extended;
        if (usesDepth(prepared)) {
            // Spec 382: the depth of the clip's source frame limits those nodes.
            const QString path = m_media ? m_media->value(clip.mediaId) : QString();
            std::shared_ptr<const QImage> map;
            if (!path.isEmpty() && fc.timeline->fps.isValid())
                map = matting::depthMap(path,
                    double(clip.sourceTimeUsAt(clip.start + local, fc.timeline->fps)) / 1e6,
                    prepared.fps, 0.5, false, m_waitForAi);
            applyDepthRanges(prepared, map, g);
        }
        if (PooledTarget next = m_grade.apply(*m_kit, *layer, prepared))
            layer = std::move(next);
    }
    if (src.extended)
        layer = m_kit->clipHighlights(*layer);
    if (masked) {
        const MaskLayerGeometry geometry {QSizeF(cw, ch), layerScale, padPx};
        if (PooledTarget next = m_masks.apply(*m_kit, *layer, geometry, clip, local))
            layer = std::move(next);
    }

    // Layer pixel x ↔ content coordinate (x − pad) / layerScale − cw/2 (same for y).
    const QTransform quad(layerSize.width() / layerScale, 0, 0, layerSize.height() / layerScale,
        -padPx / layerScale - cw * 0.5, -padPx / layerScale - ch * 0.5);
    m_kit->bindTarget(target);
    applyBlend(blend);
    m_kit->blit(layer->texture, quad * toOutput * outputToNdc, opacity);
    if (blend != ClipBlend::Over)
        applyBlend(ClipBlend::Over);
}

// ---- Time effects: the clip's layer at other frames ----

/// LayerHistory of one effect of a LayerJob: renders the layer with the effects before it.
class GlRenderer::JobHistory final : public LayerHistory
{
public:
    JobHistory(GlRenderer* renderer, const LayerJob& job, size_t upTo)
        : m_renderer(renderer)
        , m_job(job)
        , m_upTo(upTo)
    { }
    PooledTarget layerAt(int64_t localFrame) override
    {
        return m_renderer->renderLayerAt(m_job, localFrame, m_upTo);
    }

private:
    GlRenderer* m_renderer;
    const LayerJob& m_job;
    size_t m_upTo;
};

void GlRenderer::applyEffects(const LayerJob& job, int64_t at, size_t count, PooledTarget& layer)
{
    for (size_t i = 0; i < count; ++i) {
        JobHistory history(this, job, i);
        EffectInput in;
        in.layer = layer.get();
        in.scale = job.scale;
        in.localFrame = at;
        in.params = &job.instances[i]->params;
        in.instance = (quint64(job.clip->id) << 32) ^ job.instances[i]->id;
        in.paddingPx = job.padPx;
        in.fps = job.fc->timeline->fps.isValid() ? job.fc->timeline->fps.toDouble() : 25.0;
        in.history = &history;
        in.sourceSeconds = job.fc->timeline->fps.isValid()
            ? double(job.clip->sourceTimeUsAt(job.clip->start + at, job.fc->timeline->fps)) / 1e6
            : 0.0;
        in.mediaPath = m_media ? m_media->value(job.clip->mediaId) : QString();
        in.waitForAi = m_waitForAi;
        in.extended = job.extended;
        in.magicMask = firstMagicMask(*job.clip);
        in.mask = job.instances[i]->mask ? &*job.instances[i]->mask : nullptr;
        std::vector<const MaskData*> maskRun;
        size_t consumed = i;
        if (in.mask) {
            consumed = collectMaskRun(job.instances, i, count, maskRun);
            in.maskRun = &maskRun;
        }
        PooledTarget next = job.effects[i]->apply(*m_kit, in);
        if (next)
            layer = std::move(next);
        i = consumed;
    }
}

PooledTarget GlRenderer::renderLayerAt(const LayerJob& job, int64_t at, size_t count)
{
    // The same clip, frame `at` of it: the timeline frame moves with it (the decode of that
    // frame was queued by queueDecode(), see timefx::clipFrames()). A clip without media
    // (generator, title, nested timeline) has no frames outside itself: the edge frame repeats,
    // as the decoder repeats the first and last frame of media.
    if (job.clip->kind != ClipKind::Media && job.clip->duration > 0)
        at = std::clamp<int64_t>(at, 0, job.clip->duration - 1);
    FrameContext fc = *job.fc;
    fc.frame = job.fc->frame + (at - job.local);
    ClipSource src;
    if (!resolveSource(*job.clip, at, fc, job.zoom, src))
        return {};
    const QRectF crop = cropRect(*job.clip, at, src.sourcePx);
    if (crop.width() <= 0 || crop.height() <= 0)
        return {};
    PooledTarget layer = m_kit->acquire(job.size);
    m_kit->bindTarget(*layer);
    m_kit->clearTransparent();
    m_kit->setBlendOver(false);
    const double cw = job.content.width(), ch = job.content.height();
    const QRectF sourceRect(job.padPx + src.quad.x() * cw * job.scale,
        job.padPx + src.quad.y() * ch * job.scale, src.quad.width() * cw * job.scale,
        src.quad.height() * ch * job.scale);
    src.extended = job.extended && src.kind == ClipSource::Kind::Video
        && src.video->frame->extended != nullptr;
    drawSource(src, GlKit::quadToNdc(sourceRect, job.size), cropInQuad(crop, src.quad), 1.0f);
    applyEffects(job, at, count, layer);
    return layer;
}

// ---- Compositions (Compositing page) ----

/// CompSources of one composition evaluation: MediaIn pictures and title textures.
class GlRenderer::CompHost final : public CompSources
{
public:
    CompHost(GlRenderer* r, const ClipData& owner, const FrameContext& fc, double zoom, QSize size,
        double scale)
        : m_r(r)
        , m_owner(owner)
        , m_fc(fc)
        , m_zoom(zoom)
        , m_size(size)
        , m_scale(scale)
    { }
    bool drawMediaIn(const CompNode& node, int64_t compFrame, const RenderTarget& target) override
    {
        return m_r->drawCompositionInput(
            m_owner, node, compFrame, m_fc, m_zoom, target, m_size, m_scale);
    }
    GLuint titleTexture(const TitleStyle& style, QRectF* rect) override
    {
        const TitleTexture* t = m_r->titleTexture(style);
        if (!t)
            return 0;
        *rect = t->rect;
        return t->texture;
    }

private:
    GlRenderer* m_r;
    const ClipData& m_owner;
    const FrameContext& m_fc;
    double m_zoom;
    QSize m_size;
    double m_scale;
};

const ClipData* GlRenderer::compClip(const ClipData* owner, const CompNode& node, bool create)
{
    for (const CompClip& c : m_compClips) {
        if (c.owner == owner && c.node == node.id)
            return &c.clip;
    }
    if (!create)
        return nullptr;
    CompClip c;
    c.owner = owner;
    c.node = node.id;
    c.clip.id = owner->id;
    c.clip.kind = ClipKind::Media;
    c.clip.mediaId = node.mediaId;
    c.clip.attributes.inputColorSpace = m_mediaSpaces.value(node.mediaId);
    c.clip.start = owner->start;
    c.clip.duration = std::max<int64_t>(1, owner->duration);
    // sourceInUs 0, speed 1, sourceDurationUs 0 (unbounded: the decoder holds the last frame).
    m_compClips.push_back(std::move(c));
    return &m_compClips.back().clip;
}

void GlRenderer::queueCompositionDecodes(const ClipData* clip, int64_t frame, int64_t nextFrame,
    const TimelineData& tl, const NestedTimelines& nested, const MediaPathMap* media, int depth)
{
    if (compops::isPassThrough(*clip->composition))
        return;
    for (const CompNode& n : clip->composition->nodes) {
        if (n.type != nodetypes::MediaIn || !n.enabled)
            continue;
        const bool own = n.mediaId.isEmpty();
        if (own && !compops::mediaInTimed(n))
            continue; // the clip's own frame, queued by the caller
        // Clip timing (spec 343): the frames of the source this and the next frame show. A held
        // frame keeps its time, so the decoder hands it out again without decoding.
        const int64_t at = mediaInFrame(*clip, n, frame - clip->start, tl.fps, media);
        if (at < 0)
            continue;
        int64_t next = mediaInFrame(*clip, n, nextFrame - clip->start, tl.fps, media);
        next = next < 0 ? at : next;
        if (own)
            queueSourceAt(clip, clip->start + at, clip->start + next, tl, nested, media, depth);
        else if (const ClipData* c = compClip(clip, n, true))
            queueDecodeAt(c, clip->start + at, clip->start + next, tl, nested, media, depth);
    }
}

const RenderTarget* GlRenderer::compositionTarget(const ClipData& clip, int64_t compFrame,
    const FrameContext& fc, double zoom, quint64 node, QSize size, double scale)
{
    if (!clip.composition)
        return nullptr;
    const Composition& comp = *clip.composition;
    // Parameter links (Connect To, expressions) are filled in on a copy for this frame.
    Composition linked;
    const bool hasLinks = complinks::hasLinks(comp);
    if (hasLinks)
        linked = complinks::resolved(comp, double(compFrame),
            fc.timeline->fps.isValid() ? fc.timeline->fps.toDouble() : 25.0,
            double(clip.start + fc.timeline->startTimecode));
    CompHost host(this, clip, fc, zoom, size, scale);
    CompEval ev;
    ev.comp = hasLinks ? &linked : &comp;
    ev.owner = clip.id;
    ev.compFrame = compFrame;
    ev.frame = QSizeF(fc.timeline->width, fc.timeline->height);
    ev.size = size;
    ev.scale = scale;
    ev.fps = fc.timeline->fps.isValid() ? fc.timeline->fps.toDouble() : 25.0;
    ev.sources = &host;
    PooledTarget target = m_comp.evaluate(*m_kit, ev, node ? node : comp.mediaOutId);
    m_generated.push_back(std::move(target));
    return m_generated.back().get();
}

bool GlRenderer::drawCompositionInput(const ClipData& owner, const CompNode& node,
    int64_t compFrame, const FrameContext& fc, double zoom, const RenderTarget& target, QSize size,
    double scale)
{
    const ClipData* clip = node.mediaId.isEmpty() ? &owner : compClip(&owner, node, false);
    if (!clip)
        return false;
    const int64_t shown = mediaInFrame(owner, node, compFrame, fc.timeline->fps, m_media);
    if (shown < 0)
        return false; // outside the node's clip timing (spec 343)
    // The clip's own picture at that comp frame: the timeline frame moves with it.
    FrameContext at = fc;
    at.frame = owner.start + shown;
    // A time node (Time Speed, Time Stretcher) asks for frames the frame's decode pass did not
    // queue: decode this one now.
    if (clip->kind == ClipKind::Media
        && !decoded(clip, clampedSourceTimeUs(*clip, at.frame, fc.timeline->fps))) {
        const size_t before = m_decoded.size();
        queueSourceAt(clip, at.frame, at.frame + 1, *fc.timeline, *fc.nested, m_media, fc.depth);
        for (size_t i = before; i < m_decoded.size(); ++i)
            decodeOne(m_decoded[i], m_playbackRequest, m_waitForAi);
    }
    ClipSource src;
    if (!resolveSource(*clip, shown, at, zoom, src, false))
        return false;
    // Fitted and centred in the frame like a clip at zoom 1 (content = its display size).
    const QSizeF frame(fc.timeline->width, fc.timeline->height);
    const double cw = src.content.width();
    const double ch = src.content.height();
    const double x0 = (frame.width() - cw) / 2;
    const double y0 = (frame.height() - ch) / 2;
    const QRectF rect((x0 + src.quad.x() * cw) * scale, (y0 + src.quad.y() * ch) * scale,
        src.quad.width() * cw * scale, src.quad.height() * ch * scale);
    m_kit->bindTarget(target);
    m_kit->setBlendOver(false);
    drawSource(src, GlKit::quadToNdc(rect, size), cropInQuad(QRectF(0, 0, 1, 1), src.quad), 1.0f);
    return true;
}

// ---- Generators and captions ----

const RenderTarget* GlRenderer::generatorTarget(
    const ClipData& clip, int64_t localFrame, const FrameContext& fc, double zoom)
{
    GeneratorFrame g = resolveGenerator(
        clip, localFrame, fc.frame + fc.timeline->startTimecode, fc.timeline->fps);
    if (g.kind == GeneratorFrame::Kind::Unknown)
        return nullptr;
    // Rendered at the size the frame covers in the output (sharper when zoomed in, up to 2x).
    const QSizeF frameSize(fc.timeline->width, fc.timeline->height);
    const double scale = std::max(fc.sx, fc.sy) * targetZoom(zoom, kMaxNestedZoom);
    QSize size(std::max(1, int(std::ceil(frameSize.width() * scale))),
        std::max(1, int(std::ceil(frameSize.height() * scale))));
    if (size.width() > kMaxTargetEdge || size.height() > kMaxTargetEdge)
        size.scale(kMaxTargetEdge, kMaxTargetEdge, Qt::KeepAspectRatio);
    PooledTarget target = m_kit->acquire(size);
    m_kit->bindTarget(*target);
    m_generators.drawPattern(*m_kit, g, frameSize);
    if (!g.textStyle.text.isEmpty()) {
        if (g.kind == GeneratorFrame::Kind::Countdown)
            g.textStyle.size = countdownNumberSize(frameSize.height());
        g.textStyle.canvas = size;
        g.textStyle.scale = double(size.height()) / frameSize.height();
        if (const TitleTexture* t = titleTexture(g.textStyle)) {
            const QRectF rect = t->rect.translated(0, g.textOffsetY * size.height());
            m_kit->bindTarget(*target);
            m_kit->setBlendOver(true);
            m_kit->blit(t->texture, GlKit::quadToNdc(rect, size));
        }
    }
    m_generated.push_back(std::move(target));
    return m_generated.back().get();
}

void GlRenderer::drawSubtitles(const FrameContext& fc, const RenderTarget& target)
{
    // Captions are drawn at output resolution straight from the (cached) title textures: a
    // static caption costs one textured quad per frame.
    const double scale = fc.sy;
    for (const TrackData& track : fc.timeline->subtitleTracks) {
        if (!track.enabled)
            continue;
        const ClipData* caption = captionAt(track, fc.frame);
        if (!caption)
            continue;
        CaptionPlacement placement;
        const CaptionFrame look = resolveCaptionFrame(*caption, &track,
            caption->localFrame(fc.frame), fc.timeline->fps, fc.outSize, scale, &placement);
        const TitleTexture* t = titleTexture(look.style);
        if (!t)
            continue;
        // (a second lookup may move the hash's entries: keep what is needed of this one)
        const GLuint texture = t->texture;
        const QRectF shown = t->rect;
        // An animated caption moves around the place its plain block would take.
        QRectF restRect = shown;
        if (!(look.style == look.rest)) {
            if (const TitleTexture* r = titleTexture(look.rest))
                restRect = r->rect;
        }
        const QRectF rect
            = shown.translated(captionOffset(restRect, fc.outSize, look.style.align, placement));
        m_kit->bindTarget(target);
        m_kit->setBlendOver(true);
        m_kit->blit(texture, GlKit::quadToNdc(rect, fc.outSize));
    }
}

void GlRenderer::drawBurnIn(const FrameContext& fc, const RenderTarget& target)
{
    // Small pictures painted on the processor (the same ones the CPU renderer draws), one
    // texture each, not kept: timecode changes every frame.
    for (const BurnInBox& box :
        burnInBoxes(*fc.timeline, fc.frame, fc.outSize, m_media)) {
        GLuint texture = 0;
        m_gl->glGenTextures(1, &texture);
        m_gl->glBindTexture(GL_TEXTURE_2D, texture);
        m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        m_gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, GLint(box.image.bytesPerLine() / 4));
        m_gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, box.image.width(), box.image.height(), 0,
            bgraUploadFormat(m_gl), GL_UNSIGNED_BYTE, box.image.constBits());
        m_gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        m_kit->bindTarget(target);
        m_kit->setBlendOver(true);
        m_kit->blit(texture,
            GlKit::quadToNdc(QRectF(box.at, QSizeF(box.image.size())), fc.outSize));
        m_gl->glDeleteTextures(1, &texture);
    }
}

// ---- Title cache ----

const GlRenderer::TitleTexture* GlRenderer::titleTexture(const TitleStyle& style)
{
    ++m_useCounter;
    auto it = m_titles.find(style);
    if (it != m_titles.end()) {
        it->lastUse = m_useCounter;
        return &*it;
    }
    const TitleImage image = renderTitle(style);
    if (image.image.isNull())
        return nullptr;
    TitleTexture t;
    t.size = image.image.size();
    t.rect = image.rect;
    t.canvas = style.canvas;
    t.lastUse = m_useCounter;
    m_gl->glGenTextures(1, &t.texture);
    m_gl->glBindTexture(GL_TEXTURE_2D, t.texture);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    m_gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, GLint(image.image.bytesPerLine() / 4));
    m_gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.size.width(), t.size.height(), 0,
        bgraUploadFormat(m_gl), GL_UNSIGNED_BYTE, image.image.constBits());
    m_gl->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    return &*m_titles.insert(style, t);
}

void GlRenderer::trimTitleCache()
{
    while (m_titles.size() > kTitleCacheSize) {
        auto oldest = m_titles.begin();
        for (auto it = m_titles.begin(); it != m_titles.end(); ++it) {
            if (it->lastUse < oldest->lastUse)
                oldest = it;
        }
        m_gl->glDeleteTextures(1, &oldest->texture);
        m_titles.erase(oldest);
    }
}

std::unique_ptr<RenderBackend> createGlBackend(QOffscreenSurface* surface)
{
    return std::make_unique<GlRenderer>(surface);
}

} // namespace kk::render
