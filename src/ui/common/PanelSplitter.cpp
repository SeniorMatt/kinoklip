// SPDX-License-Identifier: GPL-3.0-or-later
// PanelSplitter implementation: a handle that paints its own hover / press highlight.
#include "ui/common/PanelSplitter.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/StyleTokens.h"

#include <QChildEvent>
#include <QDataStream>
#include <QMouseEvent>
#include <QPainter>
#include <QVariant>

#include <algorithm>
#include <utility>

namespace kk {

namespace {

constexpr int kLinePx = 1; ///< drawn separator line when idle
constexpr int kActiveLinePx = 3; ///< drawn line while hovered / dragged
/// Dynamic properties of a panel: its setUsableWidth(), and the minimum fitPanels() gave it.
constexpr char kUsableWidth[] = "kkUsableWidth";
constexpr char kFittedMinimum[] = "kkFittedMinimum";

/// Splitter handle with a visible hover and press state. Breeze does not draw splitter
/// handles at all (and QSS ":hover" on QSplitter::handle is unreliable because handles have
/// no WA_Hover by default), so it paints itself: the panel background, a 1 px separator line,
/// and a 3 px highlight-coloured bar while active.
///
/// It also keeps Breeze's "splitter proxy" away: for thin handles Breeze shows an invisible
/// 24 px widget over the handle on hover and calls QWidget::grabMouse() on it when pressed.
/// Qt Wayland refuses explicit grabs outside popups ("This plugin supports grabbing the mouse
/// only for popup windows", twice per splitter drag: grab and release - the owner's log had
/// six). The handle filters its own hover events ahead of Breeze's filter, so the proxy never
/// appears; the drag itself is QSplitterHandle's normal press / move / release, which needs no
/// explicit grab.
class PanelSplitterHandle final : public QSplitterHandle
{
public:
    PanelSplitterHandle(Qt::Orientation orientation, QSplitter* parent)
        : QSplitterHandle(orientation, parent)
    {
        setAttribute(Qt::WA_Hover);
        // QSplitterHandle already sets SplitHCursor / SplitVCursor from the orientation.
    }

protected:
    bool event(QEvent* event) override
    {
        // QWidget::event(Polish) runs the style's polish(), where Breeze installs its filter;
        // QApplication::setStyle() polishes existing widgets directly and then sends
        // StyleChange. Installing ours after either puts it first: the last installed filter
        // runs first.
        const bool result = QSplitterHandle::event(event);
        if (event->type() == QEvent::Polish || event->type() == QEvent::StyleChange) {
            removeEventFilter(this);
            installEventFilter(this);
        }
        return result;
    }
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched != this)
            return QSplitterHandle::eventFilter(watched, event);
        switch (event->type()) {
        case QEvent::HoverEnter:
        case QEvent::HoverMove:
            if (!m_hover) {
                m_hover = true;
                update();
            }
            return true; // consumed: Breeze's splitter proxy must not see it
        case QEvent::HoverLeave:
            m_hover = false;
            update();
            return true;
        default:
            return false;
        }
    }
    void mousePressEvent(QMouseEvent* event) override
    {
        m_pressed = event->button() == Qt::LeftButton;
        m_kept = PanelSplitter::keptSizes(splitter());
        update();
        QSplitterHandle::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent* event) override
    {
        m_pressed = false;
        update();
        QSplitterHandle::mouseReleaseEvent(event);
        keepClosedPanels();
    }
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        const QPalette& pal = palette();
        p.fillRect(rect(), pal.color(QPalette::Window));
        const bool active = m_hover || m_pressed;
        const int line = active ? kActiveLinePx : kLinePx;
        QColor color = active ? pal.color(QPalette::Highlight)
            : style::resolveLook() ? style::colors(pal).barLine // R21: 1 px #090909 lines
                                      : pal.color(QPalette::Mid);
        if (m_hover && !m_pressed)
            color.setAlphaF(0.7f);
        QRect bar = rect();
        if (orientation() == Qt::Horizontal) // vertical line between left and right panels
            bar = QRect(bar.center().x() - line / 2, bar.top(), line, bar.height());
        else
            bar = QRect(bar.left(), bar.center().y() - line / 2, bar.width(), line);
        p.fillRect(bar, color);
    }

