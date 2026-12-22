// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/transcript/TranscriptView.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionButton>

#include <algorithm>
#include <cmath>

namespace kk {

using textedit::Token;

namespace {
constexpr int kMargin = 8;
constexpr int kPad = 3; ///< around a word
constexpr int kParagraphGap = 8;
} // namespace

TranscriptView::TranscriptView(QWidget* parent)
    : QAbstractScrollArea(parent)
{
    setObjectName(QStringLiteral("TranscriptView"));
    setFocusPolicy(Qt::StrongFocus);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    viewport()->setBackgroundRole(QPalette::Base);
    viewport()->setCursor(Qt::IBeamCursor);
    verticalScrollBar()->setSingleStep(20);
}

QString TranscriptView::label(const Token& t) const
{
    if (t.kind == Token::Kind::Word)
        return t.text;
    if (t.kind == Token::Kind::Pause)
        return tr("[%1 s]").arg(QLocale().toString((t.end - t.start) / m_fps.toDouble(), 'f', 1));
    return t.stale ? tr("%1: the file changed").arg(t.text) : tr("%1: no transcript").arg(t.text);
}

QString TranscriptView::timeText(double frame) const
{
    const int s = int(frame / m_fps.toDouble());
    const QString ms = QStringLiteral("%1:%2")
                           .arg(s / 60 % 60, 2, 10, QLatin1Char('0'))
                           .arg(s % 60, 2, 10, QLatin1Char('0'));
    return s >= 3600 ? QStringLiteral("%1:%2").arg(s / 3600).arg(ms) : ms;
}

void TranscriptView::setTokens(QVector<Token> tokens, Rational fps)
{
    if (m_editor)
        m_editor->hide();
    m_editing = -1;
    m_tokens = std::move(tokens);
    m_fps = fps.num > 0 && fps.den > 0 ? fps : Rational {25, 1};
    m_anchor = m_cursor = m_current = -1;
    m_dragging = false;
    m_found.clear();
    m_matches.clear();
    relayout();
    viewport()->update();
    emit selectionChanged();
}

void TranscriptView::relayout()
{
    const QFontMetrics fm(font());
    m_lineHeight = fm.height() + 2 * kPad + 2;
    const bool hours = !m_tokens.isEmpty() && m_tokens.last().end / m_fps.toDouble() >= 3600;
    m_gutter = fm.horizontalAdvance(hours ? QStringLiteral("0:00:00") : QStringLiteral("00:00")) + 10;
    const int left = kMargin + m_gutter;
    const int right = std::max(left + 40, viewport()->width() - kMargin);
    const int space = std::max(2, fm.horizontalAdvance(QLatin1Char(' ')));

    m_rects.resize(m_tokens.size());
    m_lines.clear();
    int x = left;
    int y = kMargin;
    for (int i = 0; i < m_tokens.size(); ++i) {
        const Token& t = m_tokens[i];
        const QString text = label(t);
        auto it = m_widths.constFind(text);
        if (it == m_widths.constEnd())
            it = m_widths.insert(text, fm.horizontalAdvance(text));
        int w = std::min(it.value() + 2 * kPad, right - left);
        const bool missing = t.kind == Token::Kind::Missing;
        const bool breaks = m_lines.isEmpty() || t.paragraph || x + w > right || missing
            || m_tokens[i - 1].kind == Token::Kind::Missing;
        if (breaks) {
            const bool paragraph = m_lines.isEmpty() || t.paragraph || missing;
            if (!m_lines.isEmpty())
                y += m_lineHeight + (paragraph ? kParagraphGap : 0);
            m_lines.append({i, 0, y, paragraph});
            x = left;
        }
        ++m_lines.last().count;
        // A missing clip takes its whole line: the text and the button.
        if (missing)
            w = right - left;
        m_rects[i] = QRect(x, y, w, m_lineHeight);
        x += w + (missing ? 0 : space);
    }
    m_height = y + m_lineHeight + kMargin;
    updateScrollBar();
}

void TranscriptView::updateScrollBar()
{
    verticalScrollBar()->setPageStep(viewport()->height());
    verticalScrollBar()->setRange(0, std::max(0, m_height - viewport()->height()));
}

std::pair<int, int> TranscriptView::selection() const
{
    if (m_anchor < 0 || m_cursor < 0)
        return {-1, -1};
    return std::minmax(m_anchor, m_cursor);
}

void TranscriptView::select(int anchor, int cursor)
{
    const int last = int(m_tokens.size()) - 1;
    anchor = anchor < 0 ? -1 : std::min(anchor, last);
    cursor = cursor < 0 ? -1 : std::min(cursor, last);
    if (anchor == m_anchor && cursor == m_cursor)
        return;
    m_anchor = anchor;
    m_cursor = cursor;
    viewport()->update();
    emit selectionChanged();
}

QString TranscriptView::selectedText() const
{
    const auto [a, b] = selection();
    QStringList words;
    for (int i = a; i >= 0 && i <= b; ++i)
        if (m_tokens[i].kind == Token::Kind::Word)
            words.append(m_tokens[i].text);
    return words.join(QLatin1Char(' '));
}

void TranscriptView::setCurrentFrame(int64_t frame, bool follow)
{
    int found = -1;
    if (frame >= 0) {
        const double f = double(frame) + 0.5;
        auto it = std::upper_bound(m_tokens.cbegin(), m_tokens.cend(), f,
            [](double v, const Token& t) { return v < t.start; });
        // Tracks can overlap: look back over a few tokens for one that still sounds.
        for (int i = int(it - m_tokens.cbegin()) - 1, n = 0; i >= 0 && n < 8; --i, ++n) {
            if (m_tokens[i].kind == Token::Kind::Word && m_tokens[i].end > f) {
                found = i;
                break;
            }
        }
    }
    if (found == m_current)
        return;
    m_current = found;
    if (follow && found >= 0 && !m_dragging)
        ensureTokenVisible(found);
    viewport()->update();
}

int TranscriptView::find(const QString& text, int step)
{
    const QString needle = textedit::normalizedWord(text);
    m_matches.clear();
    m_found.fill(false, m_tokens.size());
    if (!needle.isEmpty()) {
        QString all;
        QVector<std::pair<int, int>> starts; // offset -> token
        for (int i = 0; i < m_tokens.size(); ++i) {
            if (m_tokens[i].kind != Token::Kind::Word)
                continue;
            const QString w = textedit::normalizedWord(m_tokens[i].text);
            if (w.isEmpty())
                continue;
            starts.append({int(all.size()), i});
            all += w + QLatin1Char(' ');
        }
        const auto tokenOf = [&](int offset) {
            auto it = std::upper_bound(starts.cbegin(), starts.cend(), offset,
                [](int o, const std::pair<int, int>& s) { return o < s.first; });
            return (it - 1)->second;
        };
        for (int at = int(all.indexOf(needle)); at >= 0; at = int(all.indexOf(needle, at + 1))) {
            const std::pair<int, int> m {tokenOf(at), tokenOf(at + int(needle.size()) - 1)};
            if (!m_matches.isEmpty() && m_matches.last() == m)
                continue;
            m_matches.append(m);
            for (int i = m.first; i <= m.second; ++i)
                m_found[i] = true;
        }
    }
    viewport()->update();
    if (m_matches.isEmpty())
        return 0;
    const int from = selection().first;
    int pick = -1;
    if (step >= 0) {
        for (int i = 0; i < m_matches.size() && pick < 0; ++i)
            if (m_matches[i].first > from || (step == 0 && m_matches[i].first == from))
                pick = i;
        if (pick < 0)
            pick = 0;
    } else {
        for (int i = int(m_matches.size()) - 1; i >= 0 && pick < 0; --i)
            if (m_matches[i].first < from)
                pick = i;
        if (pick < 0)
            pick = int(m_matches.size()) - 1;
    }
    select(m_matches[pick].first, m_matches[pick].second);
    ensureTokenVisible(m_matches[pick].first);
    emit tokenActivated(m_matches[pick].first);
    return int(m_matches.size());
}

QRect TranscriptView::tokenRect(int i) const
{
    if (i < 0 || i >= m_rects.size())
        return {};
    return m_rects[i].translated(0, -verticalScrollBar()->value());
}

QRect TranscriptView::buttonRect(int i) const
{
    if (i < 0 || i >= m_tokens.size() || m_tokens[i].kind != Token::Kind::Missing)
        return {};
    const QRect r = tokenRect(i);
    const int w = std::min(r.width(), fontMetrics().horizontalAdvance(tr("Transcribe")) + 20);
    return QRect(r.right() - w + 1, r.top(), w, r.height());
}

void TranscriptView::ensureTokenVisible(int i)
{
    if (i < 0 || i >= m_rects.size())
        return;
    QScrollBar* bar = verticalScrollBar();
    const QRect r = m_rects[i];
    if (r.top() < bar->value())
        bar->setValue(r.top() - kMargin);
    else if (r.bottom() > bar->value() + viewport()->height())
        bar->setValue(r.bottom() + kMargin - viewport()->height());
}

int TranscriptView::lineOf(int token) const
{
    auto it = std::upper_bound(m_lines.cbegin(), m_lines.cend(), token,
        [](int t, const Line& l) { return t < l.first; });
    return std::max(0, int(it - m_lines.cbegin()) - 1);
}

int TranscriptView::tokenAt(QPoint pos, bool nearest) const
{
    if (m_lines.isEmpty())
        return -1;
    const int y = pos.y() + verticalScrollBar()->value();
    auto it = std::upper_bound(
        m_lines.cbegin(), m_lines.cend(), y, [](int v, const Line& l) { return v < l.y; });
    const int li = std::max(0, int(it - m_lines.cbegin()) - 1);
    const Line& line = m_lines[li];
    if (!nearest && (y < line.y || y >= line.y + m_lineHeight))
        return -1;
    for (int i = line.first; i < line.first + line.count; ++i) {
        const QRect r = m_rects[i];
        if (nearest ? pos.x() <= r.right() : (pos.x() >= r.left() && pos.x() <= r.right()))
            return i;
    }
    return nearest ? line.first + line.count - 1 : -1;
}

void TranscriptView::paintEvent(QPaintEvent* event)
{
    QPainter p(viewport());
    const QPalette pal = palette();
    if (m_tokens.isEmpty()) {
        p.setPen(pal.color(QPalette::PlaceholderText));
        p.drawText(viewport()->rect().adjusted(16, 16, -16, -16),
            Qt::AlignCenter | Qt::TextWordWrap, tr("No speech to show."));
        return;
    }
    const int scroll = verticalScrollBar()->value();
    const auto [a, b] = selection();
    const int top = event->rect().top() + scroll;
    const int bottom = event->rect().bottom() + scroll;
    auto it = std::upper_bound(
        m_lines.cbegin(), m_lines.cend(), top, [](int v, const Line& l) { return v < l.y; });
    if (it != m_lines.cbegin())
        --it;
    QColor current = pal.color(QPalette::Highlight);
    current.setAlpha(80);
    QColor found(0xe0, 0xb0, 0x30, 110);
    for (; it != m_lines.cend() && it->y <= bottom; ++it) {
        if (it->paragraph) {
            p.setPen(pal.color(QPalette::PlaceholderText));
            p.drawText(QRect(kMargin, it->y - scroll, m_gutter, m_lineHeight),
                Qt::AlignLeft | Qt::AlignVCenter, timeText(m_tokens[it->first].start));
        }
        for (int i = it->first; i < it->first + it->count; ++i) {
            const Token& t = m_tokens[i];
            const QRect r = tokenRect(i);
            const bool selected = a >= 0 && i >= a && i <= b;
            if (selected) {
                p.fillRect(r.adjusted(-1, 0, 2, 0), pal.color(QPalette::Highlight));
            } else if (i == m_current) {
                p.fillRect(r, current);
            } else if (i < m_found.size() && m_found[i]) {
                p.fillRect(r, found);
            }
            p.setPen(pal.color(selected ? QPalette::HighlightedText
                    : t.kind == Token::Kind::Word ? QPalette::Text
                                                  : QPalette::PlaceholderText));
            if (t.kind == Token::Kind::Missing) {
                const QRect button = buttonRect(i);
                const QRect text = r.adjusted(kPad, 0, -button.width() - kPad, 0);
                p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                    fontMetrics().elidedText(label(t), Qt::ElideRight, text.width()));
                QStyleOptionButton option;
                option.initFrom(viewport());
                option.rect = button;
                option.text = tr("Transcribe");
                option.state |= QStyle::State_Raised;
                style()->drawControl(QStyle::CE_PushButton, &option, &p, viewport());
            } else {
                p.drawText(r, Qt::AlignCenter, label(t));
            }
        }
    }
}

