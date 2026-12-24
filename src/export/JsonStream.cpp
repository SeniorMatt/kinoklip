// SPDX-License-Identifier: GPL-3.0-or-later
// JsonStream implementation: a plain recursive-descent reader over a window (1 MB).
#include "export/JsonStream.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>

namespace kk {

namespace {

constexpr int kMaxDepth = 512;
/// Longest string kept (names, paths, ids); longer ones are cut.
constexpr qsizetype kMaxString = 1 << 20;
/// The values kept may not pass this many (a runaway file, not a timeline).
constexpr qint64 kMaxValues = 8'000'000;

class Parser
{
    Q_DECLARE_TR_FUNCTIONS(kk::Json)

public:
    Parser(QIODevice& device, qsizetype chunk)
        : m_device(device)
        , m_chunk(std::max<qsizetype>(chunk, 1))
    { }

    bool document(QJsonValue* out)
    {
        space();
        if (peek() == 0xef) { // UTF-8 byte order mark
            take();
            take();
            take();
            space();
        }
        if (!value(out, 0))
            return false;
        space();
        return peek() < 0 || unexpected(peek(), at());
    }

    QString error() const { return m_error; }

private:
    /// Bytes read so far: the position of the next one.
    [[nodiscard]] qint64 at() const { return m_offset + m_pos; }

    bool fail(const QString& what)
    {
        if (m_error.isEmpty())
            m_error = what;
        return false;
    }
    /// @p c, found at byte @p where, does not belong there; c < 0 = nothing was found because
    /// the file (or its reading) stopped.
    bool unexpected(int c, qint64 where)
    {
        if (c < 0) {
            if (!m_device.isSequential() && m_device.pos() < m_device.size())
                return fail(tr("reading stopped at byte %1: %2")
                                .arg(at())
                                .arg(m_device.errorString()));
            return fail(tr("the file ends too early, at byte %1: it is not complete").arg(at()));
        }
        const QString shown = c > ' ' && c < 0x7f
            ? QStringLiteral("'%1'").arg(QLatin1Char(char(c)))
            : QStringLiteral("0x%1").arg(c, 2, 16, QLatin1Char('0'));
        return fail(tr("unexpected character %1 at byte %2").arg(shown).arg(where));
    }
    /// Takes the next byte, which has to be @p wanted.
    bool expect(int wanted)
    {
        const int c = take();
        return c == wanted || unexpected(c, at() - 1);
    }

    int peek()
    {
        if (m_pos >= m_buffer.size()) {
            m_offset += m_buffer.size();
            m_buffer = m_device.read(m_chunk);
            m_pos = 0;
            if (m_buffer.isEmpty())
                return -1;
        }
        return uchar(m_buffer[m_pos]);
    }
    int take()
    {
        const int c = peek();
        if (c >= 0)
            ++m_pos;
        return c;
    }
    void space()
    {
        for (int c = peek(); c == ' ' || c == '\n' || c == '\t' || c == '\r'; c = peek())
            ++m_pos;
    }

    bool hex4(uint* out)
    {
        uint v = 0;
        for (int i = 0; i < 4; ++i) {
            const int c = take();
            const int digit = c >= '0' && c <= '9' ? c - '0'
                : c >= 'a' && c <= 'f'             ? c - 'a' + 10
                : c >= 'A' && c <= 'F'             ? c - 'A' + 10
                                                   : -1;
            if (digit < 0)
                return unexpected(c, at() - 1);
            v = v * 16 + uint(digit);
        }
        *out = v;
        return true;
    }

    /// A string after its opening quote. @p out null = read past it.
    bool string(QByteArray* out)
    {
        for (;;) {
            if (peek() < 0)
                return unexpected(-1, at());
            // Take the plain run in one go.
            const char* data = m_buffer.constData();
            qsizetype end = m_pos;
            while (end < m_buffer.size() && data[end] != '"' && data[end] != '\\')
                ++end;
            if (out && out->size() < kMaxString)
                out->append(data + m_pos, end - m_pos);
            m_pos = end;
            if (end >= m_buffer.size())
                continue;
            if (take() == '"')
                return true;
            const int e = take();
            char plain = 0;
            switch (e) {
            case '"': plain = '"'; break;
            case '\\': plain = '\\'; break;
            case '/': plain = '/'; break;
            case 'b': plain = '\b'; break;
            case 'f': plain = '\f'; break;
            case 'n': plain = '\n'; break;
            case 'r': plain = '\r'; break;
            case 't': plain = '\t'; break;
            case 'u': {
                uint code = 0;
                if (!hex4(&code))
                    return false;
                char32_t point = code;
                if (code >= 0xd800 && code < 0xdc00 && peek() == '\\') {
                    take();
                    uint low = 0;
                    if (!expect('u') || !hex4(&low))
                        return false;
                    point = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
                }
                if (out && out->size() < kMaxString)
                    out->append(QString::fromUcs4(&point, 1).toUtf8());
                continue;
            }
            default:
                return unexpected(e, at() - 1);
            }
            if (out && out->size() < kMaxString)
                out->append(plain);
        }
    }

