// TimelineSpeech — Timeline > Create Subtitles from Audio (spec 227; Optional AI): mixes the
// timeline's audio as it is heard and exported (the In / Out range, else the whole timeline),
// hands it to a SpeechRecognizer, splits the speech into captions that read well and puts them
// on subtitle tracks (one undo step). The work is split in steps so tests can run each with a
// stand-in recognizer and the dialog can run the long ones on a worker thread.
#pragma once

#include "core/Subtitles.h"
#include "transcribe/SpeechRecognizer.h"
#include "transcribe/SubtitleSplit.h"

#include <atomic>
#include <functional>
#include <vector>

namespace kk {
class Project;
}

namespace kk::transcribe {

struct SubtitleRequest
{
    RecognizeOptions recognize;
    SplitOptions split;
    int subtitleTrack = 0; ///< first subtitle track (0 = ST1) the captions go on
};

struct SubtitleOutcome
{
    bool ok = false;
    bool cancelled = false;
    QString error;
    QVector<SubtitleCue> cues; ///< timed from the start of the range
    int64_t startFrame = 0; ///< timeline frame of the range start
    QString language; ///< detected or chosen language
    bool noSpeech = false; ///< the recogniser heard nothing
};

/// The mix of the range [@p firstFrame, @p endFrame) of the timeline of @p project as mono 16 kHz
/// float, through the real mixer. @p progress gets 0..1; @p cancel is polled. Empty on failure or
/// cancel (check @p cancel).
[[nodiscard]] std::vector<float> mixToSpeechInput(Project& project, int64_t firstFrame,
    int64_t endFrame, const std::atomic<bool>* cancel, const std::function<void(double)>& progress);

/// 48 kHz interleaved stereo to 16 kHz mono: channels averaged, then every 3 samples averaged
/// after a short low-pass (a 3-tap triangle), enough to keep speech clean for recognition.
[[nodiscard]] std::vector<float> downmixTo16kMono(const float* stereo48k, int64_t frames);

/// Runs the whole job on the calling thread: mix, recognise, split. Does not touch the project.
/// @p progress gets 0..100 over both phases (mixing counts 0..30).
[[nodiscard]] SubtitleOutcome makeCues(Project& project, SpeechRecognizer& recognizer,
    const SubtitleRequest& request, const std::atomic<bool>* cancel,
    const std::function<void(int percent)>& progress);

/// Puts the captions of @p outcome on the timeline (GUI thread; one undo step "Create Subtitles
/// from Audio"): on subtitle track @p request.subtitleTrack and, for overlapping cues, the tracks
/// above; missing tracks are created. Returns the number of captions added (0: nothing changed).
int placeCaptions(Project& project, const SubtitleOutcome& outcome, const SubtitleRequest& request);

} // namespace kk::transcribe
