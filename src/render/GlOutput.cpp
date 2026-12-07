// SPDX-License-Identifier: GPL-3.0-or-later
// GlOutput — output slots (zero-copy textures for the viewer) and PBO readback (export).
#include "render/GlOutput.h"

#include "core/MemoryBudget.h"
#include "render/RenderLog.h"

#include <cstring>

#ifndef GL_R16
#define GL_R16 0x822A
#endif

namespace kk::render {

namespace {

/// BT.709 limited-range coefficients x 2^16: the same numbers as export/RgbToYuv.cpp, which
/// tests compare this shader with.
const char* const kYuvFragment = R"(
uniform sampler2D uSrc;
uniform int uMode;      // 0 luma, 1 chroma 4:2:2 (U|V halves), 2 chroma 4:2:0 (U|V halves), 3 NV12
uniform int uScale;     // 1 for 8-bit codes, 4 for 10-bit
uniform float uMaxCode; // 255.0 or 65535.0 (the normalised value of the highest code)
uniform int uRow;       // first framebuffer row of the region being drawn
uniform int uHalf;      // picture width / 2
out float oCode;

ivec3 rgbAt(int x, int y)
{
    return ivec3(round(texelFetch(uSrc, ivec2(x, y), 0).rgb * 255.0));
}

void main()
{
    int x = int(gl_FragCoord.x);
    int y = int(gl_FragCoord.y) - uRow;
    int code;
    if (uMode == 0) {
        ivec3 c = rgbAt(x, y);
        int v = (11966 * c.r + 40254 * c.g + 4064 * c.b) * uScale + (1 << 15) + ((16 * uScale) << 16);
        code = v >> 16;
    } else {
        bool isV;
        int col;
        if (uMode == 3) {
            isV = (x & 1) == 1;
            col = x >> 1;
        } else {
            isV = x >= uHalf;
            col = isV ? x - uHalf : x;
        }
        ivec3 sum;
        if (uMode == 1) {
            sum = rgbAt(2 * col, y) + rgbAt(2 * col + 1, y);
            int ku = -6596 * sum.r - 22189 * sum.g + 28784 * sum.b;
            int kv = 28784 * sum.r - 26145 * sum.g - 2639 * sum.b;
            int v = (isV ? kv : ku) * uScale + ((128 * uScale) << 17) + (1 << 16);
            code = v >> 17;
        } else {
            sum = rgbAt(2 * col, 2 * y) + rgbAt(2 * col + 1, 2 * y) + rgbAt(2 * col, 2 * y + 1)
                + rgbAt(2 * col + 1, 2 * y + 1);
            int ku = -6596 * sum.r - 22189 * sum.g + 28784 * sum.b;
            int kv = 28784 * sum.r - 26145 * sum.g - 2639 * sum.b;
            int v = (isV ? kv : ku) + (128 << 18) + (1 << 17);
            code = v >> 18;
        }
    }
    oCode = float(clamp(code, 0, int(uMaxCode))) / uMaxCode;
}
)";

int sampleBytes(YuvFormat f)
{
    return f == YuvFormat::Yuv422P10 ? 2 : 1;
}

/// Rows of the chroma part below the luma rows (4:2:2: as many as luma, 4:2:0 and NV12: half).
int chromaRows(YuvFormat f, int height)
{
    return f == YuvFormat::Yuv422P8 || f == YuvFormat::Yuv422P10 ? height : height / 2;
}

/// Upper bound for waiting on a readback fence (a hung GPU must not hang the app forever).
constexpr GLuint64 kReadbackTimeoutNs = 5'000'000'000ull;

GLsync toSync(void* p)
{
    return static_cast<GLsync>(p);
}

} // namespace

/// Free readback buffers of one size, handed out as shared_ptr whose deleter takes them back.
struct GlOutput::YuvBuffers : std::enable_shared_from_this<GlOutput::YuvBuffers>
{
    std::mutex mutex;
    std::vector<std::unique_ptr<uint8_t[]>> free;
    qsizetype bytes = 0;

