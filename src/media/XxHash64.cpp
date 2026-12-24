// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/XxHash64.h"

#include <QtEndian>

#include <algorithm>
#include <bit>
#include <cstring>

namespace kk {

namespace {

constexpr uint64_t kPrime1 = 0x9E3779B185EBCA87ULL;
constexpr uint64_t kPrime2 = 0xC2B2AE3D27D4EB4FULL;
constexpr uint64_t kPrime3 = 0x165667B19E3779F9ULL;
constexpr uint64_t kPrime4 = 0x85EBCA77C2B2AE63ULL;
constexpr uint64_t kPrime5 = 0x27D4EB2F165667C5ULL;

uint64_t lane(const unsigned char* p)
{
    return qFromLittleEndian<quint64>(p);
}

uint64_t mixLane(uint64_t acc, uint64_t input)
{
    return std::rotl(acc + input * kPrime2, 31) * kPrime1;
}

void stripe(uint64_t (&acc)[4], const unsigned char* p)
{
    for (int i = 0; i < 4; ++i)
        acc[i] = mixLane(acc[i], lane(p + 8 * i));
}

} // namespace

XxHash64::XxHash64(uint64_t seed)
    : m_acc {seed + kPrime1 + kPrime2, seed + kPrime2, seed, seed - kPrime1}
    , m_seed(seed)
{
}

void XxHash64::add(const void* data, size_t size)
{
    const auto* p = static_cast<const unsigned char*>(data);
    m_total += size;
    if (m_used > 0) {
        const size_t take = std::min(size, sizeof(m_tail) - m_used);
        std::memcpy(m_tail + m_used, p, take);
        m_used += take;
        p += take;
        size -= take;
        if (m_used < sizeof(m_tail))
            return;
        stripe(m_acc, m_tail);
        m_used = 0;
    }
    for (; size >= sizeof(m_tail); p += sizeof(m_tail), size -= sizeof(m_tail))
        stripe(m_acc, p);
    if (size > 0) {
        std::memcpy(m_tail, p, size);
        m_used = size;
    }
}

uint64_t XxHash64::digest() const
{
    uint64_t h = m_seed + kPrime5;
    if (m_total >= 32) {
        h = std::rotl(m_acc[0], 1) + std::rotl(m_acc[1], 7) + std::rotl(m_acc[2], 12)
            + std::rotl(m_acc[3], 18);
        for (uint64_t acc : m_acc)
            h = (h ^ mixLane(0, acc)) * kPrime1 + kPrime4;
    }
    h += m_total;
    const unsigned char* p = m_tail;
    size_t left = m_used;
    for (; left >= 8; p += 8, left -= 8)
        h = std::rotl(h ^ mixLane(0, lane(p)), 27) * kPrime1 + kPrime4;
    if (left >= 4) {
        h = std::rotl(h ^ (uint64_t(qFromLittleEndian<quint32>(p)) * kPrime1), 23) * kPrime2
            + kPrime3;
        p += 4;
        left -= 4;
    }
    for (; left > 0; ++p, --left)
        h = std::rotl(h ^ (*p * kPrime5), 11) * kPrime1;
    h ^= h >> 33;
    h *= kPrime2;
    h ^= h >> 29;
    h *= kPrime3;
    h ^= h >> 32;
    return h;
}

} // namespace kk
