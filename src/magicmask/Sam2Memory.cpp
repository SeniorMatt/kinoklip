// SPDX-License-Identifier: GPL-3.0-or-later
#include "magicmask/Sam2Memory.h"

#include <algorithm>

namespace kk::magicmask {

Sam2Memory::Sam2Memory(int tokensPerFrame, std::vector<float> temporal)
    : m_tokens(tokensPerFrame)
    , m_temporal(std::move(temporal))
{
    m_temporal.resize(size_t(kSam2MemoryFrames) * kSam2MemoryChannels, 0.0f);
}

void Sam2Memory::start(Sam2Frame frame)
{
    m_first = std::move(frame);
    m_recent.clear();
    m_followed = 0;
}

void Sam2Memory::add(Sam2Frame frame)
{
    m_recent.push_back(std::move(frame));
    ++m_followed;
    while (int(m_recent.size()) > kSam2Pointers - 1)
        m_recent.pop_front();
}

std::vector<std::pair<const Sam2Frame*, int>> Sam2Memory::pointerFrames() const
{
    std::vector<std::pair<const Sam2Frame*, int>> out;
    // The outlined frame's distance is counted from the frame being looked at.
    out.emplace_back(&m_first, m_followed + 1);
    int distance = 1;
    for (auto it = m_recent.rbegin(); it != m_recent.rend(); ++it)
        out.emplace_back(&*it, distance++);
    while (int(out.size()) < kSam2Pointers)
        out.push_back(out.back());
    return out;
}

std::vector<float> Sam2Memory::pointerDistances() const
{
    std::vector<float> out;
    for (const auto& [frame, distance] : pointerFrames())
        out.push_back(float(std::min(distance, kSam2Pointers - 1)) / float(kSam2Pointers - 1));
    return out;
}

bool Sam2Memory::assemble(const std::vector<float>& pointerPositions, std::vector<float>& memory,
    std::vector<float>& positions) const
{
    constexpr int C = kSam2MemoryChannels;
    const size_t frameValues = size_t(m_tokens) * C;
    if (isEmpty() || pointerPositions.size() != size_t(kSam2Pointers) * C)
        return false;
    memory.resize(size_t(rows()) * C);
    positions.resize(memory.size());
    size_t at = 0;
    auto put = [&](const Sam2Frame& f, int row) {
        std::copy(f.tokens.begin(), f.tokens.end(), memory.begin() + at);
        const float* t = m_temporal.data() + size_t(row) * C;
        for (size_t i = 0; i < frameValues; ++i)
            positions[at + i] = f.positions[i] + t[i % C];
        at += frameValues;
    };
    for (const Sam2Frame* f : {&m_first})
        if (f->tokens.size() != frameValues || f->positions.size() != frameValues)
            return false;
    put(m_first, kSam2MemoryFrames - 1);
    // Six followed frames, oldest first; with fewer the newest is repeated (with none yet, the
    // outlined one stands in).
    constexpr int kSlots = kSam2MemoryFrames - 1;
    const int count = int(m_recent.size());
    const int begin = std::max(0, count - kSlots);
    for (int slot = 0; slot < kSlots; ++slot) {
        const Sam2Frame& f
            = count == 0 ? m_first : m_recent[size_t(std::min(begin + slot, count - 1))];
        if (f.tokens.size() != frameValues || f.positions.size() != frameValues)
            return false;
        put(f, kSlots - 1 - slot);
    }
    const auto pointers = pointerFrames();
    for (int p = 0; p < kSam2Pointers; ++p) {
        std::copy(pointers[size_t(p)].first->pointer.begin(),
            pointers[size_t(p)].first->pointer.end(), memory.begin() + at);
        for (int token = 0; token < 4; ++token)
            std::copy_n(pointerPositions.begin() + size_t(p) * C, C,
                positions.begin() + at + size_t(token) * C);
        at += kSam2PointerSize;
    }
    return true;
}

} // namespace kk::magicmask
