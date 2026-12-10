// SPDX-License-Identifier: GPL-3.0-or-later
// RenderPresetRow implementation.
#include "ui/deliver/RenderPresetRow.h"

#include "ui/common/Metrics.h"

#include <QButtonGroup>
#include <QFontMetrics>
#include <QAction>
#include <QApplication>
#include <QHBoxLayout>
#include <QMenu>
#include <QWheelEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextLayout>
#include <QToolButton>

#include <algorithm>

namespace kk {

namespace {
constexpr int kTileWidth = 84; ///< px; compact: "YouTube 1080p" wraps onto two lines
constexpr int kTileIconSize = 20;
constexpr int kTextLines = 2;
constexpr char kIdProperty[] = "kkPresetId";

/// @p text wrapped into at most kTextLines lines of @p width px; the last line is elided.
QString twoLineText(const QString& text, const QFont& font, int width)
{
    const QFontMetrics metrics(font);
    QTextLayout layout(text, font);
    layout.beginLayout();
    QStringList lines;
    int start = 0;
    while (true) {
        QTextLine line = layout.createLine();
        if (!line.isValid())
            break;
        line.setLineWidth(width);
        if (lines.size() == kTextLines - 1) {
            lines.append(metrics.elidedText(text.mid(start), Qt::ElideRight, width));
            break;
        }
        // A word longer than the tile would overflow the line: elide it (the tooltip has it).
        lines.append(metrics.elidedText(
            text.mid(line.textStart(), line.textLength()).trimmed(), Qt::ElideRight, width));
        start = line.textStart() + line.textLength();
    }
    layout.endLayout();
    return lines.join(QLatin1Char('\n'));
}

QToolButton* arrowButton(Qt::ArrowType arrow, const QString& tip)
{
    auto* button = new QToolButton;
    button->setArrowType(arrow);
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setToolTip(tip);
    button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    return button;
}
} // namespace

RenderPresetRow::RenderPresetRow(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("RenderPresetStrip"));
    m_group = new QButtonGroup(this);
    m_group->setExclusive(true);

    m_strip = new QWidget;
    m_stripLayout = new QHBoxLayout(m_strip);
    m_stripLayout->setContentsMargins(0, 0, 0, 0);
    m_stripLayout->setSpacing(metrics::kSpaceXs);
    m_stripLayout->addStretch(1);

    m_scroll = new QScrollArea;
    m_scroll->setWidget(m_strip);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_scroll->viewport()->installEventFilter(this); // wheel scrolls sideways
    m_strip->setAutoFillBackground(false);

    m_left = arrowButton(Qt::LeftArrow, tr("Previous presets"));
    m_right = arrowButton(Qt::RightArrow, tr("More presets"));
    connect(m_left, &QToolButton::clicked, this, [this] { scrollBy(-1); });
    connect(m_right, &QToolButton::clicked, this, [this] { scrollBy(1); });
    connect(m_scroll->horizontalScrollBar(), &QScrollBar::valueChanged, this,
        &RenderPresetRow::updateArrows);
    connect(m_scroll->horizontalScrollBar(), &QScrollBar::rangeChanged, this,
        &RenderPresetRow::updateArrows);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_left);
    layout->addWidget(m_scroll, 1);
    layout->addWidget(m_right);

    m_dropDown = new QToolButton;
    m_dropDown->setObjectName(QStringLiteral("PresetDropDown"));
    m_dropDown->setArrowType(Qt::DownArrow);
    m_dropDown->setAutoRaise(true);
    m_dropDown->setFocusPolicy(Qt::NoFocus);
    m_dropDown->setToolTip(tr("All presets"));
    m_dropDown->setPopupMode(QToolButton::InstantPopup);
    m_dropDown->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    m_menu = new QMenu(m_dropDown);
    m_menu->setObjectName(QStringLiteral("PresetDropDownMenu"));
    m_dropDown->setMenu(m_menu);
    connect(m_menu, &QMenu::aboutToShow, this, [this] { populateMenu(nullptr); });
    layout->addWidget(m_dropDown);

    connect(m_group, &QButtonGroup::buttonClicked, this, [this](QAbstractButton* button) {
        emit presetClicked(button->property(kIdProperty).toString());
    });
    updateArrows();
}

void RenderPresetRow::clear()
{
    m_entries.clear();
    m_menu->clear();
    for (QAbstractButton* button : m_group->buttons()) {
        m_group->removeButton(button);
        delete button;
    }
}