void TranscriptView::resizeEvent(QResizeEvent* event)
{
    QAbstractScrollArea::resizeEvent(event);
    if (m_editor)
        m_editor->hide();
    relayout();
}

void TranscriptView::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
        m_widths.clear();
        relayout();
    }
    QAbstractScrollArea::changeEvent(event);
}

void TranscriptView::mousePressEvent(QMouseEvent* event)
{
    const QPoint pos = event->position().toPoint();
    const int i = tokenAt(pos, false);
    if (event->button() == Qt::RightButton) {
        const auto [a, b] = selection();
        if (i >= 0 && (i < a || i > b))
            select(i, i);
        return;
    }
    if (event->button() != Qt::LeftButton)
        return;
    if (i < 0) {
        clearSelection();
        return;
    }
    if (m_tokens[i].kind == Token::Kind::Missing && buttonRect(i).contains(pos)) {
        emit transcribeRequested(i);
        return;
    }
    const bool extend = event->modifiers() & Qt::ShiftModifier && m_anchor >= 0;
    select(extend ? m_anchor : i, i);
    m_dragging = true;
    if (!extend)
        emit tokenActivated(i);
}

void TranscriptView::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_dragging)
        return;
    const QPoint pos = event->position().toPoint();
    if (pos.y() < 0)
        verticalScrollBar()->setValue(verticalScrollBar()->value() - m_lineHeight);
    else if (pos.y() > viewport()->height())
        verticalScrollBar()->setValue(verticalScrollBar()->value() + m_lineHeight);
    const int i = tokenAt(pos, true);
    if (i >= 0 && m_anchor >= 0)
        select(m_anchor, i);
}