private:
    /// QSplitter stores 0 for every closed panel when a handle moves, so a panel closed during
    /// the drag would open at its minimum: it gets the size it had back.
    void keepClosedPanels()
    {
        QSplitter* s = splitter();
        QList<int> sizes = s->sizes();
        const QList<int> kept = std::exchange(m_kept, {});
        if (kept.size() != sizes.size() || PanelSplitter::keptSizes(s) == kept)
            return;
        bool closed = false;
        for (int i = 0; i < int(sizes.size()); ++i) {
            if (s->widget(i)->isHidden()) {
                sizes[i] = kept[i];
                closed = true;
            }
        }
        if (closed)
            s->setSizes(sizes);
    }

    QList<int> m_kept; ///< PanelSplitter::keptSizes() when the drag began
    bool m_hover = false;
    bool m_pressed = false;
};

} // namespace

PanelSplitter::PanelSplitter(Qt::Orientation orientation, QWidget* parent)
    : QSplitter(orientation, parent)
{
    setObjectName(QStringLiteral("PanelSplitter"));
    setChildrenCollapsible(false);
    // R21 panels are 1 px apart; the Kinoklip look keeps 3 px (1 px line) so the handle can still be grabbed.
    setHandleWidth(style::resolveLook() ? 3 : kHandleGrabPx);
}

void PanelSplitter::childEvent(QChildEvent* event)
{
    QSplitter::childEvent(event);
    if (event->type() != QEvent::ChildAdded || !event->child()->isWidgetType())
        return;
    // A handle is a child too, announced while it is still being constructed (qobject_cast
    // cannot tell it apart yet): createHandle() sets m_creatingHandle around it.
    if (m_creatingHandle)
        return;
    auto* panel = static_cast<QWidget*>(event->child());
    // A panel's contents set a minimum width through its layout (the sum of its controls'
    // minimums); an explicit minimum replaces it, so a row of panels always fits a small window.
    // Rows only: the heights of stacked panels keep what their contents ask for. A minimum a
    // page set itself, and a fixed-width panel, are kept.
    if (orientation() == Qt::Horizontal && panel->minimumWidth() == 0
        && panel->sizePolicy().horizontalPolicy() != QSizePolicy::Fixed) {
        panel->setProperty(kFittedMinimum, kMinPanelPx);
        panel->setMinimumWidth(kMinPanelPx);
    }
}

void PanelSplitter::setUsableWidth(QWidget* panel, int px)
{
    panel->setProperty(kUsableWidth, px);
}

int PanelSplitter::usableWidth(const QWidget* widget)
{
    const QVariant own = widget->property(kUsableWidth);
    if (own.isValid())
        return std::max(kMinPanelPx, own.toInt());
    if (qobject_cast<const PanelFrame*>(widget))
        return kUsablePanelPx;
    int width = kMinPanelPx;
    if (const auto* splitter = qobject_cast<const QSplitter*>(widget)) {
        int sum = 0;
        int open = 0;
        for (int i = 0; i < splitter->count(); ++i) {
            const QWidget* panel = splitter->widget(i);
            if (panel->isHidden())
                continue;
            const int need = usableWidth(panel);
            width = std::max(width, need);
            sum += need;
            ++open;
        }
        return splitter->orientation() == Qt::Vertical
            ? width
            : std::max(width, sum + std::max(0, open - 1) * splitter->handleWidth());
    }
    // A plain widget around panels (the Audio page's viewer, the Media page's source stack).
    for (const QObject* child : widget->children()) {
        const auto* panel = qobject_cast<const QWidget*>(child);
        if (panel && !panel->isHidden()
            && (qobject_cast<const PanelFrame*>(panel) || qobject_cast<const QSplitter*>(panel)))
            width = std::max(width, usableWidth(panel));
    }
    return width;
}

