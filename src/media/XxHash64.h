// SPDX-License-Identifier: GPL-3.0-or-later
// XxHash64 — the 64-bit xxHash (XXH64), a fast non-cryptographic checksum used on film sets for
// proving camera-card copies. Written from the public algorithm description
// (https://github.com/Cyan4973/xxHash/blob/dev/doc/xxhash_spec.md); no code was taken.
#pragma once

#include <cstddef>
#include <cstdint>

namespace kk {

/// Streaming XXH64. add() any number of times, then digest(); the split does not matter.
class XxHash64
{
public:
    explicit XxHash64(uint64_t seed = 0);
    void add(const void* data, size_t size);
    [[nodiscard]] uint64_t digest() const;

private:
    uint64_t m_acc[4] = {};
    uint64_t m_seed = 0;
    uint64_t m_total = 0;
    unsigned char m_tail[32] = {}; ///< bytes waiting for a full 32-byte stripe
    size_t m_used = 0;
};

} // namespace kk
