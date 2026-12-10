// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/TransitionTrim.h"

#include "core/EditBehaviour.h"

#include <utility>
#include <vector>

namespace kk::transitiontrim {

namespace {
// One entry per installer (several timeline panels); the most recent one asks.
std::vector<std::pair<const void*, Prompt>> g_prompts;
} // namespace

void clearPrompt(const void* owner)
{
    std::erase_if(g_prompts, [owner](const auto& e) { return e.first == owner; });
}

void setPrompt(const void* owner, Prompt prompt)
{
    clearPrompt(owner);
    if (prompt)
        g_prompts.emplace_back(owner, std::move(prompt));
}

HandleChoice choose(bool anyMissing)
{
    if (!anyMissing || !EditBehaviour::limitTransitionsByHandles())
        return HandleChoice::AddAnyway;
    if (!EditBehaviour::askBeforeTrimmingForTransition())
        return HandleChoice::TrimClips;
    return g_prompts.empty() ? HandleChoice::AddAnyway : g_prompts.back().second();
}

} // namespace kk::transitiontrim
