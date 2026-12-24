// SPDX-License-Identifier: GPL-3.0-or-later
// ElasticWave — warp points on audio clips (spec 386): each point pins a moment of the sound to a
// place on the timeline; dragging it stretches the sound on one side and squeezes it on the other.
// A warp point is a speed point of the clip's retime curve (core/Retime.h) whose segments stay
// straight, played with pitch correction, so playback, export, trimming and saving are those of
// retimed clips. Only the clip itself is changed, never a linked video clip.
#pragma once

#include "core/TimelineData.h"

#include <cstdint>
#include <vector>

namespace kk::elastic {

/// The slowest and fastest a stretch between two warp points may get (time stretch quality).
inline constexpr double kMinSpeed = 0.25;
inline constexpr double kMaxSpeed = 4.0;

/// True if clip @p clipId can take warp points: a sound clip on an unlocked audio track.
[[nodiscard]] bool canWarp(const TimelineData& data, quint64 clipId);
/// Adds a warp point at timeline frame @p frame (strictly inside the clip); nothing moves and the
/// sound stays as it was. Turns pitch correction on. False if refused or one is there already.
bool addWarpPoint(TimelineData& data, quint64 clipId, int64_t frame);
/// Moves the warp point at clip-local @p pointLocal by @p deltaFrames: the sound at the point
/// goes with it, the neighbouring points (or the clip's ends) stay, the clip keeps its length.
/// Each side stays between kMinSpeed and kMaxSpeed. Returns the frames really moved.
int64_t moveWarpPoint(TimelineData& data, quint64 clipId, int64_t pointLocal, int64_t deltaFrames);
/// Removes the warp point at clip-local @p pointLocal: one straight stretch from the point before
/// to the one after. Returns whether anything changed.
bool removeWarpPoint(TimelineData& data, quint64 clipId, int64_t pointLocal);
/// Removes every warp point of the clip.
bool clearWarpPoints(TimelineData& data, quint64 clipId);

/// The clip-local (fractional) frame at which a forward playing @p clip sounds source time
/// @p sourceUs, or -1 outside the clip.
[[nodiscard]] double localFrameOfSource(const ClipData& clip, double sourceUs, Rational fps);

/// The attacks in a peak envelope (one value 0..1 per 5 ms): indices where the level jumps well
/// above what came just before, at least 80 ms apart. Snapping targets for warp points.
[[nodiscard]] std::vector<int> findTransients(const float* peaks, int count);

} // namespace kk::elastic