void TranscriptView::mouseReleaseEvent(QMouseEvent*)
{
    m_dragging = false;
}

void TranscriptView::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
        editWord(tokenAt(event->position().toPoint(), false));
}

void TranscriptView::editWord(int i)
{
    if (i < 0 || i >= m_tokens.size() || m_tokens[i].kind != Token::Kind::Word)
        return;
    if (!m_editor) {
        m_editor = new QLineEdit(viewport());
        m_editor->setObjectName(QStringLiteral("TranscriptWordEdit"));
        m_editor->installEventFilter(this);
        connect(m_editor, &QLineEdit::editingFinished, this, [this] {
            const int word = std::exchange(m_editing, -1);
            const QString text = m_editor->text().simplified();
            m_editor->hide();
            setFocus();
            if (word >= 0 && word < m_tokens.size() && !text.isEmpty()
                && text != m_tokens[word].text)
                emit wordCorrected(word, text);
        });
    }
    m_dragging = false;
    select(i, i);
    ensureTokenVisible(i);
    m_editing = i;
    m_editor->setText(m_tokens[i].text);
    QRect r = tokenRect(i).adjusted(-4, -2, 40, 2);
    r.moveLeft(std::max(0, std::min(r.left(), viewport()->width() - r.width())));
    m_editor->setGeometry(r);
    m_editor->show();
    m_editor->selectAll();
    m_editor->setFocus();
}

