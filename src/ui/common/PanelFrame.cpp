// SPDX-License-Identifier: GPL-3.0-or-later
// PanelFrame implementation and placeholder helpers.
#include "ui/common/PanelFrame.h"

#include "ui/common/ChromeBar.h"
#include "ui/common/Metrics.h"
#include "ui/common/UiFonts.h"
#include "ui/common/StyleTokens.h"

#include "core/Preferences.h"

#include <QAction>
#include <QBoxLayout>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QToolTip>
#include <QStyle>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QSplitter>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace kk {

namespace {
/// A panel's name: when the header is too narrow it ends in "..." instead of being cut at both
/// ends, and the tooltip has the whole name (spec 380.8). text() stays the full name.
class TitleLabel : public QLabel
{
public:
    using QLabel::QLabel;

    [[nodiscard]] QSize minimumSizeHint() const override
    {
        const QSize full = QLabel::minimumSizeHint();
        return {std::min(full.width(), kShortestTitle), full.height()};
    }

protected:
    bool event(QEvent* e) override
    {
        if (e->type() == QEvent::ToolTip && toolTip().isEmpty() && elided()) {
            QToolTip::showText(static_cast<QHelpEvent*>(e)->globalPos(), text(), this);
            return true;
        }
        return QLabel::event(e);
    }

    void paintEvent(QPaintEvent* e) override
    {
        if (!elided()) {
            QLabel::paintEvent(e);
            return;
        }
        QPainter p(this);
        const QRect r = contentsRect();
        style()->drawItemText(&p, r, Qt::AlignVCenter | Qt::AlignLeft, palette(), isEnabled(),
            fontMetrics().elidedText(text(), Qt::ElideRight, r.width()), foregroundRole());
    }

private:
    static constexpr int kShortestTitle = 90;

    [[nodiscard]] bool elided() const
    {
        return fontMetrics().horizontalAdvance(text()) > contentsRect().width();
    }
};
} // namespace

namespace {
constexpr int kTitleBarHeight = metrics::kPanelTitleHeight;
constexpr int kTitleIconSize = metrics::kToolIconSize;

QList<PanelFrame*>& livePanels()
{
    static QList<PanelFrame*> panels;
    return panels;
}
/// -1 = not read from the preferences yet.
int g_compact = -1;
} // namespace

PanelFrame::~PanelFrame()
{
    livePanels().removeOne(this);
}

bool PanelFrame::compactHeaders()
{
    if (g_compact < 0)
        g_compact = prefs::compactPanelHeaders() ? 1 : 0;
    return g_compact == 1;
}

void PanelFrame::setCompactHeaders(bool on, bool remember)
{
    g_compact = on ? 1 : 0;
    if (remember)
        prefs::setCompactPanelHeaders(on);
    for (PanelFrame* panel : livePanels())
        panel->applyCompactHeader();
}

void PanelFrame::applyMergerHeader()
{
    if (!m_toolRow)
        return;
    // The title bar's own width with the row's widgets next to the title (the centred title and
    // both sides) must fit; else the row keeps its own line.
    const QMargins margins = m_titleGrid->contentsMargins();
    const int need = margins.left() + margins.right() + 2 * m_titleGrid->horizontalSpacing()
        + m_titleBar->layout()->minimumSize().width() + (m_merged ? 0 : m_compactExtraWidth());
    const bool want = compactHeaders() && m_titleBar->isVisibleTo(this) && width() >= need;
    if (want == m_merged)
        return;
    m_merged = want;
    m_compactMerge(want);
    m_toolRow->setVisible(!want && m_titleBar->isVisibleTo(this) && !m_toolRowHidden);
}

