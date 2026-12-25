// SPDX-License-Identifier: GPL-3.0-or-later
// Checksum — the checksum types of the Clone Tool and of ASC MHL, one streaming hasher for all
// of them, and the hash of a file.
#pragma once

#include "media/XxHash64.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

class QCryptographicHash;

namespace kk::clone {

enum class Checksum {
    Md5,
    Sha1,
    Sha256,
    Crc32,
    XxHash64,
    C4 ///< the C4 ID (SMPTE ST 2114): SHA-512 written in base 58, "c4..."
};

/// "MD5", "SHA-1", ..., "xxHash64", "C4" (the list in the dialog).
[[nodiscard]] QString checksumName(Checksum c);
/// The list file suffix and ASC MHL element name: "md5", "sha1", "sha256", "crc32", "xxh64", "c4".
[[nodiscard]] QString checksumSuffix(Checksum c);
/// The command line spelling (a suffix, "SHA-256" or "xxhash64"); false when unknown.
[[nodiscard]] bool parseChecksum(const QString& text, Checksum& out);
/// The bytes of a checksum's text form (hex, or the base 58 of a C4 ID).
[[nodiscard]] QByteArray digestBytes(Checksum c, const QString& text);
/// ASC MHL knows these: xxHash64, MD5, SHA-1 and C4.
[[nodiscard]] bool usableInMhl(Checksum c);

/// One running checksum of any of the types.
class Hasher
{
public:
    explicit Hasher(Checksum c);
    ~Hasher();
    Hasher(Hasher&&) noexcept;
    Hasher(const Hasher&) = delete;
    void add(const char* data, qint64 size);
    /// Lower-case hex; the C4 ID for C4. Call once, after the last add().
    [[nodiscard]] QString text() const;

private:
    Checksum m_type;
    std::unique_ptr<QCryptographicHash> m_hash;
    XxHash64 m_xx;
    uint32_t m_crc = 0;
};

/// Called with the size of each block read; return false to stop.
using BlockDone = std::function<bool(qint64 bytes)>;

/// Reads the file once and returns one checksum per entry of @p types; empty when the file cannot
/// be read or @p block stopped it.
[[nodiscard]] QStringList fileChecksums(
    const QString& path, const QList<Checksum>& types, const BlockDone& block = {});

/// The checksum of a file, empty when it cannot be read.
[[nodiscard]] QString fileChecksum(const QString& path, Checksum c);

} // namespace kk::clone