void TranscriptView::contextMenuEvent(QContextMenuEvent* event)
{
    const auto [a, b] = selection();
    QMenu menu(this);
    QAction* correct = menu.addAction(tr("Correct Word…"), this, [this, a] { editWord(a); });
    correct->setEnabled(a >= 0 && a == b && m_tokens[a].kind == Token::Kind::Word);
    menu.addSeparator();
    menu.addAction(tr("Cut"), this, &TranscriptView::cutRequested)->setEnabled(a >= 0);
    menu.addAction(tr("Copy"), this, &TranscriptView::copyRequested)->setEnabled(a >= 0);
    menu.addAction(tr("Paste"), this, &TranscriptView::pasteRequested);
    menu.addAction(tr("Delete"), this, &TranscriptView::deleteRequested)->setEnabled(a >= 0);
    menu.exec(event->globalPos());
}

void TranscriptView::moveCursor(int to, bool extend)
{
    if (m_tokens.isEmpty())
        return;
    to = std::clamp(to, 0, int(m_tokens.size()) - 1);
    select(extend && m_anchor >= 0 ? m_anchor : to, to);
    ensureTokenVisible(to);
    if (!extend)
        emit tokenActivated(to);
}

bool TranscriptView::event(QEvent* event)
{
    // These keys edit the text while it has the focus, not the timeline behind the shortcuts.
    if (event->type() == QEvent::ShortcutOverride) {
        auto* key = static_cast<QKeyEvent*>(event);
        const int k = key->key();
        const bool ctrl = key->modifiers() & Qt::ControlModifier;
        if (k == Qt::Key_Delete || k == Qt::Key_Backspace || k == Qt::Key_F2
            || k == Qt::Key_Left || k == Qt::Key_Right || k == Qt::Key_Up || k == Qt::Key_Down
            || k == Qt::Key_Home || k == Qt::Key_End
            || (k == Qt::Key_Escape && m_anchor >= 0)
            || (ctrl && (k == Qt::Key_X || k == Qt::Key_C || k == Qt::Key_V || k == Qt::Key_F
                    || k == Qt::Key_A))) {
            key->accept();
            return true;
        }
    }
    return QAbstractScrollArea::event(event);
}