void PanelFrame::applyCompactHeader()
{
    if (!compactHeaders()) {
        if (auto* popOut = m_titleBar->findChild<QToolButton*>(
                QStringLiteral("PanelPopOutButton"), Qt::FindDirectChildrenOnly))
            popOut->show();
    }
    if (m_compactMerge) {
        applyMergerHeader();
        return;
    }
    QWidget* content = m_toolRowContent;
    if (!content || (!m_toolRow && !m_bodyToolbarLayout))
        return;
    // Merged only while the toolbar's smallest size still fits next to the title and the title
    // bar's own buttons; a narrower panel keeps its two rows so no control is squeezed out.
    // The toolbar is made smaller first where the panel knows how (search field to an icon).
    bool want = false;
    bool retry = false;
    if (m_compactCollapse && !compactHeaders()) {
        m_compactCollapse(0);
    } else if (m_compactCollapse && !m_merged) {
        // Smaller step by step until the toolbar fits next to the title; too narrow even then:
        // two rows, everything as it was.
        for (int level = 1; level <= m_compactLevels && !want; ++level) {
            m_compactCollapse(level);
            want = headerFits();
            m_mergedLevel = level;
            m_mergedWidth = width();
        }
        if (!want)
            m_compactCollapse(0);
    } else if (m_compactCollapse && m_merged && compactHeaders() && m_mergedLevel > 1
        && width() >= m_mergedWidth + 60) {
        // Much roomier than when it was merged with its secondary buttons moved away: put the
        // header together again from the first step.
        m_compactCollapse(0);
        m_merged = true; // so that the code below takes the toolbar back out of the title bar
        want = false;
        retry = true;
    } else {
        want = compactHeaders() && headerFits();
        // No longer fits: the header comes apart and is put together again from the first step
        // (a lighter or no collapse, whatever fits the new width).
        retry = m_merged && !want && m_compactCollapse && compactHeaders();
    }
    if (want == m_merged)
        return;
    if (want) {
        // A page look that already moved the toolbar into the title bar keeps its own layout.
        if (m_toolRow ? content->parentWidget() != m_toolRow : content->parentWidget() == m_titleBar)
            return;
        if (m_toolRow)
            m_toolRowLayout->removeWidget(content);
        else
            m_bodyToolbarLayout->removeWidget(content);
        content->setParent(m_titleBar);
        m_toolsLayout->insertWidget(0, content, 10);
        if (m_bodyToolbarLayout) {
            m_bodyMargins = content->layout()->contentsMargins();
            content->layout()->setContentsMargins(0, 0, 0, 0);
        }
        content->show();
        m_titleGrid->setColumnStretch(0, 0);
        m_titleGrid->setColumnStretch(2, 1);
        if (m_toolRow)
            m_toolRow->hide();
        m_merged = true;
    } else {
        m_merged = false;
        m_toolsLayout->removeWidget(content);
        if (m_toolRow) {
            content->setParent(m_toolRow);
            m_toolRowLayout->insertWidget(0, content, 1);
        } else {
            content->setParent(m_bodyToolbarLayout->parentWidget());
            m_bodyToolbarLayout->insertWidget(0, content);
            content->layout()->setContentsMargins(m_bodyMargins);
        }
        content->show();
        m_titleGrid->setColumnStretch(0, 1);
        m_titleGrid->setColumnStretch(2, 1);
        if (m_toolRow)
            m_toolRow->setVisible(m_titleBar->isVisibleTo(this) && !m_toolRowHidden);
    }
    if (retry)
        applyCompactHeader();
}

bool PanelFrame::headerFits() const
{
    // The pop-out button (spec 320) is the first to give way in a narrow panel: the title's
    // right-click menu and Workspace > Floating Panels keep the command.
    auto* popOut = m_titleBar->findChild<QToolButton*>(
        QStringLiteral("PanelPopOutButton"), Qt::FindDirectChildrenOnly);
    if (popOut) {
        popOut->show();
        if (measureHeader())
            return true;
        popOut->hide();
        if (measureHeader())
            return true;
        popOut->show();
        return false;
    }
    return measureHeader();
}

bool PanelFrame::measureHeader() const
{
    const QWidget* content = m_toolRowContent;
    if (!content)
        return false;
    // The collapse step just changed what is visible: measure the layouts afresh.
    m_toolsLayout->invalidate();
    m_leadingLayout->invalidate();
    if (content->layout())
        content->layout()->invalidate();
    const int spacing = m_toolsLayout->spacing();
    int others = m_toolsLayout->sizeHint().width();
    if (m_merged)
        others -= content->sizeHint().width() + spacing;
    const QMargins margins = m_titleGrid->contentsMargins();
    const int need = margins.left() + margins.right() + 2 * m_titleGrid->horizontalSpacing()
        + m_leadingLayout->sizeHint().width() + others + content->minimumSizeHint().width();
    return width() >= need;
}