    std::shared_ptr<uint8_t> take(qsizetype size)
    {
        std::unique_ptr<uint8_t[]> buf;
        {
            std::lock_guard lock(mutex);
            if (size != bytes) {
                free.clear();
                bytes = size;
            }
            if (!free.empty()) {
                buf = std::move(free.back());
                free.pop_back();
            }
        }
        if (!buf)
            buf.reset(new uint8_t[size_t(size)]);
        std::weak_ptr<YuvBuffers> self = weak_from_this();
        return std::shared_ptr<uint8_t>(buf.release(), [self, size](uint8_t* p) {
            std::unique_ptr<uint8_t[]> owned(p);
            if (auto pool = self.lock()) {
                std::lock_guard lock(pool->mutex);
                if (pool->bytes == size && pool->free.size() < 8)
                    pool->free.push_back(std::move(owned));
            }
        });
    }
};

GlOutput::GlOutput(GlKit& kit)
    : m_kit(kit)
    , m_slots(std::make_shared<SlotTable>())
{ }

GlOutput::~GlOutput() = default;

void GlOutput::freeStorage(Slot& slot)
{
    GlFunctions* gl = m_kit.gl();
    if (slot.fence)
        gl->glDeleteSync(toSync(slot.fence));
    if (slot.fbo)
        gl->glDeleteFramebuffers(1, &slot.fbo);
    if (slot.texture)
        gl->glDeleteTextures(1, &slot.texture);
    slot.fence = nullptr;
    slot.fbo = 0;
    slot.texture = 0;
    slot.size = QSize();
}

void GlOutput::trimStale(QSize size)
{
    std::lock_guard lock(m_slots->mutex);
    for (Slot& slot : m_slots->entries) {
        if (slot.inUse || !slot.texture || slot.size == size)
            continue;
        if (m_slots->acquires - slot.lastUse > kStaleAcquires)
            freeStorage(slot);
    }
}

GlOutput::SlotStats GlOutput::slotStats() const
{
    SlotStats s;
    std::lock_guard lock(m_slots->mutex);
    for (const Slot& slot : m_slots->entries) {
        if (!slot.texture)
            continue;
        ++s.allocated;
        s.inUse += slot.inUse ? 1 : 0;
        s.bytes += int64_t(slot.size.width()) * slot.size.height() * 4;
    }
    s.stolen = m_slots->stolen;
    return s;
}

int64_t GlOutput::maxSlotBytes()
{
    static const int64_t limit = membudget::scaledBytes(kMaxSlotBytes, 96ll << 20);
    return limit;
}

int GlOutput::acquireSlot(QSize size, uint64_t* owner)
{
    GlFunctions* gl = m_kit.gl();
    trimStale(size);
    int index = -1;
    bool needsStorage = false;
    {
        std::lock_guard lock(m_slots->mutex);
        auto& entries = m_slots->entries;
        int anyFree = -1;
        int count = 0;
        int64_t bytes = 0;
        int oldest = -1;
        for (int i = 0; i < int(entries.size()); ++i) {
            const Slot& e = entries[size_t(i)];
            if (e.texture) {
                ++count;
                bytes += int64_t(e.size.width()) * e.size.height() * 4;
            }
            if (e.inUse) {
                if (oldest < 0 || e.owner < entries[size_t(oldest)].owner)
                    oldest = i;
                continue;
            }
            if (e.texture && e.size == size) {
                index = i;
                break;
            }
            if (anyFree < 0 || (!e.texture && entries[size_t(anyFree)].texture))
                anyFree = i;
        }
        if (index < 0) {
            needsStorage = true;
            const int64_t add = int64_t(size.width()) * size.height() * 4;
            const bool atCap = count >= kMaxSlots
                || (count >= kMinSlots && bytes + add > maxSlotBytes());
            if (anyFree >= 0) {
                index = anyFree;
            } else if (!atCap) {
                entries.push_back({});
                index = int(entries.size()) - 1;
                if (index == kSlotWarning)
                    qCWarning(lcRender)
                        << kSlotWarning
                        << "output frames held at once; are RenderedFramePtrs leaking?";
            } else if (oldest >= 0) {
                // A consumer keeps more frames than any playback needs. Memory has to stay
                // bounded (the GPU runs out and the system with it): the oldest frame's slot is
                // taken back; the old frame then shows a newer picture, which is harmless next
                // to losing the display.
                index = oldest;
                ++m_slots->stolen;
                if (m_slots->stolen == 1)
                    qCWarning(lcRender) << "output slots exhausted (" << count << "slots,"
                                        << bytes / (1 << 20)
                                        << "MiB): reusing the oldest held frame's slot";
            }
        }
        Slot& s = entries[size_t(index)];
        s.inUse = true;
        s.owner = *owner = ++m_slots->acquires;
        s.lastUse = m_slots->acquires;
    }
    // GL work outside the lock (deleters only ever touch `inUse`, under the lock).
    Slot& slot = m_slots->entries[size_t(index)];
    if (slot.fence) {
        gl->glDeleteSync(toSync(slot.fence)); // the consumer released the frame: fence unused
        slot.fence = nullptr;
    }
    if (needsStorage || slot.size != size) {
        if (!slot.texture) {
            gl->glGenTextures(1, &slot.texture);
            gl->glGenFramebuffers(1, &slot.fbo);
        }
        gl->glBindTexture(GL_TEXTURE_2D, slot.texture);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size.width(), size.height(), 0, GL_RGBA,
            GL_UNSIGNED_BYTE, nullptr);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, slot.fbo);
        gl->glFramebufferTexture2D(
            GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, slot.texture, 0);
        slot.size = size;
    }
    return index;
}

