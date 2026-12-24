// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/StreamTrim.h"

#include "media/FFmpegUtil.h"
#include "ui/common/TimecodeFormat.h"

#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cmath>
#include <vector>

namespace kk::media {

namespace {

using Status = TrimResult::Status;

/// Trimming is only worth it when at least this much is cut off.
constexpr int64_t kWorthUs = 500'000;

struct OutputDeleter
{
    void operator()(AVFormatContext* ctx) const
    {
        if (!ctx)
            return;
        if (ctx->pb && !(ctx->oformat->flags & AVFMT_NOFILE))
            avio_closep(&ctx->pb);
        avformat_free_context(ctx);
    }
};
using OutputPtr = std::unique_ptr<AVFormatContext, OutputDeleter>;

/// The muxer for @p suffix (lower case), or nullptr when the format is not cut.
const char* muxerFor(const QString& suffix)
{
    if (suffix == QLatin1String("mov"))
        return "mov";
    if (suffix == QLatin1String("mp4") || suffix == QLatin1String("m4v"))
        return "mp4";
    if (suffix == QLatin1String("m4a"))
        return "ipod";
    if (suffix == QLatin1String("mkv") || suffix == QLatin1String("mka"))
        return "matroska";
    if (suffix == QLatin1String("webm"))
        return "webm";
    if (suffix == QLatin1String("wav"))
        return "wav";
    return nullptr;
}

int64_t packetUs(const AVPacket* p, const AVStream* s, bool useDts = false)
{
    int64_t ts = useDts ? p->dts : p->pts;
    if (ts == AV_NOPTS_VALUE)
        ts = useDts ? p->pts : p->dts;
    return ts == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : av_rescale_q(ts, s->time_base, detail::kMicrosecondsTb);
}

/// Where stream @p index of @p path starts, after the start of the file.
bool streamStartUs(const QString& path, AVMediaType type, int64_t* us)
{
    QString error;
    const detail::FormatContextPtr in = detail::openInput(path, &error);
    if (!in)
        return false;
    for (unsigned i = 0; i < in->nb_streams; ++i) {
        const AVStream* s = in->streams[i];
        if (s->codecpar->codec_type != type || (s->disposition & AV_DISPOSITION_ATTACHED_PIC))
            continue;
        const int64_t start = s->start_time != AV_NOPTS_VALUE
            ? av_rescale_q(s->start_time, s->time_base, detail::kMicrosecondsTb)
            : detail::originUs(in.get());
        *us = start - detail::originUs(in.get());
        return true;
    }
    return false;
}

QString shiftedTimecode(const AVDictionary* dict, Rational fps, int64_t offsetUs)
{
    const AVDictionaryEntry* e = av_dict_get(dict, "timecode", nullptr, 0);
    if (!e || !e->value || !fps.isValid())
        return {};
    const QString text = QString::fromUtf8(e->value).trimmed();
    const auto frames = timecode::parse(text, fps);
    if (!frames)
        return {};
    return timecode::format(*frames + std::llround(double(offsetUs) * fps.toDouble() / 1e6), fps);
}

} // namespace

bool canTrimSuffix(const QString& fileName)
{
    return muxerFor(QFileInfo(fileName).suffix().toLower()) != nullptr;
}

TrimResult trimFile(const QString& source, const QString& target, int64_t fromUs, int64_t toUs,
    const std::function<bool(double)>& progress)
{
    detail::initFfmpeg();
    const auto whole = [](const QString& why) { return TrimResult {Status::WholeFile, why, 0}; };
    const char* muxer = muxerFor(QFileInfo(source).suffix().toLower());
    if (!muxer)
        return whole(QStringLiteral("this file format cannot be cut without recoding"));
    if (QFileInfo::exists(target))
        return {Status::Failed, QStringLiteral("%1 already exists").arg(target), 0};
    QString error;
    const detail::FormatContextPtr in = detail::openInput(source, &error);
    if (!in)
        return whole(error);
    const int64_t origin = detail::originUs(in.get());
    const int64_t duration = in->duration != AV_NOPTS_VALUE ? in->duration : 0;
    const int video = detail::findVideoStream(in.get());
    if (duration <= 0)
        return whole(QStringLiteral("the length of the file is unknown"));
    fromUs = std::clamp<int64_t>(fromUs, 0, duration);
    toUs = std::clamp<int64_t>(toUs, fromUs, duration);
    if (fromUs < kWorthUs && duration - toUs < kWorthUs)
        return whole(QStringLiteral("all of it is used"));

    detail::PacketPtr packet(av_packet_alloc());
    // The key frame at or before the start; containers seek by decoding time, so step further
    // back until the first picture really is not after it.
    int64_t cutUs = origin + fromUs;
    if (video >= 0) {
        int64_t back = 0;
        for (;;) {
            const int64_t wanted = std::max(origin, origin + fromUs - back);
            if (av_seek_frame(in.get(), -1, wanted, AVSEEK_FLAG_BACKWARD) < 0)
                return whole(QStringLiteral("the file cannot be searched"));
            bool found = false;
            int64_t keyUs = AV_NOPTS_VALUE;
            while (av_read_frame(in.get(), packet.get()) >= 0) {
                if (packet->stream_index == video) {
                    keyUs = packetUs(packet.get(), in->streams[video]);
                    found = (packet->flags & AV_PKT_FLAG_KEY) != 0;
                    av_packet_unref(packet.get());
                    break;
                }
                av_packet_unref(packet.get());
            }
            if (found && keyUs != AV_NOPTS_VALUE && keyUs <= origin + fromUs) {
                cutUs = keyUs;
                break;
            }
            if (wanted <= origin) {
                cutUs = origin; // keep the beginning
                break;
            }
            back = back == 0 ? 1'000'000 : back * 2;
        }
    }
    if (cutUs - origin < kWorthUs && duration - toUs < kWorthUs)
        return whole(QStringLiteral("the key frames are too far apart to cut anything off"));

    AVFormatContext* rawOut = nullptr;
    const QByteArray targetName = QFile::encodeName(target);
    if (avformat_alloc_output_context2(&rawOut, nullptr, muxer, targetName.constData()) < 0 || !rawOut)
        return whole(QStringLiteral("this file format cannot be written"));
    OutputPtr out(rawOut);
    std::vector<int> map(in->nb_streams, -1);
    for (unsigned i = 0; i < in->nb_streams; ++i) {
        const AVStream* from = in->streams[i];
        const AVMediaType type = from->codecpar->codec_type;
        const bool isVideo = int(i) == video;
        if (!isVideo && type != AVMEDIA_TYPE_AUDIO && type != AVMEDIA_TYPE_SUBTITLE)
            continue; // timecode tracks are written again from the tag, other data is left out
        if (!avformat_query_codec(out->oformat, from->codecpar->codec_id, FF_COMPLIANCE_NORMAL)) {
            if (type == AVMEDIA_TYPE_SUBTITLE)
                continue;
            return whole(QStringLiteral("a stream of it cannot be copied into this format"));
        }
        AVStream* to = avformat_new_stream(out.get(), nullptr);
        if (!to || avcodec_parameters_copy(to->codecpar, from->codecpar) < 0)
            return {Status::Failed, QStringLiteral("out of memory"), 0};
        // The codec tag stays (same container in and out: ProRes profiles, "hvc1").
        to->time_base = from->time_base;
        to->disposition = from->disposition;
        to->sample_aspect_ratio = from->sample_aspect_ratio;
        to->avg_frame_rate = from->avg_frame_rate;
        av_dict_copy(&to->metadata, from->metadata, 0);
        map[i] = to->index;
    }
    if (out->nb_streams == 0)
        return whole(QStringLiteral("it has no picture and no sound"));
    av_dict_copy(&out->metadata, in->metadata, 0);
    // The timecode of the new first picture.
    Rational fps {0, 1};
    if (video >= 0) {
        const AVRational r = in->streams[video]->avg_frame_rate;
        if (r.num > 0 && r.den > 0)
            fps = Rational {r.num, r.den};
    }
    const int64_t shift = cutUs - origin;
    QString tc = shiftedTimecode(in->metadata, fps, shift);
    if (video >= 0 && tc.isEmpty())
        tc = shiftedTimecode(in->streams[video]->metadata, fps, shift);
    for (unsigned i = 0; tc.isEmpty() && i < in->nb_streams; ++i)
        tc = shiftedTimecode(in->streams[i]->metadata, fps, shift);
    if (!tc.isEmpty()) {
        av_dict_set(&out->metadata, "timecode", tc.toUtf8().constData(), 0);
        for (unsigned i = 0; i < out->nb_streams; ++i) {
            if (out->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
                av_dict_set(&out->streams[i]->metadata, "timecode", tc.toUtf8().constData(), 0);
            else
                av_dict_set(&out->streams[i]->metadata, "timecode", nullptr, 0);
        }
    }

    const auto fail = [&](Status status, const QString& why) {
        out.reset();
        QFile::remove(target);
        return TrimResult {status, why, 0};
    };
    if (avio_open(&out->pb, targetName.constData(), AVIO_FLAG_WRITE) < 0)
        return fail(Status::Failed, QStringLiteral("Cannot write %1").arg(target));
    if (avformat_write_header(out.get(), nullptr) < 0)
        return fail(Status::WholeFile, QStringLiteral("this file format cannot be written"));
    if (av_seek_frame(in.get(), -1, cutUs, AVSEEK_FLAG_BACKWARD) < 0)
        return fail(Status::WholeFile, QStringLiteral("the file cannot be searched"));

    const int64_t endUs = origin + toUs;
    std::vector<bool> done(in->nb_streams, false);
    std::vector<int64_t> lastDts(out->nb_streams, AV_NOPTS_VALUE);
    int64_t baseUs = AV_NOPTS_VALUE; // source time written as 0
    bool started = video < 0;
    int count = 0;
    // Sound that begins before the key frame is read before it in interleaved files.
    std::vector<detail::PacketPtr> waiting;
    // The stream the offset is read from: the picture, else the first sound.
    int reference = video;
    for (size_t k = 0; reference < 0 && k < map.size(); ++k) {
        if (map[k] >= 0 && in->streams[k]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
            reference = int(k);
    }
    int64_t firstUs = AV_NOPTS_VALUE; // source time of its earliest packet written
    const auto write = [&](AVPacket* p) {
        const AVStream* from = in->streams[p->stream_index];
        if (p->stream_index == reference) {
            const int64_t us = packetUs(p, from);
            if (us != AV_NOPTS_VALUE && (firstUs == AV_NOPTS_VALUE || us < firstUs))
                firstUs = us;
        }
        AVStream* to = out->streams[map[p->stream_index]];
        const int64_t base = av_rescale_q(baseUs, detail::kMicrosecondsTb, from->time_base);
        if (p->pts != AV_NOPTS_VALUE)
            p->pts -= base;
        if (p->dts != AV_NOPTS_VALUE)
            p->dts -= base;
        av_packet_rescale_ts(p, from->time_base, to->time_base);
        p->stream_index = to->index;
        p->pos = -1;
        int64_t& last = lastDts[size_t(to->index)];
        if (p->dts != AV_NOPTS_VALUE && last != AV_NOPTS_VALUE && p->dts <= last)
            p->dts = last + 1;
        if (p->dts != AV_NOPTS_VALUE) {
            last = p->dts;
            if (p->pts != AV_NOPTS_VALUE)
                p->pts = std::max(p->pts, p->dts);
        }
        return av_interleaved_write_frame(out.get(), p) >= 0;
    };
    const QString writeError = QStringLiteral("Cannot write %1").arg(target);
    int readError = 0;
    while ((readError = av_read_frame(in.get(), packet.get())) >= 0) {
        const int i = packet->stream_index;
        if (i < 0 || size_t(i) >= map.size() || map[size_t(i)] < 0 || done[size_t(i)]) {
            av_packet_unref(packet.get());
            continue;
        }
        const AVStream* s = in->streams[i];
        const int64_t pts = packetUs(packet.get(), s);
        const int64_t length = av_rescale_q(packet->duration, s->time_base, detail::kMicrosecondsTb);
        if (i == video) {
            // Every picture up to the end is decoded before the first one that is later.
            if (packetUs(packet.get(), s, true) > endUs) {
                done[size_t(i)] = true;
            } else if (!started) {
                if ((packet->flags & AV_PKT_FLAG_KEY) && pts >= cutUs) {
                    started = true;
                    baseUs = pts;
                    for (const detail::PacketPtr& w : waiting)
                        baseUs = std::min(baseUs, packetUs(w.get(), in->streams[w->stream_index]));
                    if (!write(packet.get()))
                        return fail(Status::Failed, writeError);
                    for (const detail::PacketPtr& w : waiting) {
                        if (!write(w.get()))
                            return fail(Status::Failed, writeError);
                    }
                    waiting.clear();
                }
            } else if (pts == AV_NOPTS_VALUE || pts >= cutUs) {
                // (Pictures shown before the key frame belong to the part that was cut off.)
                if (!write(packet.get()))
                    return fail(Status::Failed, writeError);
            }
        } else if (pts != AV_NOPTS_VALUE && pts > endUs) {
            done[size_t(i)] = true;
        } else if (pts != AV_NOPTS_VALUE && pts + length > cutUs) {
            if (!started) {
                detail::PacketPtr copy(av_packet_clone(packet.get()));
                if (copy)
                    waiting.push_back(std::move(copy));
            } else {
                if (baseUs == AV_NOPTS_VALUE)
                    baseUs = pts;
                if (!write(packet.get()))
                    return fail(Status::Failed, writeError);
            }
        }
        av_packet_unref(packet.get());
        if (progress && (++count % 64) == 0 && pts != AV_NOPTS_VALUE) {
            const double part = double(pts - cutUs) / double(std::max<int64_t>(1, endUs - cutUs));
            if (!progress(std::clamp(part, 0.0, 1.0)))
                return fail(Status::Cancelled, QStringLiteral("Cancelled"));
        }
        bool all = true;
        for (size_t k = 0; k < map.size(); ++k) {
            // Sparse subtitle streams do not hold the end back.
            if (map[k] >= 0 && !done[k]
                && in->streams[k]->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE)
                all = false;
        }
        if (all)
            break;
    }
    if (readError < 0 && readError != AVERROR_EOF)
        return fail(Status::Failed, QStringLiteral("Cannot read %1").arg(source));
    if (firstUs == AV_NOPTS_VALUE)
        return fail(Status::WholeFile, QStringLiteral("no key frame was found"));
    if (av_write_trailer(out.get()) < 0 || (out->pb && out->pb->error < 0))
        return fail(Status::Failed, writeError);
    if (avio_closep(&out->pb) < 0)
        return fail(Status::Failed, writeError);
    out.reset();

    // Read the offset off the written file (muxers move timestamps in their own ways).
    const AVMediaType type = video >= 0 ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO;
    int64_t writtenStart = 0;
    if (!streamStartUs(target, type, &writtenStart))
        return fail(Status::WholeFile, QStringLiteral("the cut file cannot be read"));
    TrimResult result;
    result.status = Status::Trimmed;
    result.offsetUs = firstUs - origin - writtenStart;
    return result;
}

} // namespace kk::media
