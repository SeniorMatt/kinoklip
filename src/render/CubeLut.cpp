// SPDX-License-Identifier: GPL-3.0-or-later
// CubeLut implementation: the .cube parser, interpolation and the file cache.
#include "render/CubeLut.h"

#include "core/FilmLooks.h"

#include "media/MediaSource.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMutex>

#include <algorithm>
#include <cmath>

namespace kk::render {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::CubeLut", text);
}

/// Largest .cube file read (a 129³ table as text is about 60 MB).
constexpr qint64 kMaxFileBytes = 128LL << 20;
/// How long a cached LUT is trusted before its file identity is checked again.
constexpr qint64 kRecheckMs = 500;
/// Cached LUT files.
constexpr int kMaxCached = 8;

/// Parses up to three floats from a whitespace-separated line.
int parseFloats(const QByteArray& line, float* out, int max)
{
    int n = 0;
    qsizetype i = 0;
    const qsizetype len = line.size();
    while (i < len && n <= max) {
        while (i < len && (line[i] == ' ' || line[i] == '\t'))
            ++i;
        if (i >= len)
            break;
        qsizetype j = i;
        while (j < len && line[j] != ' ' && line[j] != '\t')
            ++j;
        if (n == max)
            return max + 1; // too many values
        bool ok = false;
        const float v = line.mid(i, j - i).toFloat(&ok);
        if (!ok || !std::isfinite(v))
            return -1;
        out[n++] = v;
        i = j;
    }
    return n;
}

} // namespace

namespace {

/// The text of a .cube file as UTF-8 without a byte order mark: camera and grading tools on
/// Windows write UTF-8 with a BOM or UTF-16, and a BOM in front of the first keyword used to
/// make the whole file unreadable.
QByteArray plainText(const QByteArray& rawBytes)
{
    // Some Windows tools end the file with a Ctrl-Z mark or pad it with NUL bytes.
    QByteArray bytes = rawBytes;
    const bool wide = bytes.size() >= 2 && (uchar(bytes[0]) == 0xFF || uchar(bytes[0]) == 0xFE);
    while (!wide && !bytes.isEmpty() && (bytes.back() == '\x1a' || bytes.back() == '\0'))
        bytes.chop(1);
    if (bytes.startsWith("\xEF\xBB\xBF"))
        return bytes.mid(3);
    if (bytes.size() >= 2 && ((uchar(bytes[0]) == 0xFF && uchar(bytes[1]) == 0xFE)
            || (uchar(bytes[0]) == 0xFE && uchar(bytes[1]) == 0xFF))) {
        const bool little = uchar(bytes[0]) == 0xFF;
        QByteArray out;
        out.reserve(bytes.size() / 2);
        for (qsizetype i = 2; i + 1 < bytes.size(); i += 2) {
            const uchar lo = uchar(bytes[little ? i : i + 1]);
            const uchar hi = uchar(bytes[little ? i + 1 : i]);
            out.append(hi == 0 ? char(lo) : '?'); // the table is ASCII; a title may not be
        }
        return out;
    }
    return bytes;
}

} // namespace

void CubeLut::set3d(int size, const QVector<float>& data, const QString& title)
{
    *this = CubeLut();
    m_title = title;
    m_size3d = size;
    m_data = data;
}