    bool word(const char* rest)
    {
        for (; *rest; ++rest) {
            if (!expect(*rest))
                return false;
        }
        return true;
    }

    /// out null = the value is only checked and passed over.
    bool value(QJsonValue* out, int depth)
    {
        if (depth > kMaxDepth)
            return fail(tr("nested too deeply at byte %1").arg(at()));
        if (out && ++m_values > kMaxValues)
            return fail(tr("too many values at byte %1").arg(at()));
        space();
        const int c = peek();
        if (c == '{')
            return object(out, depth, false);
        if (c == '[')
            return array(out, depth);
        if (c == '"') {
            take();
            QByteArray text;
            if (!string(out ? &text : nullptr))
                return false;
            if (out)
                *out = QString::fromUtf8(text);
            return true;
        }
        if (c == 't' || c == 'f') {
            if (!word(c == 't' ? "true" : "false"))
                return false;
            if (out)
                *out = c == 't';
            return true;
        }
        if (c == 'n') {
            take();
            if (peek() == 'a') // OpenTimelineIO writes "nan"
                return word("an") && zero(out);
            if (!word("ull"))
                return false;
            if (out)
                *out = QJsonValue(QJsonValue::Null);
            return true;
        }
        // Numbers, with the NaN / Infinity OpenTimelineIO may write.
        const qint64 start = at();
        QByteArray number;
        for (int d = peek(); (d >= '0' && d <= '9') || d == '-' || d == '+' || d == '.'
             || d == 'e' || d == 'E';
             d = peek()) {
            const int taken = take();
            if (out || number.isEmpty())
                number.append(char(taken));
        }
        if (peek() == 'I')
            return word("Infinity") && zero(out);
        if (number.isEmpty() && peek() == 'N')
            return word("NaN") && zero(out);
        if (!out && !number.isEmpty())
            return true; // passed over
        bool ok = false;
        const double v = number.toDouble(&ok);
        if (!ok)
            return unexpected(peek() < 0 ? -1 : c, start);
        if (out)
            *out = v;
        return true;
    }

    static bool zero(QJsonValue* out)
    {
        if (out)
            *out = 0.0;
        return true;
    }

    bool object(QJsonValue* out, int depth, bool metadata)
    {
        take(); // '{'
        QJsonObject result;
        bool other = false;
        space();
        if (peek() == '}') {
            take();
        } else {
            for (;;) {
                space();
                if (!expect('"'))
                    return false;
                QByteArray key;
                if (!string(&key))
                    return false;
                space();
                if (!expect(':'))
                    return false;
                space();
                const bool keep = out && (!metadata || key == "kinoklip");
                other = other || (metadata && key != "kinoklip");
                QJsonValue child;
                if (keep && !metadata && key == "metadata" && peek() == '{') {
                    if (!object(&child, depth + 1, true))
                        return false;
                } else if (!value(keep ? &child : nullptr, depth + 1)) {
                    return false;
                }
                if (keep)
                    result.insert(QString::fromUtf8(key), child);
                space();
                const int next = take();
                if (next == '}')
                    break;
                if (next != ',')
                    return unexpected(next, at() - 1);
            }
        }
        if (out) {
            if (other)
                result.insert(QStringLiteral("_"), true);
            *out = result;
        }
        return true;
    }

    bool array(QJsonValue* out, int depth)
    {
        take(); // '['
        QJsonArray result;
        space();
        if (peek() == ']') {
            take();
        } else {
            for (;;) {
                QJsonValue child;
                if (!value(out ? &child : nullptr, depth + 1))
                    return false;
                if (out)
                    result.append(child);
                space();
                const int next = take();
                if (next == ']')
                    break;
                if (next != ',')
                    return unexpected(next, at() - 1);
            }
        }
        if (out)
            *out = result;
        return true;
    }

    QIODevice& m_device;
    qsizetype m_chunk;
    QByteArray m_buffer;
    qsizetype m_pos = 0;
    qint64 m_offset = 0;
    qint64 m_values = 0;
    QString m_error;
};

} // namespace

bool readPrunedJson(QIODevice& device, QJsonValue* out, QString* error, qsizetype chunk)
{
    Parser parser(device, chunk);
    if (parser.document(out))
        return true;
    if (error)
        *error = parser.error();
    return false;
}

} // namespace kk
