// SPDX-License-Identifier: GPL-3.0-or-later
// Sam2Memory — the memory bank of the SAM 2.1 video tracker (spec 353): what the model
// remembers of earlier frames, laid out as its memory attention graph expects it. The outlined
// frame is always kept; of the followed frames the last six go in as pictures and the last
// fifteen as "object pointers" (a short description of the subject). Pure data, no runtime, so
// the layout is tested without a model.
#pragma once

#include <array>
#include <deque>
#include <functional>
#include <vector>

namespace kk::magicmask {

inline constexpr int kSam2MemoryChannels = 64; ///< values per memory token
inline constexpr int kSam2PointerSize = 256; ///< one object pointer: 4 tokens of 64
inline constexpr int kSam2MemoryFrames = 7; ///< the outlined frame and six followed ones
inline constexpr int kSam2Pointers = 16; ///< the outlined frame's and fifteen followed ones

/// What the model remembers of one frame.
struct Sam2Frame
{
    std::vector<float> tokens; ///< tokensPerFrame x 64
    std::vector<float> positions; ///< tokensPerFrame x 64
    std::array<float, kSam2PointerSize> pointer {};
};

class Sam2Memory
{
public:
    /// @p tokensPerFrame: the feature map's cells (32 x 32 for the 512 px model).
    /// @p temporal: the model's temporal position table, 7 rows of 64.
    Sam2Memory(int tokensPerFrame, std::vector<float> temporal);

    /// Forgets everything and remembers @p frame as the outlined one.
    void start(Sam2Frame frame);
    /// Remembers a followed frame.
    void add(Sam2Frame frame);
    [[nodiscard]] bool isEmpty() const { return m_first.tokens.empty(); }
    /// Rows of the assembled memory: seven frames and sixteen pointers of four tokens.
    [[nodiscard]] int rows() const
    {
        return kSam2MemoryFrames * m_tokens + kSam2Pointers * 4;
    }

    /// The frame distances (1 = the previous frame) of the sixteen pointers, scaled to 0..1 as
    /// the model's pointer position graph takes them.
    [[nodiscard]] std::vector<float> pointerDistances() const;
    /// Fills @p memory and @p positions (rows x 64). @p pointerPositions: 16 x 64, the graph's
    /// answer to pointerDistances(). False if nothing is remembered or a size is wrong.
    [[nodiscard]] bool assemble(const std::vector<float>& pointerPositions,
        std::vector<float>& memory, std::vector<float>& positions) const;

private:
    /// The frames of the pointer list with their distances, padded to sixteen.
    [[nodiscard]] std::vector<std::pair<const Sam2Frame*, int>> pointerFrames() const;

    int m_tokens;
    std::vector<float> m_temporal;
    Sam2Frame m_first;
    std::deque<Sam2Frame> m_recent; ///< oldest first, at most fifteen
    int m_followed = 0; ///< frames since the outlined one
};

} // namespace kk::magicmask