std::shared_ptr<RenderedFrame> GlOutput::produce(const RenderTarget& accumulator, bool wantTexture,
    PooledTarget& scratch, GLuint* readFbo, GLuint* readTexture)
{
    GlFunctions* gl = m_kit.gl();
    const QSize size = accumulator.size;
    int slotIndex = -1;
    uint64_t owner = 0;
    GLuint fbo = 0;
    GLuint texture = 0;
    if (wantTexture) {
        slotIndex = acquireSlot(size, &owner);
        fbo = m_slots->entries[size_t(slotIndex)].fbo;
        texture = m_slots->entries[size_t(slotIndex)].texture;
    } else {
        scratch = m_kit.acquire(size, GL_RGBA8);
        fbo = scratch->fbo;
        texture = scratch->texture;
    }
    if (readTexture)
        *readTexture = texture;
    gl->glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl->glViewport(0, 0, size.width(), size.height());
    m_kit.setBlendOver(false);
    m_kit.blit(accumulator.texture, QTransform(2, 0, 0, 2, -1, -1)); // RGBA16F → RGBA8

    // The deleter recycles the slot when the last reference goes away (any thread).
    std::shared_ptr<RenderedFrame> frame;
    if (slotIndex >= 0) {
        std::weak_ptr<SlotTable> table = m_slots;
        frame.reset(new RenderedFrame, [table, slotIndex, owner](RenderedFrame* f) {
            if (auto t = table.lock()) {
                std::lock_guard lock(t->mutex);
                Slot& slot = t->entries[size_t(slotIndex)];
                if (slot.owner == owner) // not taken back and handed to a newer frame
                    slot.inUse = false;
            }
            delete f;
        });
        Slot& slot = m_slots->entries[size_t(slotIndex)];
        slot.fence = gl->glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        frame->texture = slot.texture;
        frame->fence = slot.fence;
        // Flush so the fence (and the commands before it) reach the GPU; another context
        // waiting on an unflushed fence could wait forever.
        gl->glFlush();
    } else {
        frame = std::make_shared<RenderedFrame>();
    }
    frame->size = size;
    frame->ok = true;
    *readFbo = fbo;
    return frame;
}

GlOutput::Pbo GlOutput::takePbo(qsizetype bytes)
{
    GlFunctions* gl = m_kit.gl();
    Pbo pbo;
    if (!m_freePbos.empty()) {
        pbo = m_freePbos.back();
        m_freePbos.pop_back();
    } else {
        gl->glGenBuffers(1, &pbo.id);
    }
    gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo.id);
    if (pbo.bytes != bytes) {
        gl->glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
        pbo.bytes = bytes;
    }
    return pbo;
}

void GlOutput::startReadback(
    RenderJob& job, std::shared_ptr<RenderedFrame> frame, GLuint fbo, const QElapsedTimer& timer)
{
    GlFunctions* gl = m_kit.gl();
    const QSize size = frame->size;
    const qsizetype bytes = qsizetype(size.width()) * size.height() * 4;
    const Pbo pbo = takePbo(bytes);
    gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    gl->glPixelStorei(GL_PACK_ALIGNMENT, 4);
    // BGRA bytes = QImage::Format_ARGB32_Premultiplied on little-endian; framebuffer row 0 is
    // the top of the picture (GlKit convention), so the rows arrive in QImage order.
    gl->glReadPixels(0, 0, size.width(), size.height(), bgraReadFormat(), GL_UNSIGNED_BYTE, nullptr);
    gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    Pending p;
    p.job = std::move(job);
    p.frame = std::move(frame);
    p.pbo = pbo;
    p.fence = gl->glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    gl->glFlush();
    p.submitMs = double(timer.nsecsElapsed()) / 1e6;
    m_pending.push_back(std::move(p));
}