bool CubeLut::parse(const QByteArray& rawText, QString* error)
{
    auto fail = [&](const QString& why) {
        if (error)
            *error = why;
        m_data.clear();
        m_size1d = m_size3d = 0;
        return false;
    };
    m_data.clear();
    m_size1d = m_size3d = 0;
    const QByteArray text = plainText(rawText);
    QVector<float> rows; // every table row: the 1D shaper first when there is one, then the 3D table
    qsizetype expected1 = 0, expected3 = 0;
    int lineNumber = 0;
    // Lines end with LF, CRLF or (old Mac files) CR alone.
    qsizetype from = 0;
    while (from <= text.size()) {
        qsizetype to = from;
        while (to < text.size() && text[to] != '\n' && text[to] != '\r')
            ++to;
        QByteArray line = text.mid(from, to - from);
        from = to + 1;
        if (to < text.size() && text[to] == '\r' && from < text.size() && text[from] == '\n')
            ++from;
        ++lineNumber;
        // A comment runs to the end of the line, also after the numbers of a row.
        if (const qsizetype hash = line.indexOf('#'); hash >= 0)
            line.truncate(hash);
        line = line.trimmed();
        if (line.isEmpty())
            continue;
        const char first = line[0];
        if ((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z')) {
            // A keyword line (only before the data rows).
            if (!rows.isEmpty())
                return fail(tr("line %1: keyword after the table rows").arg(lineNumber));
            qsizetype space = 0;
            while (space < line.size() && line[space] != ' ' && line[space] != '\t')
                ++space;
            const QByteArray key = line.left(space).toUpper();
            const QByteArray rest = line.mid(space).trimmed();
            if (key == "TITLE") {
                m_title = QString::fromUtf8(rest).remove(QLatin1Char('"'));
            } else if (key == "LUT_1D_SIZE" || key == "LUT_3D_SIZE") {
                bool ok = false;
                const int n = rest.toInt(&ok);
                const bool is3d = key == "LUT_3D_SIZE";
                if (!ok || n < 2 || n > (is3d ? kMax3dSize : kMax1dSize))
                    return fail(tr("line %1: unsupported table size").arg(lineNumber));
                (is3d ? m_size3d : m_size1d) = n;
                (is3d ? expected3 : expected1) = is3d ? qsizetype(n) * n * n : n;
            } else if (key == "LUT_1D_INPUT_RANGE" || key == "LUT_3D_INPUT_RANGE") {
                // The Adobe spelling of the domain: "min max" for all channels.
                float v[2];
                if (parseFloats(rest, v, 2) != 2)
                    return fail(tr("line %1: malformed domain").arg(lineNumber));
                std::fill(m_min, m_min + 3, v[0]);
                std::fill(m_max, m_max + 3, v[1]);
            } else if (key == "DOMAIN_MIN" || key == "DOMAIN_MAX") {
                float* target = key == "DOMAIN_MIN" ? m_min : m_max;
                float v[3];
                const int count = parseFloats(rest, v, 3);
                if (count == 3)
                    std::copy(v, v + 3, target);
                else if (count == 1) // one number for all three channels
                    std::fill(target, target + 3, v[0]);
                else
                    return fail(tr("line %1: malformed domain").arg(lineNumber));
            }
            // Other keywords (LUT_IN_VIDEO_RANGE, LUT_3D_INPUT_RANGE ...) are ignored.
            continue;
        }
        if (expected1 + expected3 == 0)
            return fail(tr("line %1: table row before the table size").arg(lineNumber));
        float rgb[3];
        if (parseFloats(line, rgb, 3) != 3)
            return fail(tr("line %1: expected three numbers").arg(lineNumber));
        if (rows.size() >= (expected1 + expected3) * 3)
            return fail(tr("line %1: more rows than the table size").arg(lineNumber));
        rows.append(rgb[0]);
        rows.append(rgb[1]);
        rows.append(rgb[2]);
    }
    if (expected1 + expected3 == 0)
        return fail(tr("no LUT_1D_SIZE or LUT_3D_SIZE"));
    if (rows.size() != (expected1 + expected3) * 3)
        return fail(tr("%1 table rows, expected %2").arg(rows.size() / 3).arg(expected1 + expected3));
    for (int i = 0; i < 3; ++i) {
        if (!(m_max[i] > m_min[i]))
            return fail(tr("empty domain"));
    }
    if (expected1 > 0 && expected3 > 0) {
        // A 1D shaper in front of a 3D table (some camera and grading tools write both): the
        // shaper is folded into a 3D table of its own, sampled at every grid point (a finer grid
        // than the file's, because a shaper is a curve).
        const int n = std::clamp(std::max(m_size3d, 65), 2, kMax3dSize);
        const float* shaper = rows.constData();
        const float* table = shaper + expected1 * 3;
        const int n1 = m_size1d, n3 = m_size3d;
        auto shape = [&](float v, int c) {
            const float u = std::clamp((v - m_min[c]) / (m_max[c] - m_min[c]), 0.f, 1.f) * float(n1 - 1);
            const int i0 = std::min(int(u), n1 - 2);
            const float f = u - float(i0);
            return shaper[i0 * 3 + c] * (1.f - f) + shaper[(i0 + 1) * 3 + c] * f;
        };
        auto look = [&](const float* g, int c) { // trilinear in the 3D table (domain 0..1)
            float t[3], f[3];
            int i0[3];
            for (int k = 0; k < 3; ++k) {
                t[k] = std::clamp(g[k], 0.f, 1.f) * float(n3 - 1);
                i0[k] = std::min(int(t[k]), n3 - 2);
                f[k] = t[k] - float(i0[k]);
            }
            float acc = 0.f;
            for (int corner = 0; corner < 8; ++corner) {
                const int dr = corner & 1, dg = (corner >> 1) & 1, db = (corner >> 2) & 1;
                const float w = (dr ? f[0] : 1.f - f[0]) * (dg ? f[1] : 1.f - f[1])
                    * (db ? f[2] : 1.f - f[2]);
                acc += w
                    * table[((size_t(i0[2] + db) * n3 + size_t(i0[1] + dg)) * n3 + size_t(i0[0] + dr)) * 3
                        + size_t(c)];
            }
            return acc;
        };
        m_data.resize(qsizetype(n) * n * n * 3);
        for (int b = 0; b < n; ++b)
            for (int g = 0; g < n; ++g)
                for (int r = 0; r < n; ++r) {
                    // The grid point in the file's domain, through the shaper, into the table.
                    const float in[3] = {m_min[0] + (m_max[0] - m_min[0]) * float(r) / float(n - 1),
                        m_min[1] + (m_max[1] - m_min[1]) * float(g) / float(n - 1),
                        m_min[2] + (m_max[2] - m_min[2]) * float(b) / float(n - 1)};
                    const float shaped[3] = {shape(in[0], 0), shape(in[1], 1), shape(in[2], 2)};
                    float* out = &m_data[((qsizetype(b) * n + g) * n + r) * 3];
                    for (int c = 0; c < 3; ++c)
                        out[c] = look(shaped, c);
                }
        m_size3d = n;
        m_size1d = 0;
        return true;
    }
    m_data = rows;
    return true;
}

void CubeLut::apply(float* rgb) const
{
    const int n = size();
    if (n < 2 || m_data.isEmpty())
        return;
    // Table coordinate per channel, clamped to the domain.
    float t[3];
    for (int i = 0; i < 3; ++i) {
        const float u = std::clamp((rgb[i] - m_min[i]) / (m_max[i] - m_min[i]), 0.f, 1.f);
        t[i] = u * float(n - 1);
    }
    const float* d = m_data.constData();
    if (!is3d()) {
        for (int c = 0; c < 3; ++c) {
            const int i0 = std::min(int(t[c]), n - 2);
            const float f = t[c] - float(i0);
            rgb[c] = d[i0 * 3 + c] * (1.f - f) + d[(i0 + 1) * 3 + c] * f;
        }
        return;
    }
    int i0[3];
    float f[3];
    for (int i = 0; i < 3; ++i) {
        i0[i] = std::min(int(t[i]), n - 2);
        f[i] = t[i] - float(i0[i]);
    }
    auto at = [&](int r, int g, int b, int c) {
        return d[((size_t(b) * n + size_t(g)) * n + size_t(r)) * 3 + size_t(c)];
    };
    for (int c = 0; c < 3; ++c) {
        float acc = 0.f;
        for (int corner = 0; corner < 8; ++corner) {
            const int dr = corner & 1, dg = (corner >> 1) & 1, db = (corner >> 2) & 1;
            const float w
                = (dr ? f[0] : 1.f - f[0]) * (dg ? f[1] : 1.f - f[1]) * (db ? f[2] : 1.f - f[2]);
            acc += w * at(i0[0] + dr, i0[1] + dg, i0[2] + db, c);
        }
        rgb[c] = acc;
    }
}

void CubeLut::applyTetrahedral(float* rgb) const
{
    const int n = size();
    if (!is3d() || n < 2 || m_data.isEmpty()) {
        apply(rgb);
        return;
    }
    int i0[3];
    float f[3];
    for (int i = 0; i < 3; ++i) {
        const float u = std::clamp((rgb[i] - m_min[i]) / (m_max[i] - m_min[i]), 0.f, 1.f);
        const float t = u * float(n - 1);
        i0[i] = std::min(int(t), n - 2);
        f[i] = t - float(i0[i]);
    }
    const float* d = m_data.constData();
    auto at = [&](int dr, int dg, int db) {
        return d + ((size_t(i0[2] + db) * n + size_t(i0[1] + dg)) * n + size_t(i0[0] + dr)) * 3;
    };
    // The tetrahedron containing (fr, fg, fb): walk from corner 000 to 111 along the axes in
    // decreasing order of the fractions; the weights are the differences of the sorted
    // fractions (the GLSL twin in render/GlGrade.cpp does the same six cases).
    const float fr = f[0], fg = f[1], fb = f[2];
    const float* c000 = at(0, 0, 0);
    const float* c111 = at(1, 1, 1);
    const float *a, *b;
    float w0, w1, w2, w3;
    if (fr >= fg) {
        if (fg >= fb) { // r >= g >= b
            a = at(1, 0, 0), b = at(1, 1, 0);
            w0 = 1 - fr, w1 = fr - fg, w2 = fg - fb, w3 = fb;
        } else if (fr >= fb) { // r >= b > g
            a = at(1, 0, 0), b = at(1, 0, 1);
            w0 = 1 - fr, w1 = fr - fb, w2 = fb - fg, w3 = fg;
        } else { // b > r >= g
            a = at(0, 0, 1), b = at(1, 0, 1);
            w0 = 1 - fb, w1 = fb - fr, w2 = fr - fg, w3 = fg;
        }
    } else {
        if (fb > fg) { // b > g > r
            a = at(0, 0, 1), b = at(0, 1, 1);
            w0 = 1 - fb, w1 = fb - fg, w2 = fg - fr, w3 = fr;
        } else if (fb > fr) { // g >= b > r
            a = at(0, 1, 0), b = at(0, 1, 1);
            w0 = 1 - fg, w1 = fg - fb, w2 = fb - fr, w3 = fr;
        } else { // g > r >= b
            a = at(0, 1, 0), b = at(1, 1, 0);
            w0 = 1 - fg, w1 = fg - fr, w2 = fr - fb, w3 = fb;
        }
    }
    for (int c = 0; c < 3; ++c)
        rgb[c] = w0 * c000[c] + w1 * a[c] + w2 * b[c] + w3 * c111[c];
}

std::shared_ptr<const CubeLut> loadCubeLut(const QString& path, QString* error)
{
    struct Entry
    {
        QString identity;
        qint64 checkedMs = 0;
        std::shared_ptr<const CubeLut> lut;
        QString error;
    };
    static QMutex mutex;
    static QHash<QString, Entry> cache;
    static QList<QString> order; // least recently used first
    static QElapsedTimer clock;

    if (path.isEmpty()) {
        if (error)
            *error = tr("no LUT file chosen");
        return nullptr;
    }
    QMutexLocker lock(&mutex);
    if (!clock.isValid())
        clock.start();
    const qint64 now = clock.elapsed();
    auto it = cache.find(path);
    if (it != cache.end() && now - it->checkedMs < kRecheckMs) {
        if (error && !it->lut)
            *error = it->error;
        return it->lut;
    }
    // The built-in film looks are computed, not read (core/FilmLooks.h).
    if (filmlooks::isLookPath(path)) {
        Entry look;
        look.checkedMs = now;
        const QString id = filmlooks::idOfPath(path);
        if (id.isEmpty()) {
            look.error = tr("LUT file not found: %1").arg(path);
        } else if (it != cache.end() && it->lut) {
            it->checkedMs = now;
            return it->lut;
        } else {
            auto lut = std::make_shared<CubeLut>();
            lut->set3d(filmlooks::kSize, filmlooks::table(id), filmlooks::name(id));
            look.lut = std::move(lut);
        }
        order.removeAll(path);
        order.append(path);
        while (order.size() > kMaxCached)
            cache.remove(order.takeFirst());
        cache.insert(path, look);
        if (error && !look.lut)
            *error = look.error;
        return look.lut;
    }
    const media::MediaSource source = media::MediaSource::resolve(path);
    if (it != cache.end() && source.exists() && source.identity() == it->identity) {
        it->checkedMs = now;
        if (error && !it->lut)
            *error = it->error;
        return it->lut;
    }
    // (Re)load. The file is read under the lock: LUT files are small and rarely change.
    Entry entry;
    entry.identity = source.identity();
    entry.checkedMs = now;
    if (!source.exists()) {
        entry.error = tr("LUT file not found: %1").arg(path);
    } else if (source.size() > kMaxFileBytes) {
        entry.error = tr("LUT file too large: %1").arg(path);
    } else {
        QString why;
        const QByteArray bytes = source.readAll(&why, kMaxFileBytes);
        auto lut = std::make_shared<CubeLut>();
        if (bytes.isNull())
            entry.error = why;
        else if (!lut->parse(bytes, &why))
            entry.error = tr("%1: %2").arg(path, why);
        else
            entry.lut = std::move(lut);
    }
    order.removeAll(path);
    order.append(path);
    while (order.size() > kMaxCached)
        cache.remove(order.takeFirst());
    cache.insert(path, entry);
    if (error && !entry.lut)
        *error = entry.error;
    return entry.lut;
}

} // namespace kk::render
