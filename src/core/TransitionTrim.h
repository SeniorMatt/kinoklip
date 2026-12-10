// SPDX-License-Identifier: GPL-3.0-or-later
// TransitionTrim: what to do when a transition needs more media than the clips have (#45,
// spec 257). Resolve asks "Insufficient handles ... Trim Clips / Cancel"; the preference
// "Transitions without enough media use freeze frames" keeps the clips and holds frames instead.
#pragma once

#include <functional>

namespace kk {

/// Answer to the insufficient-handles question.
enum class HandleChoice {
    Cancel, ///< add nothing
    TrimClips, ///< ripple-trim the clips at the cut so the media covers the transition
    AddAnyway ///< keep the length; missing frames repeat the edge frame (freeze frames)
};

namespace transitiontrim {

using Prompt = std::function<HandleChoice()>;

/// Installs the question the user is asked (the timeline panel's dialog). @p owner identifies the
/// installer so clearPrompt() only removes its own. Without a prompt (scripts, tests) nothing is
/// asked and the frames are held.
void setPrompt(const void* owner, Prompt prompt);
void clearPrompt(const void* owner);

/// What to do for edits that @p anyMissing media: AddAnyway when none is missing or the freeze
/// preference is on; TrimClips when "don't ask again" is set; otherwise the prompt's answer
/// (asked once, however many edits are added).
[[nodiscard]] HandleChoice choose(bool anyMissing);

} // namespace transitiontrim
} // namespace kk