bool GlOutput::canConvertYuv(YuvFormat format)
{
    if (format == YuvFormat::None)
        return false;
    return sampleBytes(format) == 1 || !glIsEs();
}

bool GlOutput::buildYuvProgram()
{
    if (m_yuvProgram.id)
        return true;
    GlFunctions* gl = m_kit.gl();
    QString log;
    if (!m_yuvProgram.build(gl, "yuv", kYuvFragment, &log)) {
        qCWarning(lcRender) << "GPU YUV conversion unavailable:" << log;
        return false;
    }
    m_yuvMode = m_yuvProgram.uniform(gl, "uMode");
    m_yuvScale = m_yuvProgram.uniform(gl, "uScale");
    m_yuvMaxCode = m_yuvProgram.uniform(gl, "uMaxCode");
    m_yuvRow = m_yuvProgram.uniform(gl, "uRow");
    m_yuvHalf = m_yuvProgram.uniform(gl, "uHalf");
    return true;
}

bool GlOutput::startYuvReadback(RenderJob& job, std::shared_ptr<RenderedFrame> frame,
    GLuint texture, YuvFormat format, const QElapsedTimer& timer)
{
    if (!canConvertYuv(format) || !buildYuvProgram())
        return false;
    GlFunctions* gl = m_kit.gl();
    const int w = frame->size.width();
    const int h = frame->size.height();
    if (w % 2 != 0 || h % 2 != 0)
        return false;
    const int b = sampleBytes(format);
    const int ch = chromaRows(format, h);
    const QSize texSize(w, h + ch);
    if (m_yuvTarget.size != texSize || m_yuvTarget.format != format) {
        if (m_yuvTarget.texture) {
            gl->glDeleteFramebuffers(1, &m_yuvTarget.fbo);
            gl->glDeleteTextures(1, &m_yuvTarget.texture);
        }
        m_yuvTarget = {};
        gl->glGenTextures(1, &m_yuvTarget.texture);
        gl->glBindTexture(GL_TEXTURE_2D, m_yuvTarget.texture);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, b == 2 ? GL_R16 : GL_R8, texSize.width(),
            texSize.height(), 0, GL_RED, b == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE, nullptr);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glGenFramebuffers(1, &m_yuvTarget.fbo);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, m_yuvTarget.fbo);
        gl->glFramebufferTexture2D(
            GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_yuvTarget.texture, 0);
        m_yuvTarget.size = texSize;
        m_yuvTarget.format = format;
        if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            qCWarning(lcRender) << "GPU YUV conversion: incomplete framebuffer" << texSize;
            gl->glDeleteFramebuffers(1, &m_yuvTarget.fbo);
            gl->glDeleteTextures(1, &m_yuvTarget.texture);
            m_yuvTarget = {};
            return false;
        }
    }
    gl->glBindFramebuffer(GL_FRAMEBUFFER, m_yuvTarget.fbo);
    m_kit.setBlendOver(false);
    gl->glUseProgram(m_yuvProgram.id);
    m_kit.setFullscreen(m_yuvProgram);
    m_kit.bindTexture(0, texture);
    gl->glUniform1i(m_yuvProgram.uniform(gl, "uSrc"), 0);
    gl->glUniform1i(m_yuvScale, b == 2 ? 4 : 1);
    gl->glUniform1f(m_yuvMaxCode, b == 2 ? 65535.0f : 255.0f);
    gl->glUniform1i(m_yuvHalf, w / 2);
    const int chromaMode = format == YuvFormat::Nv12 ? 3 : (ch == h ? 1 : 2);
    // Luma into the top h rows, chroma into the rows below.
    gl->glViewport(0, 0, w, h);
    gl->glUniform1i(m_yuvMode, 0);
    gl->glUniform1i(m_yuvRow, 0);
    m_kit.drawQuad();
    gl->glViewport(0, h, w, ch);
    gl->glUniform1i(m_yuvMode, chromaMode);
    gl->glUniform1i(m_yuvRow, h);
    m_kit.drawQuad();

    const qsizetype bytes = qsizetype(w) * (h + ch) * b;
    const Pbo pbo = takePbo(bytes);
    gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, m_yuvTarget.fbo);
    gl->glPixelStorei(GL_PACK_ALIGNMENT, 1);
    gl->glReadPixels(
        0, 0, w, h + ch, GL_RED, b == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE, nullptr);
    gl->glPixelStorei(GL_PACK_ALIGNMENT, 4);
    gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    Pending p;
    p.job = std::move(job);
    p.frame = std::move(frame);
    p.pbo = pbo;
    p.yuv = format;
    p.fence = gl->glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    gl->glFlush();
    p.submitMs = double(timer.nsecsElapsed()) / 1e6;
    m_pending.push_back(std::move(p));
    return true;
}

