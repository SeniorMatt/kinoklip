// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/Checksum.h"

#include "pack/Crc32.h"

#include <QCryptographicHash>
#include <QFile>

#include <algorithm>
#include <array>
#include <vector>

namespace kk::clone {

namespace {

constexpr Checksum kAll[] = {Checksum::Md5, Checksum::Sha1, Checksum::Sha256, Checksum::Crc32,
    Checksum::XxHash64, Checksum::C4};

/// The C4 ID of a SHA-512 digest: the number in base 58, 88 digits behind "c4".
QString c4Id(const QByteArray& digest)
{
    static constexpr char alphabet[] = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    std::array<unsigned char, 64> number {};
    for (int i = 0; i < 64 && i < digest.size(); ++i)
        number[size_t(i)] = static_cast<unsigned char>(digest.at(i));
    QString id(90, QLatin1Char('1')); // '1' is the zero digit
    id[0] = QLatin1Char('c');
    id[1] = QLatin1Char('4');
    for (int pos = 89; pos >= 2; --pos) {
        unsigned rest = 0;
        for (unsigned char& byte : number) {
            const unsigned value = rest * 256 + byte;
            byte = static_cast<unsigned char>(value / 58);
            rest = value % 58;
        }
        id[pos] = QLatin1Char(alphabet[rest]);
    }
    return id;
}

} // namespace

QString checksumName(Checksum c)
{
    switch (c) {
    case Checksum::Md5:
        return QStringLiteral("MD5");
    case Checksum::Sha1:
        return QStringLiteral("SHA-1");
    case Checksum::Sha256:
        return QStringLiteral("SHA-256");
    case Checksum::Crc32:
        return QStringLiteral("CRC-32");
    case Checksum::XxHash64:
        return QStringLiteral("xxHash64");
    case Checksum::C4:
        return QStringLiteral("C4");
    }
    return {};
}

QString checksumSuffix(Checksum c)
{
    switch (c) {
    case Checksum::Md5:
        return QStringLiteral("md5");
    case Checksum::Sha1:
        return QStringLiteral("sha1");
    case Checksum::Sha256:
        return QStringLiteral("sha256");
    case Checksum::Crc32:
        return QStringLiteral("crc32");
    case Checksum::XxHash64:
        return QStringLiteral("xxh64");
    case Checksum::C4:
        return QStringLiteral("c4");
    }
    return {};
}

bool parseChecksum(const QString& text, Checksum& out)
{
    QString t = text.trimmed().toLower().remove(QLatin1Char('-'));
    if (t == QLatin1String("xxhash64") || t == QLatin1String("xxhash"))
        t = QStringLiteral("xxh64");
    for (Checksum c : kAll) {
        if (t == checksumSuffix(c)) {
            out = c;
            return true;
        }
    }
    return false;
}

QByteArray digestBytes(Checksum c, const QString& text)
{
    if (c != Checksum::C4)
        return QByteArray::fromHex(text.toLatin1());
    static const QString alphabet
        = QStringLiteral("123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz");
    QByteArray number(64, 0);
    for (qsizetype i = 2; i < text.size(); ++i) { // after "c4"
        unsigned carry = unsigned(std::max<qsizetype>(alphabet.indexOf(text.at(i)), 0));
        for (int pos = 63; pos >= 0; --pos) {
            const unsigned value = unsigned(static_cast<unsigned char>(number.at(pos))) * 58 + carry;
            number[pos] = char(value & 0xff);
            carry = value >> 8;
        }
    }
    return number;
}

bool usableInMhl(Checksum c)
{
    return c != Checksum::Sha256 && c != Checksum::Crc32;
}

Hasher::Hasher(Checksum c)
    : m_type(c)
{
    if (c == Checksum::Md5)
        m_hash = std::make_unique<QCryptographicHash>(QCryptographicHash::Md5);
    else if (c == Checksum::Sha1)
        m_hash = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha1);
    else if (c == Checksum::Sha256)
        m_hash = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
    else if (c == Checksum::C4)
        m_hash = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha512);
}

Hasher::~Hasher() = default;
Hasher::Hasher(Hasher&&) noexcept = default;

void Hasher::add(const char* data, qint64 size)
{
    if (m_hash)
        m_hash->addData(QByteArrayView(data, size));
    else if (m_type == Checksum::XxHash64)
        m_xx.add(data, size_t(size));
    else
        m_crc = pack::crc32Update(m_crc, data, size_t(size));
}

QString Hasher::text() const
{
    if (m_type == Checksum::C4)
        return c4Id(m_hash->result());
    if (m_hash)
        return QString::fromLatin1(m_hash->result().toHex());
    if (m_type == Checksum::XxHash64)
        return QStringLiteral("%1").arg(qulonglong(m_xx.digest()), 16, 16, QLatin1Char('0'));
    return QStringLiteral("%1").arg(m_crc, 8, 16, QLatin1Char('0'));
}

QStringList fileChecksums(const QString& path, const QList<Checksum>& types, const BlockDone& block)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    std::vector<Hasher> hashers;
    for (Checksum c : types)
        hashers.emplace_back(c);
    QByteArray buf(4 * 1024 * 1024, Qt::Uninitialized);
    for (;;) {
        const qint64 n = f.read(buf.data(), buf.size());
        if (n < 0)
            return {};
        if (n == 0)
            break;
        for (Hasher& h : hashers)
            h.add(buf.constData(), n);
        if (block && !block(n))
            return {};
    }
    QStringList out;
    for (const Hasher& h : hashers)
        out << h.text();
    return out;
}

QString fileChecksum(const QString& path, Checksum c)
{
    const QStringList sums = fileChecksums(path, {c});
    return sums.isEmpty() ? QString() : sums.first();
}

} // namespace kk::clone