bool PanelSplitter::isFitted(const QWidget* panel)
{
    const QVariant fitted = panel->property(kFittedMinimum);
    return fitted.isValid() && fitted.toInt() == panel->minimumWidth();
}

void PanelSplitter::fitPanels()
{
    if (orientation() != Qt::Horizontal)
        return;
    struct Fit
    {
        QWidget* panel;
        int width;
        bool stretches;
    };
    QList<Fit> fits;
    int room = contentsRect().width() + handleWidth();
    for (int i = 0; i < count(); ++i) {
        QWidget* panel = widget(i);
        if (panel->isHidden())
            continue;
        room -= handleWidth();
        if (isFitted(panel)) {
            fits.append({panel, usableWidth(panel), panel->sizePolicy().horizontalStretch() > 0});
            room -= fits.last().width;
        } else {
            room -= panel->sizePolicy().horizontalPolicy() == QSizePolicy::Fixed
                ? std::max(panel->minimumWidth(), panel->sizeHint().width())
                : std::max(panel->minimumWidth(), kMinPanelPx);
        }
    }
    int missing = std::max(0, -room);
    for (const bool stretching : {true, false}) {
        int spare = 0;
        for (const Fit& fit : std::as_const(fits))
            if (fit.stretches == stretching)
                spare += fit.width - kMinPanelPx;
        const int give = std::min(missing, spare);
        if (give <= 0)
            continue;
        for (Fit& fit : fits) {
            if (fit.stretches == stretching) // rounded up: together they give at least enough
                fit.width -= int((qint64(give) * (fit.width - kMinPanelPx) + spare - 1) / spare);
        }
        missing -= give;
    }
    for (const Fit& fit : std::as_const(fits)) {
        if (fit.panel->minimumWidth() == fit.width)
            continue;
        fit.panel->setProperty(kFittedMinimum, fit.width);
        fit.panel->setMinimumWidth(fit.width);
    }
}

QList<int> PanelSplitter::keptSizes(const QSplitter* splitter)
{
    // The only public way to them: the head of saveState() (marker, version, the sizes).
    QDataStream stream(splitter->saveState());
    qint32 marker = 0;
    qint32 version = 0;
    QList<int> sizes;
    stream >> marker >> version >> sizes;
    return stream.status() == QDataStream::Ok && sizes.size() == splitter->count() ? sizes
                                                                                    : splitter->sizes();
}

void PanelSplitter::setOpenSizes(QSplitter* splitter, QList<int> sizes)
{
    const QList<int> kept = keptSizes(splitter);
    for (int i = 0; i < int(std::min(sizes.size(), kept.size())); ++i) {
        if (splitter->widget(i)->isHidden())
            sizes[i] = kept[i];
    }
    splitter->setSizes(sizes);
}

QSize PanelSplitter::minimumSizeHint() const
{
    QSize hint = QSplitter::minimumSizeHint();
    if (orientation() != Qt::Horizontal)
        return hint;
    for (int i = 0; i < count(); ++i) {
        const QWidget* panel = widget(i);
        if (!panel->isHidden() && isFitted(panel))
            hint.rwidth() -= panel->minimumWidth() - kMinPanelPx;
    }
    return hint;
}

bool PanelSplitter::event(QEvent* event)
{
    switch (event->type()) {
    case QEvent::Resize:
    case QEvent::Show:
    case QEvent::LayoutRequest:
        fitPanels();
        break;
    default:
        break;
    }
    return QSplitter::event(event);
}

QSplitterHandle* PanelSplitter::createHandle()
{
    m_creatingHandle = true;
    auto* handle = new PanelSplitterHandle(orientation(), this);
    m_creatingHandle = false;
    return handle;
}

} // namespace kk