void GlOutput::finishYuv(Pending& p, const void* data)
{
    const int w = p.frame->size.width();
    const int h = p.frame->size.height();
    const int b = sampleBytes(p.yuv);
    const int ch = chromaRows(p.yuv, h);
    const qsizetype bytes = qsizetype(w) * (h + ch) * b;
    if (!m_yuvBuffers)
        m_yuvBuffers = std::make_shared<YuvBuffers>();
    std::shared_ptr<uint8_t> buffer = m_yuvBuffers->take(bytes);
    std::memcpy(buffer.get(), data, size_t(bytes));
    YuvPicture pic;
    pic.format = p.yuv;
    pic.width = w;
    pic.height = h;
    pic.data = std::move(buffer);
    pic.stride[0] = pic.stride[1] = pic.stride[2] = w * b;
    pic.offset[0] = 0;
    pic.offset[1] = qsizetype(h) * w * b;
    pic.offset[2] = pic.offset[1] + qsizetype(w / 2) * b;
    p.frame->yuv = std::move(pic);
}

void GlOutput::finishPending(bool keepNewest)
{
    GlFunctions* gl = m_kit.gl();
    while (m_pending.size() > (keepNewest ? 1u : 0u)) {
        Pending p = std::move(m_pending.front());
        m_pending.pop_front();
        QElapsedTimer wait;
        wait.start();
        gl->glClientWaitSync(toSync(p.fence), GL_SYNC_FLUSH_COMMANDS_BIT, kReadbackTimeoutNs);
        gl->glDeleteSync(toSync(p.fence));
        const QSize size = p.frame->size;
        const qsizetype bytes
            = p.yuv != YuvFormat::None ? p.pbo.bytes : qsizetype(size.width()) * size.height() * 4;
        gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, p.pbo.id);
        const void* data = gl->glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, bytes, GL_MAP_READ_BIT);
        if (data && p.yuv != YuvFormat::None) {
            finishYuv(p, data);
            gl->glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        } else if (data) {
            QImage image(size, QImage::Format_ARGB32_Premultiplied);
            // bytesPerLine == width·4 for 32-bit images, so the PBO is one contiguous copy.
            std::memcpy(image.bits(), data, size_t(bytes));
            fixBgraReadback(image.bits(), qsizetype(size.width()) * size.height());
            p.frame->image = std::move(image);
            gl->glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        } else {
            qCWarning(lcRender) << "readback mapping failed";
        }
        gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        m_freePbos.push_back(p.pbo);
        const double waitMs = double(wait.nsecsElapsed()) / 1e6;
        p.frame->renderMs = p.submitMs + waitMs;
        p.frame->outputMs += p.submitMs - p.frame->decodeMs - p.frame->uploadMs
            - p.frame->compositeMs - p.frame->outputMs + waitMs;
        p.job.promise.set_value(std::move(p.frame));
    }
}

void GlOutput::destroy()
{
    finishPending(false);
    GlFunctions* gl = m_kit.gl();
    for (const Pbo& pbo : m_freePbos)
        gl->glDeleteBuffers(1, &pbo.id);
    m_freePbos.clear();
    if (m_yuvTarget.texture) {
        gl->glDeleteFramebuffers(1, &m_yuvTarget.fbo);
        gl->glDeleteTextures(1, &m_yuvTarget.texture);
        m_yuvTarget = {};
    }
    m_yuvProgram.destroy(gl);
    std::lock_guard lock(m_slots->mutex);
    for (Slot& slot : m_slots->entries) {
        if (slot.fence)
            gl->glDeleteSync(toSync(slot.fence));
        if (slot.fbo)
            gl->glDeleteFramebuffers(1, &slot.fbo);
        if (slot.texture)
            gl->glDeleteTextures(1, &slot.texture);
        slot = Slot {};
        slot.inUse = true; // never hand out again (frames still alive keep a dead texture id)
    }
}

} // namespace kk::render