bool TranscriptView::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_editor && m_editor) {
        if (event->type() == QEvent::ShortcutOverride) {
            event->accept();
            return true;
        }
        if (event->type() == QEvent::KeyPress
            && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            m_editing = -1;
            m_editor->hide();
            setFocus();
            return true;
        }
    }
    return QAbstractScrollArea::eventFilter(watched, event);
}

void TranscriptView::keyPressEvent(QKeyEvent* event)
{
    const bool shift = event->modifiers() & Qt::ShiftModifier;
    const bool ctrl = event->modifiers() & Qt::ControlModifier;
    const int count = int(m_tokens.size());
    switch (event->key()) {
    case Qt::Key_Left:
        moveCursor(m_cursor < 0 ? 0 : m_cursor - 1, shift);
        return;
    case Qt::Key_Right:
        moveCursor(m_cursor < 0 ? 0 : m_cursor + 1, shift);
        return;
    case Qt::Key_Up:
    case Qt::Key_Down: {
        if (m_cursor < 0 || count == 0) {
            moveCursor(0, false);
            return;
        }
        const int line = lineOf(m_cursor) + (event->key() == Qt::Key_Up ? -1 : 1);
        if (line >= 0 && line < m_lines.size())
            moveCursor(tokenAt(QPoint(m_rects[m_cursor].center().x(),
                                   m_lines[line].y + 1 - verticalScrollBar()->value()),
                           true),
                shift);
        return;
    }
    case Qt::Key_Home:
        moveCursor(ctrl || m_cursor < 0 ? 0 : m_lines[lineOf(m_cursor)].first, shift);
        return;
    case Qt::Key_End: {
        if (ctrl || m_cursor < 0) {
            moveCursor(count - 1, shift);
            return;
        }
        const Line& l = m_lines[lineOf(m_cursor)];
        moveCursor(l.first + l.count - 1, shift);
        return;
    }
    case Qt::Key_Delete:
    case Qt::Key_Backspace:
        emit deleteRequested();
        return;
    case Qt::Key_F2:
        editWord(m_cursor);
        return;
    case Qt::Key_Escape:
        clearSelection();
        return;
    case Qt::Key_X:
        if (ctrl) {
            emit cutRequested();
            return;
        }
        break;
    case Qt::Key_C:
        if (ctrl) {
            emit copyRequested();
            return;
        }
        break;
    case Qt::Key_V:
        if (ctrl) {
            emit pasteRequested();
            return;
        }
        break;
    case Qt::Key_F:
        if (ctrl) {
            emit findRequested();
            return;
        }
        break;
    case Qt::Key_A:
        if (ctrl && count > 0) {
            select(0, count - 1);
            return;
        }
        break;
    default:
        break;
    }
    // Everything else (Space, J K L, I O) stays with the window.
    event->ignore();
}

} // namespace kk
