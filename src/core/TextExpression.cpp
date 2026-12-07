// SPDX-License-Identifier: GPL-3.0-or-later
// Text formulas: parser and evaluator. See TextExpression.h.
#include "core/TextExpression.h"

#include "core/Expression.h"

#include <QCoreApplication>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <vector>

namespace kk::textexpr {

namespace {

constexpr int kMaxLength = 2000;
constexpr int kMaxDepth = 24;
const QString kPrefix = QStringLiteral("~expr.");

QString tr(const char* text)
{
    return QCoreApplication::translate("TextExpression", text);
}

} // namespace

QString formatNumber(double v)
{
    if (!std::isfinite(v))
        return QStringLiteral("0");
    if (std::abs(v) < 1e15 && v == std::floor(v))
        return QString::number(qint64(v));
    QString s = QString::number(v, 'f', 6);
    while (s.endsWith(QLatin1Char('0')))
        s.chop(1);
    if (s.endsWith(QLatin1Char('.')))
        s.chop(1);
    return s == QLatin1String("-0") ? QStringLiteral("0") : s;
}

QString formatTimecode(double frame, double fps)
{
    const int rate = std::max(1, int(std::lround(fps > 0.0 ? fps : 25.0)));
    qint64 f = std::isfinite(frame) ? qint64(std::floor(frame + 1e-6)) : 0;
    const bool negative = f < 0;
    f = std::abs(f);
    const qint64 ff = f % rate;
    qint64 secs = f / rate;
    const qint64 ss = secs % 60;
    secs /= 60;
    const qint64 mm = secs % 60;
    const qint64 hh = secs / 60;
    return QStringLiteral("%1%2:%3:%4:%5")
        .arg(negative ? QStringLiteral("-") : QString())
        .arg(hh, 2, 10, QLatin1Char('0'))
        .arg(mm, 2, 10, QLatin1Char('0'))
        .arg(ss, 2, 10, QLatin1Char('0'))
        .arg(ff, 2, 10, QLatin1Char('0'));
}

QString formatClock(double seconds)
{
    if (!std::isfinite(seconds))
        seconds = 0.0;
    const bool negative = seconds < 0.0;
    const qint64 hundredths = qint64(std::floor(std::abs(seconds) * 100.0 + 1e-6));
    const qint64 cs = hundredths % 100;
    qint64 total = hundredths / 100;
    const qint64 ss = total % 60;
    total /= 60;
    const qint64 mm = total % 60;
    const qint64 hh = total / 60;
    const QString sign = negative ? QStringLiteral("-") : QString();
    if (hh > 0) {
        return QStringLiteral("%1%2:%3:%4.%5")
            .arg(sign).arg(hh).arg(mm, 2, 10, QLatin1Char('0')).arg(ss, 2, 10, QLatin1Char('0'))
            .arg(cs, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1%2:%3.%4")
        .arg(sign).arg(mm).arg(ss, 2, 10, QLatin1Char('0')).arg(cs, 2, 10, QLatin1Char('0'));
}

QString expressionKey(const QString& key)
{
    return kPrefix + key;
}

bool isExpressionKey(const QString& key)
{
    return key.startsWith(kPrefix);
}

QString parameterOf(const QString& expressionKey)
{
    return expressionKey.mid(kPrefix.size());
}

QString expressionOf(const ParamSet& params, const QString& key)
{
    const auto it = params.statics.constFind(expressionKey(key));
    return it == params.statics.cend() ? QString() : it->toString();
}

void setExpression(ParamSet& params, const QString& key, const QString& text)
{
    if (text.trimmed().isEmpty())
        params.statics.remove(expressionKey(key));
    else
        params.statics.insert(expressionKey(key), text.trimmed());
}

bool hasExpressions(const ParamSet& params)
{
    for (auto it = params.statics.cbegin(); it != params.statics.cend(); ++it) {
        if (isExpressionKey(it.key()) && !it->toString().trimmed().isEmpty())
            return true;
    }
    return false;
}

// ---- compiled form ----

struct Program::Node
{
    enum class Kind { Lit, Num, Format, Fixed, Timecode, Clock, Timer, Upper, Lower, Concat };
    struct Arg
    {
        std::shared_ptr<const expr::Program> program;
        QVector<int> refMap; ///< index in the text program's references() per reference of program
    };
    Kind kind = Kind::Lit;
    QString text; ///< Lit: the text; Format: the format; Timer: "down" / "up"
    std::vector<Arg> args;
    std::vector<std::unique_ptr<Node>> kids;
};

Program::~Program() = default;

namespace {

using Node = Program::Node;
using Kind = Node::Kind;

double evalArg(const Node::Arg& a, const Context& ctx, const double* refs)
{
    expr::Program::Inputs in;
    in.time = ctx.time;
    in.fps = ctx.fps;
    QVector<double> local(a.refMap.size());
    for (int i = 0; i < a.refMap.size(); ++i)
        local[i] = refs ? refs[a.refMap[i]] : 0.0;
    in.refs = local.isEmpty() ? nullptr : local.constData();
    return a.program->evaluate(in);
}

/// A printf style conversion of the formula's numbers; the spec was checked when compiling.
QString printfLike(const QString& fmt, const std::vector<double>& values)
{
    QString out;
    size_t next = 0;
    for (qsizetype i = 0; i < fmt.size(); ++i) {
        const QChar c = fmt.at(i);
        if (c != QLatin1Char('%')) {
            out.append(c);
            continue;
        }
        ++i;
        if (i >= fmt.size())
            break;
        if (fmt.at(i) == QLatin1Char('%')) {
            out.append(QLatin1Char('%'));
            continue;
        }
        QString spec = QStringLiteral("%");
        while (i < fmt.size() && QStringLiteral("-+0 #").contains(fmt.at(i)))
            spec.append(fmt.at(i++));
        while (i < fmt.size() && (fmt.at(i).isDigit() || fmt.at(i) == QLatin1Char('.')))
            spec.append(fmt.at(i++));
        const QChar conv = i < fmt.size() ? fmt.at(i) : QLatin1Char('d');
        const double v = next < values.size() ? values[next++] : 0.0;
        char buf[128];
        const QByteArray s = spec.toLatin1();
        if (conv == QLatin1Char('s')) {
            // %s with width / precision is not supported (the number is shown as it is)
            out.append(formatNumber(v));
        } else if (QStringLiteral("dixX").contains(conv)) {
            const QByteArray f = s + "ll" + conv.toLatin1();
            std::snprintf(buf, sizeof buf, f.constData(), static_cast<long long>(std::llround(v)));
            out.append(QString::fromLatin1(buf));
        } else {
            const QByteArray f = s + conv.toLatin1();
            std::snprintf(buf, sizeof buf, f.constData(), std::isfinite(v) ? v : 0.0);
            QString piece = QString::fromLatin1(buf);
            // snprintf follows the C locale of the process (a comma in many languages); the text
            // of a formula is the same everywhere.
            const char* point = std::localeconv()->decimal_point;
            if (point && point[0] != '\0' && std::strcmp(point, ".") != 0)
                piece.replace(QString::fromLatin1(point), QStringLiteral("."));
            out.append(piece);
        }
    }
    return out;
}

QString evalNode(const Node& n, const Context& ctx, const double* refs)
{
    const auto num = [&](size_t i) { return evalArg(n.args[i], ctx, refs); };
    switch (n.kind) {
    case Kind::Lit: return n.text;
    case Kind::Num: return formatNumber(num(0));
    case Kind::Format: {
        std::vector<double> values;
        for (size_t i = 0; i < n.args.size(); ++i)
            values.push_back(num(i));
        return printfLike(n.text, values);
    }
    case Kind::Fixed: {
        const int d = std::clamp(int(std::lround(num(1))), 0, 12);
        const double v = num(0);
        return QString::number(std::isfinite(v) ? v : 0.0, 'f', d);
    }
    case Kind::Timecode:
        return formatTimecode(
            (n.args.empty() ? ctx.time : num(0)) + ctx.timecodeOffset, ctx.fps);
    case Kind::Clock: return formatClock(num(0));
    case Kind::Timer: {
        const double elapsed = ctx.fps > 0.0 ? ctx.time / ctx.fps : 0.0;
        const double start = num(0);
        return formatClock(n.text == QLatin1String("up") ? start + elapsed
                                                         : std::max(0.0, start - elapsed));
    }
    case Kind::Upper: return evalNode(*n.kids[0], ctx, refs).toUpper();
    case Kind::Lower: return evalNode(*n.kids[0], ctx, refs).toLower();
    case Kind::Concat: {
        QString out;
        for (const auto& k : n.kids)
            out += evalNode(*k, ctx, refs);
        return out;
    }
    }
    return {};
}

} // namespace

QString Program::evaluate(const Context& ctx, const double* refs) const
{
    return evalNode(*m_root, ctx, refs);
}

// ---- parser ----

class TextParser
{
public:
    explicit TextParser(QStringList* refs)
        : m_refs(refs)
    { }

    QString error;

    std::unique_ptr<Node> concat(const QString& text, int depth)
    {
        if (depth > kMaxDepth)
            return fail(tr("The formula is nested too deeply"));
        const QStringList parts = splitTop(text, true);
        if (parts.isEmpty())
            return fail(tr("The formula is empty"));
        auto n = std::make_unique<Node>();
        n->kind = Kind::Concat;
        for (const QString& p : parts) {
            auto k = piece(p.trimmed(), depth + 1);
            if (!k)
                return nullptr;
            n->kids.push_back(std::move(k));
        }
        if (n->kids.size() == 1)
            return std::move(n->kids[0]);
        return n;
    }

private:
    QStringList* m_refs;

    std::unique_ptr<Node> fail(const QString& why)
    {
        if (error.isEmpty())
            error = why;
        return nullptr;
    }

    /// Splits at top-level ".." (@p dots) or "," outside quotes and brackets.
    QStringList splitTop(const QString& t, bool dots)
    {
        QStringList out;
        int depth = 0;
        QChar quote;
        qsizetype start = 0;
        for (qsizetype i = 0; i < t.size(); ++i) {
            const QChar c = t.at(i);
            if (!quote.isNull()) {
                if (c == QLatin1Char('\\'))
                    ++i;
                else if (c == quote)
                    quote = QChar();
                continue;
            }
            if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                quote = c;
            } else if (c == QLatin1Char('(')) {
                ++depth;
            } else if (c == QLatin1Char(')')) {
                --depth;
            } else if (depth == 0) {
                if (dots && c == QLatin1Char('.') && i + 1 < t.size() && t.at(i + 1) == QLatin1Char('.')) {
                    out.append(t.mid(start, i - start));
                    ++i;
                    start = i + 1;
                } else if (!dots && c == QLatin1Char(',')) {
                    out.append(t.mid(start, i - start));
                    start = i + 1;
                }
            }
        }
        out.append(t.mid(start));
        if (out.size() == 1 && out[0].trimmed().isEmpty())
            return {};
        return out;
    }

    /// Index of the ")" matching the "(" at @p open, or -1.
    static qsizetype closing(const QString& t, qsizetype open)
    {
        int depth = 0;
        QChar quote;
        for (qsizetype i = open; i < t.size(); ++i) {
            const QChar c = t.at(i);
            if (!quote.isNull()) {
                if (c == QLatin1Char('\\'))
                    ++i;
                else if (c == quote)
                    quote = QChar();
            } else if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                quote = c;
            } else if (c == QLatin1Char('(')) {
                ++depth;
            } else if (c == QLatin1Char(')') && --depth == 0) {
                return i;
            }
        }
        return -1;
    }

    /// A quoted string whole; false when @p t is not one.
    bool literal(const QString& t, QString* out)
    {
        if (t.size() < 2 || (t.front() != QLatin1Char('"') && t.front() != QLatin1Char('\'')))
            return false;
        const QChar q = t.front();
        QString s;
        for (qsizetype i = 1; i < t.size(); ++i) {
            const QChar c = t.at(i);
            if (c == QLatin1Char('\\') && i + 1 < t.size()) {
                const QChar e = t.at(++i);
                s.append(e == QLatin1Char('n') ? QLatin1Char('\n')
                             : e == QLatin1Char('t') ? QLatin1Char('\t') : e);
            } else if (c == q) {
                if (i != t.size() - 1)
                    return false; // something follows the closing quote
                *out = s;
                return true;
            } else {
                s.append(c);
            }
        }
        return false; // never closed
    }

    std::unique_ptr<Node> number(const QString& t, Node::Arg* arg)
    {
        QString why;
        auto p = expr::Program::compile(t, &why);
        if (!p)
            return fail(why);
        arg->program = p;
        for (const QString& r : p->references()) {
            int idx = m_refs->indexOf(r);
            if (idx < 0) {
                m_refs->append(r);
                idx = int(m_refs->size()) - 1;
            }
            arg->refMap.append(idx);
        }
        return std::make_unique<Node>();
    }

    std::unique_ptr<Node> piece(const QString& t, int depth)
    {
        if (t.isEmpty())
            return fail(tr("A piece between \"..\" is empty"));
        QString lit;
        if (t.front() == QLatin1Char('"') || t.front() == QLatin1Char('\'')) {
            if (!literal(t, &lit))
                return fail(tr("A quoted text is not closed"));
            auto n = std::make_unique<Node>();
            n->text = lit;
            return n;
        }
        if (t.front() == QLatin1Char('(') && closing(t, 0) == t.size() - 1)
            return concat(t.mid(1, t.size() - 2), depth);
        // name(...) over the whole piece
        qsizetype i = 0;
        while (i < t.size() && (t.at(i).isLetterOrNumber() || t.at(i) == QLatin1Char('_')
                                   || t.at(i) == QLatin1Char('.')))
            ++i;
        qsizetype j = i;
        while (j < t.size() && t.at(j).isSpace())
            ++j;
        if (i > 0 && j < t.size() && t.at(j) == QLatin1Char('(') && closing(t, j) == t.size() - 1) {
            const QString name = t.left(i).toLower();
            const QString inner = t.mid(j + 1, t.size() - j - 2);
            if (auto n = textFunction(name, inner, depth))
                return n;
            if (!error.isEmpty())
                return nullptr;
        }
        auto n = std::make_unique<Node>();
        n->kind = Kind::Num;
        n->args.resize(1);
        if (!number(t, &n->args[0]))
            return nullptr;
        return n;
    }

    /// The node of text function @p name, nullptr (and no error) when @p name is not one.
    std::unique_ptr<Node> textFunction(const QString& name, const QString& inner, int depth)
    {
        static const QHash<QString, Kind> kinds = {{QStringLiteral("format"), Kind::Format},
            {QStringLiteral("string.format"), Kind::Format}, {QStringLiteral("fixed"), Kind::Fixed},
            {QStringLiteral("timecode"), Kind::Timecode}, {QStringLiteral("clock"), Kind::Clock},
            {QStringLiteral("timer"), Kind::Timer}, {QStringLiteral("upper"), Kind::Upper},
            {QStringLiteral("lower"), Kind::Lower}, {QStringLiteral("text"), Kind::Concat}};
        const auto it = kinds.constFind(name);
        if (it == kinds.cend())
            return nullptr;
        if (*it == Kind::Concat)
            return inner.trimmed().isEmpty() ? literalNode(QString()) : concat(inner, depth);
        if (*it == Kind::Upper || *it == Kind::Lower) {
            auto n = std::make_unique<Node>();
            n->kind = *it;
            auto k = concat(inner, depth);
            if (!k)
                return nullptr;
            n->kids.push_back(std::move(k));
            return n;
        }
        QStringList args = splitTop(inner, false);
        auto n = std::make_unique<Node>();
        n->kind = *it;
        const auto count = [&](int lo, int hi) {
            if (int(args.size()) < lo || int(args.size()) > hi) {
                fail(tr("%1 takes %2 to %3 arguments").arg(name).arg(lo).arg(hi));
                return false;
            }
            return true;
        };
        const auto numbers = [&](int from) {
            for (int k = from; k < args.size(); ++k) {
                n->args.emplace_back();
                if (!number(args[k].trimmed(), &n->args.back()))
                    return false;
            }
            return true;
        };
        switch (*it) {
        case Kind::Format: {
            if (args.isEmpty() || !literal(args[0].trimmed(), &n->text)) {
                fail(tr("%1 needs a quoted format first, like \"%.1f\"").arg(name));
                return nullptr;
            }
            if (!checkFormat(n->text, int(args.size()) - 1))
                return nullptr;
            return numbers(1) ? std::move(n) : nullptr;
        }
        case Kind::Fixed:
            return count(2, 2) && numbers(0) ? std::move(n) : nullptr;
        case Kind::Timecode:
            if (inner.trimmed().isEmpty())
                return n;
            return count(1, 1) && numbers(0) ? std::move(n) : nullptr;
        case Kind::Clock:
            return count(1, 1) && numbers(0) ? std::move(n) : nullptr;
        case Kind::Timer: {
            if (!count(1, 2))
                return nullptr;
            n->text = QStringLiteral("down");
            if (args.size() == 2) {
                QString dir;
                if (!literal(args[1].trimmed(), &dir)
                    || (dir.toLower() != QLatin1String("down") && dir.toLower() != QLatin1String("up"))) {
                    fail(tr("The second argument of timer is \"down\" or \"up\""));
                    return nullptr;
                }
                n->text = dir.toLower();
                args.removeLast();
            }
            return numbers(0) ? std::move(n) : nullptr;
        }
        default: return nullptr;
        }
    }

    std::unique_ptr<Node> literalNode(const QString& s)
    {
        auto n = std::make_unique<Node>();
        n->text = s;
        return n;
    }

    bool checkFormat(const QString& fmt, int argCount)
    {
        int used = 0;
        for (qsizetype i = 0; i < fmt.size(); ++i) {
            if (fmt.at(i) != QLatin1Char('%'))
                continue;
            ++i;
            if (i < fmt.size() && fmt.at(i) == QLatin1Char('%'))
                continue;
            while (i < fmt.size() && QStringLiteral("-+0 #").contains(fmt.at(i)))
                ++i;
            qsizetype digits = 0;
            while (i < fmt.size() && (fmt.at(i).isDigit() || fmt.at(i) == QLatin1Char('.'))) {
                ++i;
                ++digits;
            }
            if (digits > 8 || i >= fmt.size() || !QStringLiteral("dixXfFeEgGs").contains(fmt.at(i))) {
                fail(tr("Unknown conversion in the format; use %d %f %e %g %x %s or %%"));
                return false;
            }
            ++used;
        }
        if (used != argCount) {
            fail(tr("The format has %1 value(s) but %2 are given").arg(used).arg(argCount));
            return false;
        }
        return true;
    }
};

std::shared_ptr<const Program> Program::compile(const QString& text, QString* error)
{
    static QMutex mutex;
    static QHash<QString, std::shared_ptr<const Program>> cache;
    {
        QMutexLocker lock(&mutex);
        const auto it = cache.constFind(text);
        if (it != cache.cend())
            return *it;
    }
    const auto failWith = [&](const QString& why) -> std::shared_ptr<const Program> {
        if (error)
            *error = why;
        return nullptr;
    };
    if (text.trimmed().isEmpty())
        return failWith(tr("The formula is empty"));
    if (text.size() > kMaxLength)
        return failWith(tr("The formula is too long"));
    std::shared_ptr<Program> p(new Program);
    TextParser parser(&p->m_refs);
    p->m_root = parser.concat(text, 0);
    if (!p->m_root)
        return failWith(parser.error.isEmpty() ? tr("The formula is not valid") : parser.error);
    QMutexLocker lock(&mutex);
    if (cache.size() > 512)
        cache.clear();
    cache.insert(text, p);
    return p;
}

} // namespace kk::textexpr
