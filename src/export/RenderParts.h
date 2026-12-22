// SPDX-License-Identifier: GPL-3.0-or-later
// RenderParts — internal: the encoded video of a render that can be paused, taken back and
// continued (spec 338). The packets go to chunk files in a hidden folder next to the output;
// every chunk starts at a closed-GOP key frame and counts only once it is complete. A small
// manifest says what they were rendered from.
#pragma once

#include "export/ExportFFmpeg.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class QLockFile;

namespace kk::exporter {

/// What the chunks of a folder were rendered from.
struct PartsManifest
{
    QString token; ///< the job that wrote last (only that job may delete the folder)
    QJsonObject settings; ///< ExportSettings::toJson() of the job
    QString encoder; ///< libavcodec encoder
    QByteArray extradata; ///< its codec headers: a continuing encoder must produce the same
    int tbNum = 1;
    int tbDen = 25;
    int width = 0;
    int height = 0;
    int pictureWidth = 0;
    int pictureHeight = 0;
    int64_t first = 0; ///< first timeline frame of the render range
    bool proxies = false;
    std::vector<QByteArray> keys; ///< content key per frame of the range (ExportJob::frameKeys)
};

/// One complete chunk on disk.
struct PartChunk
{
    int64_t first = 0; ///< range-relative first frame
    int64_t count = 0; ///< frames (= packets)
    int64_t lastDts = 0;
    QString file; ///< absolute path
};

/// The chunk folder of one output file. Only files this class writes are ever deleted.
/// Not thread-safe.
class RenderParts
{
public:
    RenderParts();
    ~RenderParts();
    RenderParts(const RenderParts&) = delete;
    RenderParts& operator=(const RenderParts&) = delete;

    /// "<folder of output>/.<file name>.kkparts"
    [[nodiscard]] static QString folderFor(const QString& outputPath);
    /// Free bytes on the volume of @p path's folder; -1 when unknown.
    [[nodiscard]] static int64_t freeBytes(const QString& path);
    /// Deletes @p folder if its manifest carries @p token and no render holds it.
    static void discard(const QString& folder, const QString& token);

    /// Creates the folder, or takes over one of ours, and locks it. False when the name is taken
    /// by something that is not ours, another render uses it, or it cannot be made.
    [[nodiscard]] bool open(const QString& outputPath);
    [[nodiscard]] QString folder() const { return m_folder; }

    /// The stored manifest; an empty token when there is none.
    [[nodiscard]] PartsManifest manifest() const;
    [[nodiscard]] bool writeManifest(const PartsManifest& manifest);
    /// Complete chunks from frame 0 without a gap.
    [[nodiscard]] std::vector<PartChunk> chunks() const;
    /// Deletes every chunk that does not end at or before frame @p before (and all after it).
    void truncate(int64_t before);
    /// Deletes the chunks, the manifest and the folder; the object is closed afterwards.
    void discard();

    /// Starts writing after the chunks kept by truncate(); a chunk is closed at the first key
    /// frame after @p minFrames frames.
    void beginWriting(int64_t minFrames, AVRational timeBase, const QByteArray& extradata);
    /// Adds the next packet of the encoder. False with @p error on a write error, or with
    /// joinBroken() when the packets cannot be cut or joined (open GOP, timestamps).
    [[nodiscard]] bool add(const AVPacket* packet, QString* error);
    /// Writes the chunk still in memory (the encoder was flushed).
    [[nodiscard]] bool finishWriting(QString* error);
    [[nodiscard]] bool joinBroken() const { return m_joinBroken; }
    /// Frames in complete chunks.
    [[nodiscard]] int64_t framesStored() const { return m_stored; }

    /// Calls @p fn for every packet of the chunks in order; @p fn may change the packet.
    [[nodiscard]] bool forEachPacket(
        const std::function<bool(AVPacket* packet, int64_t index)>& fn, QString* error) const;

private:
    struct Packet
    {
        int64_t pts = 0;
        int64_t dts = 0;
        int64_t duration = 0;
        qint32 flags = 0;
        QByteArray data;
    };

    bool commit(QString* error);
    [[nodiscard]] QString chunkFile(int index) const;

    QString m_folder;
    std::unique_ptr<QLockFile> m_lock;
    std::vector<Packet> m_pending;
    int m_nextIndex = 0;
    int64_t m_stored = 0;
    int64_t m_minFrames = 1;
    int64_t m_pendingMaxPts = -1;
    int64_t m_lastDts = INT64_MIN;
    AVRational m_timeBase {1, 25};
    QByteArray m_extradata;
    bool m_joinBroken = false;
};

} // namespace kk::exporter
