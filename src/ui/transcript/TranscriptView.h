// SPDX-License-Identifier: GPL-3.0-or-later
// TranscriptView — the text of a timeline or clip as selectable words. One painter draws the
// visible lines of a list of tokens (core/TranscriptEdit.h): there is no widget per word, so two
// hours of speech scroll and lay out quickly. The view edits nothing itself; it asks by signal.
#pragma once

#include "core/Rational.h"
#include "core/TranscriptEdit.h"

#include <QAbstractScrollArea>
#include <QHash>

class QLineEdit;

namespace kk {

class TranscriptView : public QAbstractScrollArea
{
    Q_OBJECT
public:
    explicit TranscriptView(QWidget* parent = nullptr);

    void setTokens(QVector<textedit::Token> tokens, Rational fps);
    [[nodiscard]] const QVector<textedit::Token>& tokens() const { return m_tokens; }

    /// Selected token indices (first <= last); {-1, -1} when nothing is selected.
    [[nodiscard]] std::pair<int, int> selection() const;
    void select(int anchor, int cursor);
    void clearSelection() { select(-1, -1); }
    [[nodiscard]] QString selectedText() const;
    /// Highlights the word at @p frame (-1 = none) and, with @p follow, scrolls to it.
    void setCurrentFrame(int64_t frame, bool follow);
    [[nodiscard]] int currentToken() const { return m_current; }

    /// Marks every match of @p text (words or parts of them) and goes to the first one at or after
    /// the selection (@p step 1), or to the next / previous one. Returns the number of matches.
    int find(const QString& text, int step);

    /// Where token @p i is drawn, in viewport coordinates (empty for an index out of range).
    [[nodiscard]] QRect tokenRect(int i) const;
    /// The Transcribe button of the Missing token @p i, in viewport coordinates.
    [[nodiscard]] QRect buttonRect(int i) const;
    void ensureTokenVisible(int i);
    /// Opens the editor over word @p i (correct a wrong word).
    void editWord(int i);

signals:
    /// A word or pause was clicked or reached with the keys: move the playhead there.
    void tokenActivated(int index);
    void selectionChanged();
    void deleteRequested();
    void cutRequested();
    void copyRequested();
    void pasteRequested();
    void findRequested();
    void transcribeRequested(int index);
    void wordCorrected(int index, const QString& text);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Line
    {
        int first = 0; ///< tokens [first, first + count)
        int count = 0;
        int y = 0;
        bool paragraph = false;
    };
    void relayout();
    void updateScrollBar();
    [[nodiscard]] QString label(const textedit::Token& t) const;
    [[nodiscard]] QString timeText(double frame) const;
    [[nodiscard]] int lineOf(int token) const;
    /// Token under @p pos (viewport); with @p nearest the closest one of the line.
    [[nodiscard]] int tokenAt(QPoint pos, bool nearest) const;
    void moveCursor(int to, bool extend);

    QVector<textedit::Token> m_tokens;
    QVector<QRect> m_rects; ///< per token, in content coordinates
    QVector<Line> m_lines;
    QHash<QString, int> m_widths; ///< text -> advance (font cache)
    QVector<bool> m_found;
    QVector<std::pair<int, int>> m_matches;
    Rational m_fps {25, 1};
    int m_anchor = -1;
    int m_cursor = -1;
    int m_current = -1;
    int m_lineHeight = 20;
    int m_gutter = 0;
    int m_height = 0;
    bool m_dragging = false;
    QLineEdit* m_editor = nullptr;
    int m_editing = -1;
};

} // namespace kk