void PanelFrame::setBodyToolbar(QWidget* toolbar, QBoxLayout* bodyLayout)
{
    m_toolRowContent = toolbar;
    m_bodyToolbarLayout = bodyLayout;
    applyCompactHeader();
}

void PanelFrame::detachToolRowContent()
{
    if (m_merged) {
        const int compact = g_compact;
        g_compact = 0;
        applyCompactHeader();
        g_compact = compact;
    }
    m_toolRowContent = nullptr;
}

void PanelFrame::setTitleSwitcher(std::function<void(QMenu*)> fill)
{
    m_switcherFill = std::move(fill);
    if (m_switcherFill && !m_switchButton) {
        m_switchButton = new QToolButton(m_titleBar);
        m_switchButton->setObjectName(QStringLiteral("PanelTitleSwitch"));
        m_switchButton->setArrowType(Qt::DownArrow);
        m_switchButton->setAutoRaise(true);
        m_switchButton->setFocusPolicy(Qt::NoFocus);
        m_switchButton->setFixedSize(16, 16);
        m_switchButton->setToolTip(tr("Switch the panel shown here"));
        m_switchButton->setAccessibleName(tr("Switch panel"));
        connect(m_switchButton, &QToolButton::clicked, this, [this] { openTitleMenu(); });
        const int titleIndex = m_leadingLayout->indexOf(m_titleLabel);
        m_leadingLayout->insertWidget(titleIndex >= 0 ? titleIndex + 1 : m_leadingLayout->count() - 1,
            m_switchButton);
        m_titleLabel->installEventFilter(this);
    }
    if (m_switchButton)
        m_switchButton->setVisible(bool(m_switcherFill));
    m_titleLabel->setCursor(m_switcherFill ? Qt::PointingHandCursor : Qt::ArrowCursor);
    m_titleLabel->setToolTip(m_switcherFill ? tr("Switch the panel shown here") : QString());
}

QMenu* PanelFrame::openTitleMenu()
{
    if (!m_switcherFill)
        return nullptr;
    if (!m_titleMenu) {
        m_titleMenu = new QMenu(this);
        m_titleMenu->setObjectName(QStringLiteral("PanelTitleMenu"));
    }
    m_titleMenu->clear();
    m_switcherFill(m_titleMenu);
    m_titleMenu->popup(m_titleLabel->mapToGlobal(QPoint(0, m_titleLabel->height())));
    return m_titleMenu;
}

bool PanelFrame::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_titleLabel && event->type() == QEvent::MouseButtonPress && m_switcherFill
        && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
        openTitleMenu();
        return true;
    }
    return QFrame::eventFilter(watched, event);
}

PanelFrame::PanelFrame(const QString& title, QWidget* parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("PanelFrame"));
    setAutoFillBackground(true); // the palette's window colour (was a style sheet rule)
    livePanels().append(this);

    m_titleBar = new ChromeBar(ChromeBar::Fill::PanelTitle, ChromeBar::BottomLine, this);
    m_titleBar->setObjectName(QStringLiteral("PanelTitleBar"));
    applyTitleHeight();

    m_titleLabel = new TitleLabel(title, m_titleBar);
    m_titleLabel->setObjectName(QStringLiteral("PanelTitle"));
    uifonts::bindLabel(m_titleLabel, uifonts::Role::PanelTitle);

    // Three columns: leading widgets (+ title when left aligned) | centred title | tools.
    // Columns 0 and 2 stretch equally, so a centred title stays in the middle of the bar
    // whatever the widths of the side widgets (same trick as the InterfaceBar).
    m_titleGrid = new QGridLayout(m_titleBar);
    m_titleGrid->setContentsMargins(metrics::kSpaceM, 0, metrics::kSpaceS, 0);
    m_titleGrid->setHorizontalSpacing(metrics::kSpaceM);
    m_leadingLayout = new QHBoxLayout;
    m_leadingLayout->setSpacing(metrics::kSpaceS);
    m_leadingLayout->addWidget(m_titleLabel);
    m_leadingLayout->addStretch(1);
    m_toolsLayout = new QHBoxLayout;
    m_toolsLayout->setSpacing(metrics::kSpaceS);
    m_toolsLayout->addStretch(1);
    m_titleGrid->addLayout(m_leadingLayout, 0, 0);
    m_titleGrid->addLayout(m_toolsLayout, 0, 2);
    m_titleGrid->setColumnStretch(0, 1);
    m_titleGrid->setColumnStretch(2, 1);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_titleBar);
}