void RenderPresetRow::addPreset(const QString& id, const QString& name, const QIcon& icon,
    const QString& toolTip, const QString& group)
{
    m_entries.append({id, name, toolTip, group, icon});
    populateMenu(nullptr);
    auto* tile = new QToolButton(m_strip);
    tile->setObjectName(QStringLiteral("PresetTile_") + id);
    tile->setProperty(kIdProperty, id);
    tile->setCheckable(true);
    tile->setAutoRaise(true);
    tile->setFocusPolicy(Qt::NoFocus);
    tile->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    tile->setIcon(icon);
    tile->setIconSize(QSize(kTileIconSize, kTileIconSize));
    const int textWidth = kTileWidth - 2 * metrics::kSpaceS;
    tile->setText(twoLineText(name, tile->font(), textWidth));
    tile->setToolTip(toolTip.isEmpty() ? name : name + QLatin1Char('\n') + toolTip);
    tile->setFixedWidth(kTileWidth);
    // Every tile reserves two text lines, so the row height never depends on the names.
    const int height
        = kTileIconSize + kTextLines * tile->fontMetrics().lineSpacing() + 2 * metrics::kSpaceS;
    tile->setFixedHeight(height);
    m_scroll->setFixedHeight(height);
    m_rowHeight = height;
    m_group->addButton(tile);
    m_stripLayout->insertWidget(m_stripLayout->count() - 1, tile);
}

void RenderPresetRow::populateMenu(QMenu* menu)
{
    if (!menu)
        menu = m_menu; // (called with null after each added preset to keep the drop-down current)
    menu->clear();
    QString group;
    bool first = true;
    for (const Entry& entry : std::as_const(m_entries)) {
        if (first || entry.group != group) {
            group = entry.group;
            if (!group.isEmpty())
                menu->addSection(group);
            else if (!first)
                menu->addSeparator();
            first = false;
        }
        QAction* action = menu->addAction(entry.icon, entry.name);
        action->setToolTip(entry.toolTip);
        action->setCheckable(true);
        action->setChecked(entry.id == current());
        connect(action, &QAction::triggered, this, [this, id = entry.id] {
            setCurrent(id);
            emit presetClicked(id);
        });
    }
}

void RenderPresetRow::setCurrent(const QString& id)
{
    QToolButton* match = tile(id);
    if (!match) {
        // An exclusive group cannot uncheck its last button: lift exclusivity briefly.
        m_group->setExclusive(false);
        for (QAbstractButton* button : m_group->buttons())
            button->setChecked(false);
        m_group->setExclusive(true);
        return;
    }
    match->setChecked(true);
    m_scroll->ensureWidgetVisible(match, 0, 0);
}

bool RenderPresetRow::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_scroll->viewport() && event->type() == QEvent::Wheel) {
        auto* wheel = static_cast<QWheelEvent*>(event);
        const QPoint delta = wheel->angleDelta();
        QScrollBar* bar = m_scroll->horizontalScrollBar();
        if (bar->maximum() > 0 && (delta.y() != 0 || delta.x() != 0)) {
            const int amount = delta.x() != 0 ? delta.x() : delta.y();
            bar->setValue(bar->value() - amount * kTileWidth / 120 / 2);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QString RenderPresetRow::current() const
{
    QAbstractButton* checked = m_group->checkedButton();
    return checked ? checked->property(kIdProperty).toString() : QString();
}

int RenderPresetRow::count() const
{
    return int(m_group->buttons().size());
}

QToolButton* RenderPresetRow::tile(const QString& id) const
{
    if (id.isEmpty())
        return nullptr;
    for (QAbstractButton* button : m_group->buttons()) {
        if (button->property(kIdProperty).toString() == id)
            return static_cast<QToolButton*>(button);
    }
    return nullptr;
}

void RenderPresetRow::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateArrows();
}

void RenderPresetRow::scrollBy(int direction)
{
    QScrollBar* bar = m_scroll->horizontalScrollBar();
    // One page minus one tile, so the last visible tile stays as orientation.
    const int step = std::max(kTileWidth, m_scroll->viewport()->width() - kTileWidth);
    bar->setValue(bar->value() + direction * step);
}

void RenderPresetRow::updateArrows()
{
    const QScrollBar* bar = m_scroll->horizontalScrollBar();
    const bool scrollable = bar->maximum() > 0;
    m_left->setVisible(scrollable);
    m_right->setVisible(scrollable);
    m_left->setEnabled(bar->value() > bar->minimum());
    m_right->setEnabled(bar->value() < bar->maximum());
}

} // namespace kk
