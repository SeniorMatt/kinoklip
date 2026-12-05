// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/TimelineSpeech.h"

#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "render/AudioMixer.h"
#include "render/AudioNormalize.h"

#include <QCoreApplication>

#include <algorithm>

namespace kk::transcribe {

std::vector<float> downmixTo16kMono(const float* stereo, int64_t frames)
{
    std::vector<float> out;
    out.reserve(size_t(frames / 3) + 1);
    // Mono first, then a [1 2 1] / 4 low-pass and a decimation by 3 (48 000 / 16 000). Speech
    // energy sits well below 8 kHz; the triangle takes the worst of the aliasing.
    auto mono = [&](int64_t i) {
        i = std::clamp<int64_t>(i, 0, frames - 1);
        return 0.5f * (stereo[2 * i] + stereo[2 * i + 1]);
    };
    for (int64_t i = 1; i < frames; i += 3)
        out.push_back(0.25f * mono(i - 1) + 0.5f * mono(i) + 0.25f * mono(i + 1));
    return out;
}

std::vector<float> mixToSpeechInput(Project& project, int64_t firstFrame, int64_t endFrame,
    const std::atomic<bool>* cancel, const std::function<void(double)>& progress)
{
    std::vector<float> out;
    const std::shared_ptr<const TimelineData> snapshot = project.timeline()->snapshot();
    const TimelineData& timeline = *snapshot;
    if (!timeline.fps.isValid() || endFrame <= firstFrame)
        return out;
    AudioMixer mixer;
    mixer.setMediaPaths(makeMediaPathMap(project.mediaPool()->state()));
    const int64_t firstSample = framesToSamples48k(firstFrame, timeline.fps);
    const int64_t total = framesToSamples48k(endFrame, timeline.fps) - firstSample;
    constexpr int kBlock = AudioMixer::kSampleRate; // one second per call
    std::vector<float> block(size_t(kBlock) * AudioMixer::kChannels);
    out.reserve(size_t(total / 3) + 1);
    for (int64_t at = 0; at < total; at += kBlock) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            return {};
        const int frames = int(std::min<int64_t>(kBlock, total - at));
        mixer.mix(timeline, firstSample + at, frames, block.data());
        // The decimation phase restarts every block: blocks are multiples of 3 samples long.
        const std::vector<float> part = downmixTo16kMono(block.data(), frames);
        out.insert(out.end(), part.begin(), part.end());
        if (progress)
            progress(double(at + frames) / double(std::max<int64_t>(1, total)));
    }
    return out;
}

SubtitleOutcome makeCues(Project& project, SpeechRecognizer& recognizer,
    const SubtitleRequest& request, const std::atomic<bool>* cancel,
    const std::function<void(int)>& progress)
{
    SubtitleOutcome outcome;
    const std::shared_ptr<const TimelineData> snapshot = project.timeline()->snapshot();
    const auto [first, end] = audionorm::mixRange(*snapshot);
    if (!snapshot->fps.isValid() || end <= first) {
        outcome.error = QCoreApplication::translate(
            "kk::transcribe", "The timeline has no audio to turn into subtitles.");
        return outcome;
    }
    outcome.startFrame = first;
    std::vector<float> pcm = mixToSpeechInput(project, first, end, cancel, [&](double f) {
        if (progress)
            progress(int(f * 30.0));
    });
    if (cancel && cancel->load()) {
        outcome.cancelled = true;
        return outcome;
    }
    // Silence all through: nothing to recognise (and Whisper would invent words).
    float peak = 0.0f;
    for (const float s : pcm)
        peak = std::max(peak, std::abs(s));
    if (pcm.empty() || peak < 1e-4f) {
        outcome.ok = true;
        outcome.noSpeech = true;
        return outcome;
    }
    RecognizeResult heard;
    QString error;
    const bool ok = recognizer.recognize(
        pcm, request.recognize,
        [&](int p) {
            if (progress)
                progress(30 + p * 70 / 100);
        },
        cancel, &heard, &error);
    if (!ok) {
        outcome.error = error;
        return outcome;
    }
    outcome.cancelled = cancel && cancel->load();
    outcome.language
        = heard.detectedLanguage.isEmpty() ? request.recognize.language : heard.detectedLanguage;
    outcome.cues = splitIntoCues(heard.segments, request.split);
    outcome.noSpeech = outcome.cues.isEmpty();
    outcome.ok = true;
    return outcome;
}

int placeCaptions(Project& project, const SubtitleOutcome& outcome, const SubtitleRequest& request)
{
    if (outcome.cues.isEmpty())
        return 0;
    project.beginEdit(QCoreApplication::translate("kk::transcribe", "Create Subtitles from Audio"));
    TimelineData& data = project.timeline()->mutableData();
    const QVector<subtitles::PlacedCaption> placed
        = subtitles::captionsFromCues(outcome.cues, data.fps, outcome.startFrame);
    QVector<editops::PlacedClip> group;
    int highest = 0;
    for (const subtitles::PlacedCaption& c : placed) {
        group.append({TrackRef {TrackType::Subtitle, request.subtitleTrack + c.lane}, c.clip});
        highest = std::max(highest, request.subtitleTrack + c.lane);
    }
    while (int(data.subtitleTracks.size()) <= highest)
        editops::addTrack(data, TrackType::Subtitle);
    const QVector<quint64> ids = editops::overwriteClips(data, group);
    if (ids.isEmpty()) {
        project.cancelEdit();
        return 0;
    }
    project.endEdit();
    return int(ids.size());
}

} // namespace kk::transcribe