void PanelFrame::setTitleHeightOverride(int height)
{
    m_titleHeightOverride = height;
    applyTitleHeight();
}

void PanelFrame::applyTitleHeight()
{
    if (m_titleHeightOverride > 0) {
        m_titleBar->setFixedHeight(m_titleHeightOverride);
        return;
    }
    // The Kinoklip style follows Resolve 21's slimmer title bars; every other style keeps its own.
    m_titleBar->setFixedHeight(style::kinoklipActive() ? style::panelTitleHeight() : kTitleBarHeight);
}

void PanelFrame::changeEvent(QEvent* event)
{
    QFrame::changeEvent(event);
    if (event->type() == QEvent::StyleChange)
        applyTitleHeight();
}

bool PanelFrame::focusSearchField()
{
    if (!m_searchField || !m_searchField->isEnabled())
        return false;
    m_searchField->show(); // a collapsed field (the Cut page's search button) expands
    m_searchField->setFocus(Qt::ShortcutFocusReason);
    m_searchField->selectAll();
    return true;
}

QString PanelFrame::title() const
{
    return m_titleLabel->text();
}

void PanelFrame::setTitle(const QString& title)
{
    m_titleLabel->setText(title);
}

void PanelFrame::setContentWidget(QWidget* widget)
{
    if (m_content == widget)
        return;
    delete m_content;
    m_content = widget;
    if (m_content) {
        m_content->setParent(this);
        static_cast<QVBoxLayout*>(layout())->addWidget(m_content, 1);
    }
}

QToolButton* PanelFrame::addTitleBarAction(QAction* action)
{
    auto* button = new QToolButton(m_titleBar);
    button->setDefaultAction(action);
    button->setAutoRaise(true);
    button->setIconSize(QSize(kTitleIconSize, kTitleIconSize));
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setFocusPolicy(Qt::NoFocus);
    m_toolsLayout->addWidget(button);
    return button;
}

void PanelFrame::addTitleBarWidget(QWidget* widget)
{
    widget->setParent(m_titleBar);
    m_toolsLayout->addWidget(widget);
}

void PanelFrame::addTitleBarLeadingWidget(QWidget* widget)
{
    widget->setParent(m_titleBar);
    // Before the title label (which sits in this layout while left aligned) or, when the
    // title is centred, before the trailing stretch.
    const int titleIndex = m_leadingLayout->indexOf(m_titleLabel);
    const int stretchIndex = m_leadingLayout->count() - 1;
    m_leadingLayout->insertWidget(titleIndex >= 0 ? titleIndex : stretchIndex, widget);
}

void PanelFrame::setTitleCentered(bool centered)
{
    const bool isCentered = m_leadingLayout->indexOf(m_titleLabel) < 0;
    if (centered == isCentered)
        return;
    if (centered) {
        m_leadingLayout->removeWidget(m_titleLabel);
        m_titleGrid->addWidget(m_titleLabel, 0, 1, Qt::AlignCenter);
    } else {
        m_titleGrid->removeWidget(m_titleLabel);
        m_leadingLayout->insertWidget(m_leadingLayout->count() - 1, m_titleLabel);
    }
}

namespace {

/// The Vim focus frame: a border drawn over the panel, ignoring the mouse.
class FocusRing final : public QWidget
{
public:
    explicit FocusRing(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("VimFocusFrame"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        QPen pen(palette().color(QPalette::Highlight), 2);
        pen.setJoinStyle(Qt::MiterJoin);
        painter.setPen(pen);
        painter.drawRect(rect().adjusted(1, 1, -1, -1));
    }
};

} // namespace

void PanelFrame::setVimFocusFrame(bool on)
{
    if (on && !m_focusRing)
        m_focusRing = new FocusRing(this);
    if (!m_focusRing)
        return;
    if (on) {
        m_focusRing->setGeometry(rect());
        m_focusRing->show();
        m_focusRing->raise();
    } else {
        m_focusRing->hide();
    }
}

void PanelFrame::showEvent(QShowEvent* event)
{
    QFrame::showEvent(event);
    // A panel shown after the window was laid out (a switched-in panel) gets its header
    // arranged for its real width, whatever resize events it did or did not get while hidden.
    if ((m_toolRowContent || m_compactMerge) && compactHeaders())
        QTimer::singleShot(0, this, [this] { applyCompactHeader(); });
}

void PanelFrame::resizeEvent(QResizeEvent* event)
{
    QFrame::resizeEvent(event);
    if ((m_toolRowContent || m_compactMerge) && compactHeaders())
        applyCompactHeader();
    if (m_focusRing && m_focusRing->isVisible()) {
        m_focusRing->setGeometry(rect());
        m_focusRing->raise();
    }
}

void PanelFrame::setTitleBarVisible(bool visible)
{
    m_titleBar->setVisible(visible);
    if (m_toolRow)
        m_toolRow->setVisible(visible && !m_toolRowHidden && !m_merged);
}

void PanelFrame::setToolRowVisible(bool visible)
{
    m_toolRowHidden = !visible;
    if (m_toolRow)
        m_toolRow->setVisible(visible && m_titleBar->isVisibleTo(this) && !m_merged);
}

void PanelFrame::setToolRowContent(QWidget* widget)
{
    addToolRowWidget(widget);
    m_toolRowLayout->setContentsMargins(0, 0, 0, 0);
    m_toolRowLayout->setSpacing(0);
    m_toolRowLayout->removeWidget(widget);
    m_toolRowLayout->insertWidget(0, widget, 1);
    // The trailing stretch of addToolRowWidget() would take half of the row.
    delete m_toolRowLayout->takeAt(m_toolRowLayout->count() - 1);
    m_toolRowContent = widget;
    applyCompactHeader();
}

void PanelFrame::addToolRowWidget(QWidget* widget, bool right)
{
    if (!m_toolRow) {
        m_toolRow = new ChromeBar(ChromeBar::Fill::PanelTitle, ChromeBar::BottomLine, this);
        m_toolRow->setObjectName(QStringLiteral("PanelToolRow"));
        m_toolRow->setFixedHeight(style::resolveLook() ? style::kToolbarRowHeight : kTitleBarHeight);
        m_toolRowLayout = new QHBoxLayout(m_toolRow);
        m_toolRowLayout->setContentsMargins(metrics::kSpaceM, 0, metrics::kSpaceS, 0);
        m_toolRowLayout->setSpacing(metrics::kSpaceS);
        m_toolRowLayout->addStretch(1);
        static_cast<QVBoxLayout*>(layout())->insertWidget(0, m_toolRow);
        m_toolRow->setVisible(m_titleBar->isVisibleTo(this) && !m_toolRowHidden && !m_merged);
    }
    widget->setParent(m_toolRow);
    // Left widgets go before the stretch, right widgets after it.
    if (right)
        m_toolRowLayout->addWidget(widget);
    else
        m_toolRowLayout->insertWidget(m_toolRowLayout->count() - 1, widget);
}

QWidget* createPlaceholderContent(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("PlaceholderText"));
    label->setForegroundRole(QPalette::PlaceholderText);
    label->setAlignment(Qt::AlignCenter);
    label->setWordWrap(true);
    label->setMargin(metrics::kSpaceXl);
    return label;
}

PanelFrame* createPlaceholderPanel(const QString& title, const QString& text, QWidget* parent)
{
    auto* panel = new PanelFrame(title, parent);
    panel->setContentWidget(createPlaceholderContent(text));
    return panel;
}

void PanelFrame::saveSplitterSizes(QSettings& settings, const QString& prefix) const
{
    // findChildren() lists them in creation order, the same in every run.
    const QList<QSplitter*> splitters = findChildren<QSplitter*>();
    for (qsizetype i = 0; i < splitters.size(); ++i)
        settings.setValue(prefix + QStringLiteral("splitter%1").arg(i), splitters[i]->saveState());
}

void PanelFrame::restoreSplitterSizes(const QSettings& settings, const QString& prefix)
{
    const QList<QSplitter*> splitters = findChildren<QSplitter*>();
    for (qsizetype i = 0; i < splitters.size(); ++i) {
        const QString key = prefix + QStringLiteral("splitter%1").arg(i);
        if (settings.contains(key))
            splitters[i]->restoreState(settings.value(key).toByteArray());
    }
}

} // namespace kk
