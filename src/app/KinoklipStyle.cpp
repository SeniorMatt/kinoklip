// SPDX-License-Identifier: GPL-3.0-or-later
// KinoklipStyle implementation.
#include "app/KinoklipStyle.h"

#include "ui/common/StyleTokens.h"
#include "ui/common/SmoothMotion.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QAction>
#include <QActionGroup>
#include <QComboBox>
#include <QToolBar>
#include <QFontMetrics>
#include <QIcon>
#include <QPixmap>
#include <QHeaderView>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QSlider>
#include <QStyleFactory>
#include <QStyleOptionComboBox>
#include <QStyleOptionGroupBox>
#include <QStyleOptionHeader>
#include <QStyleOptionMenuItem>
#include <QStyleOptionProgressBar>
#include <QStyleOptionSlider>
#include <QStyleOptionSpinBox>
#include <QStyleOptionTab>
#include <QStyleOptionToolButton>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QToolButton>

#include <algorithm>

namespace kk {

namespace {

namespace tk = kk::style;

/// Colours of @p palette; the last palette's result is kept (controls of one window share it).
const tk::Colors& colorsFor(const QPalette& palette)
{
    static qint64 key = 0;
    static tk::Colors cached;
    if (key != palette.cacheKey() || key == 0) {
        cached = tk::colors(palette);
        key = palette.cacheKey();
    }
    return cached;
}

QColor withAlpha(QColor c, int alpha)
{
    c.setAlpha(alpha);
    return c;
}

bool on(const QStyleOption* o, QStyle::StateFlag f)
{
    return o->state & f;
}

QRectF hairline(const QRect& r)
{
    return QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5);
}

void ring(QPainter* p, const QRectF& r, double radius, const QColor& color)
{
    p->setPen(QPen(color, tk::kFocusLine));
    p->setBrush(Qt::NoBrush);
    p->drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
}

/// A chevron in @p r, pointing @p dir (0 right, 1 down, 2 left, 3 up).
// A tool button whose whole face opens a menu (no separate arrow part).
bool instantMenu(const QStyleOptionToolButton* tb)
{
    return (tb->features & QStyleOptionToolButton::HasMenu)
        && !(tb->features & QStyleOptionToolButton::MenuButtonPopup);
}

void chevron(QPainter* p, const QRectF& r, int dir, const QColor& color, double size = 3.5)
{
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(QPen(color, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p->setBrush(Qt::NoBrush);
    const QPointF c = r.center();
    QPolygonF poly;
    switch (dir) {
    case 0: poly << QPointF(c.x() - size / 2, c.y() - size) << QPointF(c.x() + size / 2, c.y()) << QPointF(c.x() - size / 2, c.y() + size); break;
    case 1: poly << QPointF(c.x() - size, c.y() - size / 2) << QPointF(c.x(), c.y() + size / 2) << QPointF(c.x() + size, c.y() - size / 2); break;
    case 2: poly << QPointF(c.x() + size / 2, c.y() - size) << QPointF(c.x() - size / 2, c.y()) << QPointF(c.x() + size / 2, c.y() + size); break;
    default: poly << QPointF(c.x() - size, c.y() + size / 2) << QPointF(c.x(), c.y() - size / 2) << QPointF(c.x() + size, c.y() + size / 2); break;
    }
    p->drawPolyline(poly);
    p->restore();
}

/// @p icon redrawn in one colour (Resolve tints its toolbar and page bar glyphs like the text).
QIcon tintedIcon(const QIcon& icon, const QSize& size, qreal dpr, const QColor& color, QIcon::State state)
{
    QPixmap pm = icon.pixmap(size, dpr, QIcon::Normal, state);
    if (pm.isNull())
        return icon;
    QPainter q(&pm);
    q.setCompositionMode(QPainter::CompositionMode_SourceIn);
    q.fillRect(pm.rect(), color);
    q.end();
    QIcon out; // the same pixmap for every mode, so the style does not shade it again
    for (QIcon::Mode mode : {QIcon::Normal, QIcon::Active, QIcon::Selected, QIcon::Disabled})
        for (QIcon::State st : {QIcon::Off, QIcon::On})
            out.addPixmap(pm, mode, st);
    return out;
}

bool flag(const QWidget* w, const char* name)
{
    return w && w->property(name).toBool();
}

/// An icon button drawn as a bare glyph (no plate): Resolve's tool bar, transport and panel header
/// buttons grey at rest, light on hover, white when on, red for the selected edit tool.
bool glyphButton(const QWidget* w)
{
    const auto* tb = qobject_cast<const QToolButton*>(w);
    if (!tb || flag(w, "kkPage") || flag(w, "kkTab"))
        return false;
    return flag(w, "kkFrameless")
        || (tb->autoRaise() && !tb->menu() && !tb->icon().isNull() && tb->toolButtonStyle() == Qt::ToolButtonIconOnly);
}

bool selectedToolButton(const QWidget* w)
{
    const auto* tb = qobject_cast<const QToolButton*>(w);
    const QAction* a = tb ? tb->defaultAction() : nullptr;
    return a && a->actionGroup() && a->actionGroup()->isExclusive();
}

/// Brightness of a toolbar glyph for the state flags (the colours of Resolve's tool bar).
QColor glyphColor(const tk::Colors& c, bool enabled, bool hover, bool pressed, bool isOn, bool selectedTool, bool inToolBar = true)
{
    if (!enabled)
        return tk::mix(c.window, c.toolIcon, 0.5);
    if (isOn && selectedTool)
        return c.hot;
    if (isOn)
        return c.toolIconOn;
    if (pressed && c.dark)
        return QColor(144, 144, 146); // R21: held down, a glyph dims back to #909092 (hover is #dcdcdd)
    if (hover && c.dark && !inToolBar)
        return QColor(208, 208, 209); // R21: panel header and viewer glyphs light up a little less than the tool bar's
    return (hover || pressed) ? c.toolIconHover : c.toolIcon;
}

bool isToggleWidget(const QWidget* w)
{
    return tk::isToggle(qobject_cast<const QAbstractButton*>(w));
}

} // namespace

QString KinoklipStyle::key()
{
    return QStringLiteral("Kinoklip");
}

KinoklipStyle::KinoklipStyle()
    : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion")))
{
    setObjectName(key());
}

void KinoklipStyle::polish(QWidget* widget)
{
    QProxyStyle::polish(widget);
    if (widget->inherits("QTipLabel")) {
        const tk::Colors c = tk::colors(widget->palette());
        QPalette pal = widget->palette();
        pal.setColor(QPalette::ToolTipBase, c.tipBase);
        pal.setColor(QPalette::ToolTipText, c.tipText);
        pal.setColor(QPalette::WindowText, c.tipText);
        pal.setColor(QPalette::Window, c.tipBase);
        widget->setPalette(pal);
    }
    if (qobject_cast<QAbstractButton*>(widget) || qobject_cast<QComboBox*>(widget)
        || qobject_cast<QAbstractSpinBox*>(widget) || qobject_cast<QScrollBar*>(widget)
        || qobject_cast<QSlider*>(widget) || qobject_cast<QTabBar*>(widget)
        || qobject_cast<QHeaderView*>(widget))
        widget->setAttribute(Qt::WA_Hover, true);
    if (qobject_cast<QAbstractButton*>(widget))
        smoothmotion::attachHoverFade(widget); // Smooth motion: hover plates fade (spec 270)
}

void KinoklipStyle::unpolish(QWidget* widget)
{
    if (qobject_cast<QAbstractButton*>(widget) || qobject_cast<QComboBox*>(widget)
        || qobject_cast<QAbstractSpinBox*>(widget) || qobject_cast<QScrollBar*>(widget)
        || qobject_cast<QSlider*>(widget) || qobject_cast<QTabBar*>(widget)
        || qobject_cast<QHeaderView*>(widget))
        widget->setAttribute(Qt::WA_Hover, false);
    QProxyStyle::unpolish(widget);
}

// ---- Metrics ---------------------------------------------------------------------------

int KinoklipStyle::pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const
{
    switch (metric) {
    case PM_ScrollBarExtent: return tk::kScrollBar;
    case PM_ScrollBarSliderMin: return tk::kScrollMinSlider;
    case PM_SliderThickness:
    case PM_SliderControlThickness:
    case PM_SliderLength: return tk::kHandleHit;
    case PM_IndicatorWidth:
    case PM_ExclusiveIndicatorWidth: return isToggleWidget(widget) ? tk::kToggleWidth : tk::kIndicator;
    case PM_IndicatorHeight:
    case PM_ExclusiveIndicatorHeight: return isToggleWidget(widget) ? tk::kToggleHeight : tk::kIndicator;
    case PM_CheckBoxLabelSpacing:
    case PM_RadioButtonLabelSpacing: return 6;
    case PM_DefaultFrameWidth:
    case PM_SpinBoxFrameWidth:
    case PM_ComboBoxFrameWidth: return tk::kLine;
    case PM_MenuPanelWidth: return tk::kLine;
    case PM_MenuHMargin: return 0;
    case PM_MenuVMargin: return tk::kMenuPadding;
    case PM_TabBarTabHSpace: return tk::kPaddingH * 2;
    case PM_TabBarTabVSpace: return tk::kPaddingV * 2;
    case PM_TabBarTabShiftHorizontal:
    case PM_TabBarTabShiftVertical: return 0;
    case PM_ButtonShiftHorizontal:
    case PM_ButtonShiftVertical: return 0;
    case PM_ProgressBarChunkWidth: return 1;
    case PM_MenuBarItemSpacing:
    case PM_MenuBarHMargin:
    case PM_MenuBarVMargin:
    case PM_MenuBarPanelWidth: return 0;
    default: break;
    }
    return QProxyStyle::pixelMetric(metric, option, widget);
}

QSize KinoklipStyle::sizeFromContents(
    ContentsType type, const QStyleOption* option, const QSize& size, const QWidget* widget) const
{
    QSize s = QProxyStyle::sizeFromContents(type, option, size, widget);
    switch (type) {
    case CT_PushButton:
    case CT_ComboBox:
    case CT_SpinBox:
    case CT_LineEdit:
        s.setHeight(std::max(s.height(), tk::controlHeight(option ? option->fontMetrics.height() : 0)));
        break;
    case CT_TabBarTab:
        if (const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
            tab && (tab->shape == QTabBar::RoundedNorth || tab->shape == QTabBar::RoundedSouth
                       || tab->shape == QTabBar::TriangularNorth || tab->shape == QTabBar::TriangularSouth))
            s.setHeight(std::max(s.height(), tk::controlHeight(option->fontMetrics.height()) + 4));
        break;
    case CT_HeaderSection:
        s.setHeight(std::max(s.height(), tk::kHeaderHeight));
        break;
    case CT_ToolButton:
        // A button that opens its menu on click gets a chevron after the text instead of
        // Fusion's small corner arrow, which overlaps the label.
        if (const auto* tb = qstyleoption_cast<const QStyleOptionToolButton*>(option);
            tb && instantMenu(tb) && tb->toolButtonStyle != Qt::ToolButtonIconOnly)
            s.setWidth(s.width() + tk::kMenuArrowWidth);
        // Interface bar buttons (R21): 14 px of room each side of the icon and label.
        if (tk::resolveLook() && flag(widget, "kkBarButton"))
            s.setWidth(s.width() + 2 * tk::kBarButtonPad);
        break;
    case CT_MenuItem: {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
        if (!item)
            break;
        if (item->menuItemType == QStyleOptionMenuItem::Separator)
            return QSize(10, tk::kMenuSeparator);
        const QFontMetrics fm(item->font);
        const QString text = item->text.section(QLatin1Char('\t'), 0, 0);
        const QString shortcut = item->text.section(QLatin1Char('\t'), 1);
        int w = tk::kMenuTextIndent + fm.horizontalAdvance(text) + tk::kMenuShortcutPad;
        if (!shortcut.isEmpty())
            w += 24 + fm.horizontalAdvance(shortcut);
        if (item->menuItemType == QStyleOptionMenuItem::SubMenu)
            w += 16; // room for the arrow after long titles
        s = QSize(w, std::max(tk::kMenuItemHeight, fm.height() + 2 * tk::kPaddingV + 1));
        break;
    }
    case CT_MenuBarItem: // tight: the text plus a small padding on each side
        s = QSize(size.width() + 2 * tk::kMenuBarPadding,
            tk::resolveLook() ? tk::kMenuBarHeight // R21: 19 px + 1 px line
                              : std::max(size.height() + 2 * tk::kPaddingV, tk::kMenuItemHeight));
        break;
    default: break;
    }
    return s;
}

QIcon KinoklipStyle::standardIcon(
    StandardPixmap icon, const QStyleOption* option, const QWidget* widget) const
{
    switch (icon) {
    case SP_MessageBoxInformation:
    case SP_MessageBoxWarning:
    case SP_MessageBoxCritical:
    case SP_MessageBoxQuestion:
        if (tk::resolveLook())
            return {};
        break;
    default:
        break;
    }
    return QProxyStyle::standardIcon(icon, option, widget);
}

int KinoklipStyle::styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* returnData) const
{
    switch (hint) {
    case SH_Menu_FadeOutOnHide:
    case SH_Menu_FlashTriggeredItem: return 0; // menus close at once, like Resolve's
    case SH_UnderlineShortcut: return 0; // no always-visible mnemonic underlines, like Resolve
    case SH_EtchDisabledText: return 0;
    case SH_ToolTipLabel_Opacity: return 255;
    case SH_Table_GridLineColor:
        return int(colorsFor(option ? option->palette : QPalette()).border.rgba());
    default: break;
    }
    return QProxyStyle::styleHint(hint, option, widget, returnData);
}

QRect KinoklipStyle::subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget) const
{
    switch (element) {
    case SE_ProgressBarGroove:
    case SE_ProgressBarContents:
    case SE_ProgressBarLabel: return option->rect;
    default: break;
    }
    return QProxyStyle::subElementRect(element, option, widget);
}

QRect KinoklipStyle::subControlRect(
    ComplexControl control, const QStyleOptionComplex* option, SubControl sub, const QWidget* widget) const
{
    switch (control) {
    case CC_ScrollBar: {
        const auto* sb = qstyleoption_cast<const QStyleOptionSlider*>(option);
        if (!sb)
            break;
        const QRect r = sb->rect;
        const bool horizontal = sb->orientation == Qt::Horizontal;
        const int length = horizontal ? r.width() : r.height();
        const int range = sb->maximum - sb->minimum;
        int sliderLen = range > 0 ? int((qint64(sb->pageStep) * length) / (range + sb->pageStep)) : length;
        sliderLen = std::clamp(sliderLen, std::min(tk::kScrollMinSlider, length), length);
        const int pos = range > 0 ? sliderPositionFromValue(sb->minimum, sb->maximum, sb->sliderPosition, length - sliderLen, sb->upsideDown) : 0;
        const auto make = [&](int from, int len) {
            return horizontal ? QRect(r.x() + from, r.y(), len, r.height()) : QRect(r.x(), r.y() + from, r.width(), len);
        };
        switch (sub) {
        case SC_ScrollBarGroove: return r;
        case SC_ScrollBarSlider: return make(pos, sliderLen);
        case SC_ScrollBarSubPage: return make(0, pos);
        case SC_ScrollBarAddPage: return make(pos + sliderLen, length - pos - sliderLen);
        case SC_ScrollBarAddLine:
        case SC_ScrollBarSubLine:
        case SC_ScrollBarFirst:
        case SC_ScrollBarLast: return QRect();
        default: break;
        }
        break;
    }
    case CC_Slider: {
        const auto* sl = qstyleoption_cast<const QStyleOptionSlider*>(option);
        if (!sl)
            break;
        const QRect r = sl->rect;
        const bool horizontal = sl->orientation == Qt::Horizontal;
        const int length = horizontal ? r.width() : r.height();
        const int span = length - tk::kHandleHit;
        const int pos = sliderPositionFromValue(sl->minimum, sl->maximum, sl->sliderPosition, std::max(span, 0), sl->upsideDown);
        if (sub == SC_SliderGroove) {
            return horizontal ? QRect(r.x(), r.center().y() - tk::kHandleHit / 2, r.width(), tk::kHandleHit)
                              : QRect(r.center().x() - tk::kHandleHit / 2, r.y(), tk::kHandleHit, r.height());
        }
        if (sub == SC_SliderHandle) {
            return horizontal ? QRect(r.x() + pos, r.center().y() - tk::kHandleHit / 2, tk::kHandleHit, tk::kHandleHit)
                              : QRect(r.center().x() - tk::kHandleHit / 2, r.y() + pos, tk::kHandleHit, tk::kHandleHit);
        }
        break;
    }
    case CC_SpinBox: {
        const auto* sp = qstyleoption_cast<const QStyleOptionSpinBox*>(option);
        if (!sp)
            break;
        const QRect r = sp->rect;
        const int bw = 0; // no step arrows (Resolve)
        switch (sub) {
        case SC_SpinBoxFrame: return r;
        case SC_SpinBoxUp: return bw ? QRect(r.right() - bw, r.y() + 1, bw, r.height() / 2 - 1) : QRect();
        case SC_SpinBoxDown: return bw ? QRect(r.right() - bw, r.y() + r.height() / 2, bw, r.height() - r.height() / 2 - 1) : QRect();
        case SC_SpinBoxEditField: return r.adjusted(tk::kLine + 2, tk::kLine, -(bw + tk::kLine), -tk::kLine);
        default: break;
        }
        break;
    }
    case CC_ComboBox: {
        const auto* cb = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (!cb)
            break;
        const QRect r = cb->rect;
        switch (sub) {
        case SC_ComboBoxFrame: return r;
        case SC_ComboBoxArrow: return QRect(r.right() - tk::kComboArrow + 1, r.y(), tk::kComboArrow, r.height());
        case SC_ComboBoxEditField:
            return r.adjusted(tk::kLine + 3, tk::kLine, -(tk::kComboArrow + tk::kLine), -tk::kLine);
        case SC_ComboBoxListBoxPopup: return r;
        default: break;
        }
        break;
    }
    case CC_GroupBox: {
        const auto* gb = qstyleoption_cast<const QStyleOptionGroupBox*>(option);
        if (!gb)
            break;
        const int barH = std::max(tk::kHeaderHeight, gb->fontMetrics.height() + 2 * tk::kPaddingV);
        const bool box = gb->subControls & SC_GroupBoxCheckBox;
        const int left = gb->rect.x() + tk::kPaddingH + (box ? tk::kIndicator + 6 : 0);
        switch (sub) {
        case SC_GroupBoxFrame: return gb->rect;
        case SC_GroupBoxCheckBox:
            return QRect(gb->rect.x() + tk::kPaddingH, gb->rect.y() + (barH - tk::kIndicator) / 2, tk::kIndicator, tk::kIndicator);
        case SC_GroupBoxLabel: return QRect(left, gb->rect.y(), gb->rect.right() - tk::kPaddingH - left, barH);
        case SC_GroupBoxContents:
            return gb->rect.adjusted(tk::kPaddingH, barH + tk::kPaddingH, -tk::kPaddingH, -tk::kPaddingH);
        default: break;
        }
        break;
    }
    default: break;
    }
    return QProxyStyle::subControlRect(control, option, sub, widget);
}

// ---- Primitives ------------------------------------------------------------------------

void KinoklipStyle::drawPrimitive(PrimitiveElement element, const QStyleOption* o, QPainter* p, const QWidget* widget) const
{
    const tk::Colors& c = colorsFor(o->palette);
    const bool enabled = on(o, State_Enabled);
    const bool hover = enabled && on(o, State_MouseOver);
    const bool pressed = enabled && on(o, State_Sunken);
    switch (element) {
    case PE_PanelButtonCommand: {
        if (glyphButton(widget) && c.dark)
            return; // a bare glyph: no face of any kind
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        // Resolve: a pill with the panel's own face and a thin grey outline; the outline turns red on
        // hover, a pressed button fills near-black (the default button is only red on hover).
        const bool toolFace = qobject_cast<const QToolButton*>(widget) != nullptr; // framed tool buttons keep the plate
        QColor fill = toolFace ? c.button : QColor(Qt::transparent);
        QColor line = c.border;
        // Smooth motion: the hover look fades in and out (1 without motion or while hovered fully).
        const double fade = smoothmotion::hoverLevel(widget, hover);
        if (toolFace) {
            if (on(o, State_On))
                fill = c.accent;
            else if (pressed)
                fill = c.buttonPressed;
            else if (hover || fade > 0.0)
                fill = tk::mix(c.button, c.buttonHover, fade);
            if (!enabled)
                fill = withAlpha(fill, 140);
        } else if (on(o, State_On)) {
            fill = c.accent;
            line = Qt::transparent;
        } else if (c.dark) {
            // R21 (measured): rest #43474d, hover #ababab, pressed a #17181a fill in a white outline; the
            // default button keeps its red outline in every state but pressed.
            const auto* bo = qstyleoption_cast<const QStyleOptionButton*>(o);
            const bool isDefault = bo && (bo->features & QStyleOptionButton::DefaultButton);
            line = isDefault ? c.hot : QColor(67, 71, 77);
            if (pressed) {
                fill = QColor(23, 24, 26);
                line = QColor(255, 255, 255);
            } else if ((hover || fade > 0.0) && !isDefault) {
                line = tk::mix(line, QColor(171, 171, 171), fade);
            }
        } else if (pressed) {
            fill = c.field;
            line = c.hot;
        } else if (hover) {
            line = c.hot;
        }
        if (!enabled)
            line = withAlpha(line, 90);
        const QRectF pill = QRectF(o->rect).adjusted(0.5, 0.5, -0.5, -0.5);
        const double radius = (c.dark && !toolFace) ? pill.height() / 2 : tk::kRadius;
        p->setPen(line.alpha() ? QPen(line, tk::kLine) : QPen(Qt::NoPen));
        p->setBrush(fill);
        p->drawRoundedRect(pill, radius, radius);
        if (enabled && on(o, State_HasFocus) && on(o, State_KeyboardFocusChange))
            ring(p, QRectF(o->rect), radius, c.focus);
        p->restore();
        return;
    }
    case PE_PanelButtonTool: {
        // Page bar buttons have no hover or pressed plate (Resolve): the current page's square
        // block and underline, and the brighter text on hover, are all they show. A rounded
        // plate here put dark corners on the current page's square block.
        if (flag(widget, "kkPage"))
            return;
        const bool frameless = glyphButton(widget) || flag(widget, "kkTab");
        if (frameless && !flag(widget, "kkTab"))
            return; // a bare glyph: the tint shows the state
        const double fade = smoothmotion::hoverLevel(widget, hover);
        if (!(hover || fade > 0.0 || pressed || (on(o, State_On) && !frameless)))
            return;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        if (pressed || on(o, State_On)) {
            p->setBrush(c.toolPressed);
        } else {
            QColor plate = c.toolHover;
            plate.setAlphaF(plate.alphaF() * fade); // fades in and out
            p->setBrush(plate);
        }
        p->drawRoundedRect(QRectF(o->rect), tk::kRadius, tk::kRadius);
        p->restore();
        return;
    }
    case PE_PanelMenuBar: {
        if (!tk::resolveLook())
            break;
        // R21: the menu bar is as dark as the interface bar, with a near-black line below.
        p->fillRect(o->rect, c.dark ? c.bar : c.window);
        p->fillRect(QRect(o->rect.left(), o->rect.bottom(), o->rect.width(), 1), c.barLine);
        return;
    }
    case PE_FrameDefaultButton:
    case PE_FrameFocusRect: return;
    case PE_PanelLineEdit: {
        const auto* frame = qstyleoption_cast<const QStyleOptionFrame*>(o);
        if (frame && frame->lineWidth <= 0) {
            // Inside a spin box or combo box: they draw the well. A rename editor in an item
            // view has nothing behind it but the item, so it paints its own (issue #107).
            const QWidget* parent = widget ? widget->parentWidget() : nullptr;
            const auto* view = parent ? qobject_cast<const QAbstractItemView*>(parent->parentWidget()) : nullptr;
            if (view && parent == view->viewport())
                p->fillRect(o->rect, c.field);
            return;
        }
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(c.fieldBorder, tk::kLine));
        p->setBrush(c.field);
        p->drawRoundedRect(QRectF(o->rect).adjusted(0.5, 0.5, -0.5, -0.5), tk::kWellRadius, tk::kWellRadius);
        if (enabled && on(o, State_HasFocus))
            ring(p, QRectF(o->rect), tk::kWellRadius, c.hot);
        p->restore();
        return;
    }
    case PE_FrameLineEdit: return;
    case PE_IndicatorCheckBox:
    case PE_IndicatorRadioButton: {
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const bool checked = on(o, State_On);
        const bool partial = on(o, State_NoChange);
        if (element == PE_IndicatorCheckBox && isToggleWidget(widget)) {
            const QRectF track(o->rect.center().x() - tk::kToggleWidth / 2.0 + 0.5, o->rect.center().y() - tk::kToggleHeight / 2.0 + 0.5, tk::kToggleWidth, tk::kToggleHeight);
            p->setPen(Qt::NoPen);
            p->setBrush(hover ? c.wellHover : c.well);
            p->drawRoundedRect(track, track.height() / 2, track.height() / 2);
            const double inset = (tk::kToggleHeight - tk::kToggleDot) / 2.0;
            double x = track.left() + inset;
            if (checked)
                x = track.right() - inset - tk::kToggleDot;
            else if (partial)
                x = track.center().x() - tk::kToggleDot / 2.0;
            QColor dot = checked ? c.accent : c.handle;
            if (!enabled)
                dot = withAlpha(dot, 90);
            else if (hover && !checked)
                dot = dot.lighter(120);
            p->setBrush(dot);
            p->drawEllipse(QRectF(x, track.center().y() - tk::kToggleDot / 2.0, tk::kToggleDot, tk::kToggleDot));
            if (enabled && on(o, State_HasFocus) && on(o, State_KeyboardFocusChange))
                ring(p, track.adjusted(-1, -1, 1, 1), track.height() / 2 + 1, c.focus);
            p->restore();
            return;
        }
        const QRectF box = QRectF(o->rect.center().x() - tk::kIndicator / 2.0 + 0.5, o->rect.center().y() - tk::kIndicator / 2.0 + 0.5, tk::kIndicator, tk::kIndicator);
        const bool radio = element == PE_IndicatorRadioButton;
        const double radius = radio ? box.width() / 2 : tk::kWellRadius;
        p->setPen(Qt::NoPen);
        // Resolve: a near-black box or disc with a dark outline; the mark is white (no red fill).
        QColor fill = c.field;
        if (!enabled)
            fill = withAlpha(fill, 120);
        p->setBrush(fill);
        p->drawRoundedRect(box, radius, radius);
        p->setPen(QPen(enabled ? c.fieldBorder : withAlpha(c.fieldBorder, 120), 1));
        p->setBrush(Qt::NoBrush);
        p->drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
        const QColor mark = !enabled ? c.textDisabled : c.toolIconOn;
        if (radio && checked) {
            p->setPen(Qt::NoPen);
            p->setBrush(mark);
            p->drawEllipse(box.center(), 3.0, 3.0);
        } else if (!radio && checked) {
            p->setPen(QPen(mark, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p->setBrush(Qt::NoBrush);
            QPolygonF tick;
            tick << QPointF(box.left() + 3.5, box.center().y()) << QPointF(box.center().x() - 0.7, box.bottom() - 4.2)
                 << QPointF(box.right() - 3.2, box.top() + 4);
            p->drawPolyline(tick);
        } else if (!radio && partial) {
            p->setPen(QPen(mark, 1.8, Qt::SolidLine, Qt::RoundCap));
            p->drawLine(QPointF(box.left() + 3.5, box.center().y()), QPointF(box.right() - 3.5, box.center().y()));
        }
        if (enabled && on(o, State_HasFocus) && on(o, State_KeyboardFocusChange))
            ring(p, box.adjusted(-1, -1, 1, 1), radius + 1, c.focus);
        p->restore();
        return;
    }
    case PE_IndicatorBranch: {
        if (!(o->state & State_Children))
            return;
        const QRectF r(o->rect);
        const QColor col = hover ? c.text : tk::mix(c.window, c.text, 0.6);
        chevron(p, r, on(o, State_Open) ? 1 : 0, col, 3.0);
        return;
    }
    case PE_Frame:
    case PE_FrameTabWidget:
    case PE_FrameWindow: {
        p->save();
        // R21: a combo box list has the menus' near-black outline.
        const bool comboList = c.dark && widget && widget->inherits("QComboBoxPrivateContainer");
        p->setPen(QPen(comboList ? c.barLine : c.border, 1));
        p->setBrush(Qt::NoBrush);
        p->drawRect(hairline(o->rect));
        p->restore();
        return;
    }
    case PE_FrameGroupBox: return; // drawn with the header bar in drawComplexControl
    case PE_FrameMenu:
    case PE_PanelMenu: {
        // Resolve: the menu is the panel colour inside a near-black outline.
        p->save();
        p->setPen(QPen(c.dark ? c.barLine : c.border, 1));
        p->setBrush(element == PE_FrameMenu ? Qt::NoBrush : QBrush(c.dark ? c.window : c.popup));
        p->drawRect(hairline(o->rect));
        p->restore();
        return;
    }
    case PE_PanelTipLabel: {
        p->save();
        if (c.dark) {
            p->fillRect(o->rect, c.tipBase); // a black box, no outline
        } else {
            p->setPen(QPen(c.border, 1));
            p->setBrush(c.popup);
            p->drawRect(hairline(o->rect));
        }
        p->restore();
        return;
    }
    default: break;
    }
    QProxyStyle::drawPrimitive(element, o, p, widget);
}

// ---- Controls --------------------------------------------------------------------------

void KinoklipStyle::drawControl(ControlElement element, const QStyleOption* o, QPainter* p, const QWidget* widget) const
{
    const tk::Colors& c = colorsFor(o->palette);
    const bool enabled = on(o, State_Enabled);
    switch (element) {
    case CE_PushButtonLabel: {
        if (const auto* bo = qstyleoption_cast<const QStyleOptionButton*>(o);
            bo && c.dark && enabled && (on(o, State_MouseOver) || on(o, State_Sunken)) && !on(o, State_On)) {
            QStyleOptionButton copy(*bo);
            copy.palette.setColor(QPalette::ButtonText, c.toolIconOn);
            copy.palette.setColor(QPalette::WindowText, c.toolIconOn);
            QProxyStyle::drawControl(element, &copy, p, widget);
            return;
        }
        break;
    }
    case CE_TabBarTabShape: {
        const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(o);
        if (!tab)
            break;
        const bool selected = on(o, State_Selected);
        const bool hover = enabled && on(o, State_MouseOver);
        p->save();
        if (hover && !selected) { // Resolve: a grey underline under the hovered tab
            const QRect r = o->rect;
            const QColor grey = c.dark ? QColor(146, 146, 146) : tk::mix(c.window, c.text, 0.45); // R21: #929292
            switch (tab->shape) {
            case QTabBar::RoundedSouth:
            case QTabBar::TriangularSouth: p->fillRect(QRect(r.left(), r.top(), r.width(), tk::kTabUnderline), grey); break;
            case QTabBar::RoundedWest:
            case QTabBar::TriangularWest: p->fillRect(QRect(r.right() - tk::kTabUnderline + 1, r.top(), tk::kTabUnderline, r.height()), grey); break;
            case QTabBar::RoundedEast:
            case QTabBar::TriangularEast: p->fillRect(QRect(r.left(), r.top(), tk::kTabUnderline, r.height()), grey); break;
            default: p->fillRect(QRect(r.left(), r.bottom() - tk::kTabUnderline + 1, r.width(), tk::kTabUnderline), grey); break;
            }
        }
        if (selected) {
            const QRect r = o->rect;
            switch (tab->shape) {
            case QTabBar::RoundedSouth:
            case QTabBar::TriangularSouth: p->fillRect(QRect(r.left(), r.top(), r.width(), tk::kTabUnderline), c.mark); break;
            case QTabBar::RoundedWest:
            case QTabBar::TriangularWest: p->fillRect(QRect(r.right() - tk::kTabUnderline + 1, r.top(), tk::kTabUnderline, r.height()), c.mark); break;
            case QTabBar::RoundedEast:
            case QTabBar::TriangularEast: p->fillRect(QRect(r.left(), r.top(), tk::kTabUnderline, r.height()), c.mark); break;
            default: p->fillRect(QRect(r.left(), r.bottom() - tk::kTabUnderline + 1, r.width(), tk::kTabUnderline), c.mark); break;
            }
        }
        p->restore();
        return;
    }
    case CE_TabBarTabLabel: {
        QStyleOption copy(*o);
        QPalette pal = o->palette;
        const QColor col = on(o, State_Selected) ? c.text : tk::mix(c.window, c.text, enabled ? 0.62 : 0.35);
        pal.setColor(QPalette::WindowText, col);
        pal.setColor(QPalette::ButtonText, col);
        QStyleOptionTab tab(*qstyleoption_cast<const QStyleOptionTab*>(o));
        tab.palette = pal;
        tab.state &= ~State_Selected; // no raised-tab text shift or bold of the base style
        QProxyStyle::drawControl(element, &tab, p, widget);
        return;
    }
    case CE_MenuItem: {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(o);
        if (!item)
            break;
        p->save();
        if (item->menuItemType == QStyleOptionMenuItem::Separator) {
            // Resolve: a full-width 1 px line in a 7 px row.
            p->fillRect(QRect(item->rect.left(), item->rect.top() + tk::kMenuSeparator / 2, item->rect.width(), tk::kLine), c.border);
            p->restore();
            return;
        }
        if (item->menuItemType == QStyleOptionMenuItem::EmptyArea) {
            p->restore();
            return;
        }
        const bool selected = enabled && on(o, State_Selected);
        if (selected)
            p->fillRect(item->rect, c.menuHighlight); // a darker band, the text turns brighter
        const QColor fg = !enabled ? c.menuTextDisabled : selected ? c.menuTextSel : c.menuText;
        const QRect r = item->rect;
        const QRect col(r.left() + 7, r.top(), 9, r.height());
        // Menus with the property kkIconChecked (the page switcher) keep the icon of the checked
        // entry and show the check as a band behind it, as Resolve marks the current page.
        const bool iconChecked = widget && widget->property("kkIconChecked").toBool()
            && !item->icon.isNull();
        if (iconChecked && item->checked && !selected)
            p->fillRect(item->rect, c.menuHighlight);
        if (item->checkType != QStyleOptionMenuItem::NotCheckable && item->checked && !iconChecked) {
            p->setRenderHint(QPainter::Antialiasing);
            if (item->checkType == QStyleOptionMenuItem::Exclusive) {
                p->setPen(Qt::NoPen);
                p->setBrush(fg);
                p->drawEllipse(col.center() + QPointF(0.5, 0.5), 2.5, 2.5);
            } else {
                p->setPen(QPen(fg, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                QPolygonF tick;
                const QPointF m = QPointF(col.center()) + QPointF(0.5, 0.5);
                tick << QPointF(m.x() - 4, m.y() + 0.5) << QPointF(m.x() - 1.5, m.y() + 3) << QPointF(m.x() + 4.2, m.y() - 3.5);
                p->drawPolyline(tick);
            }
        } else if (!item->icon.isNull()) {
            const int side = std::min(16, r.height() - 2);
            const QIcon::Mode mode = enabled ? (selected ? QIcon::Active : QIcon::Normal) : QIcon::Disabled;
            const QPixmap pm = item->icon.pixmap(QSize(side, side), widget ? widget->devicePixelRatioF() : 1.0, mode, item->checked ? QIcon::On : QIcon::Off);
            const QSizeF sz = pm.deviceIndependentSize();
            p->drawPixmap(QPointF(col.center().x() + 0.5 - sz.width() / 2, r.center().y() + 0.5 - sz.height() / 2), pm);
        }
        QRect inner(r.left() + tk::kMenuTextIndent, r.top(), r.width() - tk::kMenuTextIndent - 8, r.height());
        p->setFont(item->font);
        p->setPen(fg);
        const QString text = item->text.section(QLatin1Char('\t'), 0, 0);
        const QString shortcut = item->text.section(QLatin1Char('\t'), 1);
        p->drawText(inner, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextShowMnemonic | Qt::TextDontClip | Qt::TextSingleLine, text);
        if (!shortcut.isEmpty()) {
            // The shortcuts share one column, left aligned (Resolve), set back from the right edge.
            const int reserved = std::max(item->reservedShortcutWidth, QFontMetrics(item->font).horizontalAdvance(shortcut));
            const int x = r.right() + 1 - tk::kMenuShortcutPad - reserved;
            p->drawText(QRect(x, r.top(), reserved + 4, r.height()), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, shortcut);
        }
        if (item->menuItemType == QStyleOptionMenuItem::SubMenu)
            chevron(p, QRectF(r.right() - 16, r.top(), 8, r.height()), 0, fg, 3.5);
        p->restore();
        return;
    }
    case CE_MenuBarEmptyArea: {
        const bool r21 = tk::resolveLook();
        p->fillRect(o->rect, r21 && c.dark ? c.bar : c.window);
        if (r21)
            p->fillRect(QRect(o->rect.left(), o->rect.bottom(), o->rect.width(), 1), c.barLine);
        return;
    }
    case CE_ToolBar: {
        if (!tk::resolveLook())
            break;
        // R21 tool bars: the panel title colour with a near-black line above and below.
        p->fillRect(o->rect, c.dark ? c.header : c.window);
        p->fillRect(QRect(o->rect.left(), o->rect.top(), o->rect.width(), 1), c.barLine);
        p->fillRect(QRect(o->rect.left(), o->rect.bottom(), o->rect.width(), 1), c.barLine);
        return;
    }
    case CE_MenuBarItem: {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(o);
        if (!item)
            break;
        p->save();
        const bool r21 = tk::resolveLook();
        const int line = r21 ? 1 : 0; // R21: the bar's near-black line below
        if (r21) {
            p->fillRect(o->rect, c.dark ? c.bar : c.window);
            p->fillRect(QRect(o->rect.left(), o->rect.bottom(), o->rect.width(), 1), c.barLine);
        }
        if (!r21 && (on(o, State_Selected) || on(o, State_Sunken))) { // R21: the title only turns white
            p->setPen(Qt::NoPen);
            p->setBrush(c.toolPressed);
            p->drawRect(o->rect.adjusted(0, 0, 0, -line));
        }
        // R21: menu titles are dim grey (#8c8c8c), white while open.
        const bool open = on(o, State_Selected) || on(o, State_Sunken);
        p->setPen(!enabled ? c.textDisabled : (r21 && !open) ? tk::mix(c.window, c.text, 0.65) : c.text);
        p->setFont(item->font);
        p->drawText(o->rect.adjusted(0, 0, 0, -line),
            Qt::AlignCenter | (r21 ? Qt::TextHideMnemonic : Qt::TextShowMnemonic) | Qt::TextSingleLine,
            item->text);
        p->restore();
        return;
    }
    case CE_ProgressBarGroove: {
        const int h = tk::kProgressHeight;
        const QRectF r(o->rect.x(), o->rect.center().y() - h / 2.0 + 0.5, o->rect.width(), h);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(c.well);
        p->drawRoundedRect(r, h / 2.0, h / 2.0);
        p->restore();
        return;
    }
    case CE_ProgressBarContents: {
        const auto* pb = qstyleoption_cast<const QStyleOptionProgressBar*>(o);
        if (!pb)
            break;
        const int h = tk::kProgressHeight;
        const double span = pb->maximum - pb->minimum;
        const double t = span > 0 ? double(pb->progress - pb->minimum) / span : 0.0;
        QRectF r(o->rect.x(), o->rect.center().y() - h / 2.0 + 0.5, o->rect.width(), h);
        if (span <= 0) { // busy: a sliding chunk (the position follows the progress counter)
            const double w = r.width() * 0.3;
            r = QRectF(r.x() + (r.width() - w) * ((pb->progress % 100) / 100.0), r.y(), w, r.height());
        } else {
            r.setWidth(std::max(double(h), r.width() * std::clamp(t, 0.0, 1.0)));
            if (t <= 0)
                return;
        }
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(enabled ? c.accent : withAlpha(c.accent, 100));
        p->drawRoundedRect(r, h / 2.0, h / 2.0);
        p->restore();
        return;
    }
    case CE_ItemViewItem: {
        // Resolve: a combo box list and a settings sidebar highlight like a menu: a darker band, brighter text.
        if (c.dark && widget && widget->parentWidget() && widget->parentWidget()->inherits("QComboBoxPrivateContainer")) {
            if (const auto* vi = qstyleoption_cast<const QStyleOptionViewItem*>(o)) {
                const bool lit = enabled && (on(o, State_Selected) || on(o, State_MouseOver));
                if (lit)
                    p->fillRect(o->rect, c.menuHighlight);
                QStyleOptionViewItem copy(*vi);
                copy.state &= ~(State_Selected | State_MouseOver);
                const QColor fg = !enabled ? c.menuTextDisabled : lit ? c.menuTextSel : c.menuText;
                copy.palette.setColor(QPalette::Text, fg);
                copy.palette.setColor(QPalette::WindowText, fg);
                copy.palette.setColor(QPalette::HighlightedText, fg);
                QProxyStyle::drawControl(element, &copy, p, widget);
                return;
            }
        }
        break;
    }
    case CE_HeaderSection: {
        p->save();
        p->fillRect(o->rect, (enabled && on(o, State_MouseOver)) ? tk::mix(c.header, c.text, 0.06) : c.header);
        p->setPen(c.border);
        p->drawLine(o->rect.bottomLeft(), o->rect.bottomRight());
        const auto* h = qstyleoption_cast<const QStyleOptionHeader*>(o);
        if (!h || h->position != QStyleOptionHeader::End)
            p->drawLine(o->rect.topRight() + QPoint(0, 4), o->rect.bottomRight() - QPoint(0, 4));
        p->restore();
        return;
    }
    case CE_Splitter: {
        p->fillRect(o->rect, on(o, State_MouseOver) || on(o, State_Sunken) ? c.toolPressed : tk::mix(c.window, QColor(0, 0, 0), c.dark ? 0.3 : 0.08));
        return;
    }
    default: break;
    }
    QProxyStyle::drawControl(element, o, p, widget);
}

void KinoklipStyle::drawComplexControl(ComplexControl control, const QStyleOptionComplex* o, QPainter* p, const QWidget* widget) const
{
    const tk::Colors& c = colorsFor(o->palette);
    const bool enabled = on(o, State_Enabled);
    const bool hover = enabled && on(o, State_MouseOver);
    switch (control) {
    case CC_ScrollBar: {
        const auto* sb = qstyleoption_cast<const QStyleOptionSlider*>(o);
        if (!sb)
            break;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const QRect slider = subControlRect(control, o, SC_ScrollBarSlider, widget);
        const bool horizontal = sb->orientation == Qt::Horizontal;
        const bool scrollable = sb->maximum > sb->minimum;
        if (c.dark) {
            // Resolve: a track with a pill thumb in a near-black outline; hover and drag change nothing.
            if (!scrollable) {
                p->restore();
                return;
            }
            p->fillRect(o->rect, enabled ? c.scrollTrack : withAlpha(c.scrollTrack, 120));
            QRectF thumb(slider);
            thumb = horizontal ? thumb.adjusted(0, 1, 0, -1) : thumb.adjusted(1, 0, -1, 0);
            const QRectF edge = thumb.adjusted(0.5, 0.5, -0.5, -0.5);
            const double radius = std::min(edge.width(), edge.height()) / 2;
            p->setPen(QPen(c.barLine, 1));
            p->setBrush(enabled ? c.scrollThumb : withAlpha(c.scrollThumb, 90));
            p->drawRoundedRect(edge, radius, radius);
            p->restore();
            return;
        }
        const bool grabbed = on(o, State_Sunken) && (sb->activeSubControls & SC_ScrollBarSlider);
        const bool over = hover && (sb->activeSubControls & SC_ScrollBarSlider);
        QColor col = tk::mix(c.window, c.text, c.dark ? 0.22 : 0.30);
        if (grabbed)
            col = tk::mix(c.window, c.text, 0.50);
        else if (over)
            col = tk::mix(c.window, c.text, 0.36);
        const int thin = 4; // thin bar inside the scroll bar's hit area, wider on hover
        const int w = (over || grabbed) ? tk::kScrollBar - 2 : thin;
        QRectF bar = QRectF(slider);
        if (horizontal)
            bar = QRectF(slider.x(), slider.center().y() - w / 2.0 + 0.5, slider.width(), w);
        else
            bar = QRectF(slider.center().x() - w / 2.0 + 0.5, slider.y(), w, slider.height());
        if (scrollable) {
            p->setPen(Qt::NoPen);
            p->setBrush(enabled ? col : withAlpha(col, 80));
            p->drawRoundedRect(bar, w / 2.0, w / 2.0);
        }
        p->restore();
        return;
    }
    case CC_Slider: {
        const auto* sl = qstyleoption_cast<const QStyleOptionSlider*>(o);
        if (!sl)
            break;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const bool horizontal = sl->orientation == Qt::Horizontal;
        const QRect groove = subControlRect(control, o, SC_SliderGroove, widget);
        const QRect handle = subControlRect(control, o, SC_SliderHandle, widget);
        QRectF line;
        if (horizontal)
            line = QRectF(groove.x(), groove.center().y() - tk::kGroove / 2.0 + 0.5, groove.width(), tk::kGroove);
        else
            line = QRectF(groove.center().x() - tk::kGroove / 2.0 + 0.5, groove.y(), tk::kGroove, groove.height());
        p->setPen(Qt::NoPen);
        p->setBrush(enabled ? c.groove : withAlpha(c.groove, 100));
        p->drawRoundedRect(line, tk::kGroove / 2.0, tk::kGroove / 2.0);
        if (flag(widget, "kkFilled") && sl->maximum > sl->minimum) {
            // A volume-like slider: the groove is filled from its start up to the handle (as in Resolve).
            QRectF part = line;
            if (horizontal)
                part.setRight(QRectF(handle).center().x());
            else
                part.setTop(QRectF(handle).center().y());
            p->setBrush(enabled ? c.mark : withAlpha(c.mark, 100));
            p->drawRoundedRect(part, tk::kGroove / 2.0, tk::kGroove / 2.0);
        }
        const bool grabbed = on(o, State_Sunken) && (sl->activeSubControls & SC_SliderHandle);
        QColor col = c.handle;
        if (!c.dark) {
            if (grabbed)
                col = c.accent;
            else if (hover && (sl->activeSubControls & SC_SliderHandle))
                col = col.lighter(120);
        }
        p->setBrush(enabled ? col : withAlpha(col, 90));
        p->drawEllipse(QRectF(handle).center(), tk::kHandle / 2.0 - 1.0, tk::kHandle / 2.0 - 1.0);
        if (enabled && on(o, State_HasFocus) && on(o, State_KeyboardFocusChange)) {
            p->setPen(QPen(c.focus, tk::kFocusLine));
            p->setBrush(Qt::NoBrush);
            p->drawEllipse(QRectF(handle).center(), tk::kHandle / 2.0 + 1.0, tk::kHandle / 2.0 + 1.0);
        }
        p->restore();
        return;
    }
    case CC_SpinBox: {
        const auto* sp = qstyleoption_cast<const QStyleOptionSpinBox*>(o);
        if (!sp)
            break;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        if (sp->frame) {
            p->setPen(QPen(c.fieldBorder, tk::kLine));
            p->setBrush(c.field);
            p->drawRoundedRect(QRectF(o->rect).adjusted(0.5, 0.5, -0.5, -0.5), tk::kWellRadius, tk::kWellRadius);
            if (enabled && on(o, State_HasFocus))
                ring(p, QRectF(o->rect), tk::kWellRadius, c.hot);
        }
        p->restore();
        if (false) { // Resolve's number fields are plain boxes: no step arrows (wheel, keys and drag still step)
            const QRect up = subControlRect(control, o, SC_SpinBoxUp, widget);
            const QRect down = subControlRect(control, o, SC_SpinBoxDown, widget);
            const bool upOn = sp->stepEnabled & QAbstractSpinBox::StepUpEnabled;
            const bool downOn = sp->stepEnabled & QAbstractSpinBox::StepDownEnabled;
            const QColor col = tk::mix(c.well, c.text, 0.65);
            chevron(p, QRectF(up), 3, upOn ? col : c.textDisabled, 2.5);
            chevron(p, QRectF(down), 1, downOn ? col : c.textDisabled, 2.5);
        }
        return;
    }
    case CC_ComboBox: {
        const auto* cb = qstyleoption_cast<const QStyleOptionComboBox*>(o);
        if (!cb)
            break;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        if (cb->frame) {
            p->setPen(QPen(c.fieldBorder, tk::kLine));
            p->setBrush(c.field);
            p->drawRoundedRect(QRectF(o->rect).adjusted(0.5, 0.5, -0.5, -0.5), tk::kWellRadius, tk::kWellRadius);
            if (enabled && on(o, State_HasFocus))
                ring(p, QRectF(o->rect), tk::kWellRadius, c.hot);
        }
        p->restore();
        chevron(p, QRectF(subControlRect(control, o, SC_ComboBoxArrow, widget)), 1,
            enabled ? tk::mix(c.field, c.text, 0.7) : c.textDisabled, 3.0);
        return;
    }
    case CC_ToolButton: {
        const bool page = flag(widget, "kkPage");
        const bool tab = flag(widget, "kkTab");
        if (const auto* tb = qstyleoption_cast<const QStyleOptionToolButton*>(o);
            tb && instantMenu(tb) && tb->toolButtonStyle != Qt::ToolButtonIconOnly && !page && !tab) {
            // A dropdown-like button (mixer FX and bus slots) is framed like a combo box, so
            // it does not look like a label beside the combo boxes of the same strip.
            if (flag(widget, "kkWell")) {
                p->save();
                p->setRenderHint(QPainter::Antialiasing);
                p->setPen(QPen(c.border, tk::kLine));
                p->setBrush(hover || on(o, State_Sunken) ? c.wellHover : c.well);
                p->drawRoundedRect(QRectF(o->rect).adjusted(0.5, 0.5, -0.5, -0.5), tk::kWellRadius, tk::kWellRadius);
                p->restore();
            }
            // Draw the button without Fusion's corner arrow in the room left of a chevron.
            QStyleOptionToolButton copy(*tb);
            copy.features &= ~QStyleOptionToolButton::HasMenu;
            copy.rect.setRight(o->rect.right() - tk::kMenuArrowWidth + 4);
            const QRect arrow(o->rect.right() - tk::kMenuArrowWidth + 1, o->rect.top(), tk::kMenuArrowWidth, o->rect.height());
            drawComplexControl(control, &copy, p, widget);
            chevron(p, QRectF(arrow).adjusted(0, 0, -3, 0), 1,
                enabled ? tk::mix(c.window, c.text, 0.9) : c.textDisabled, 3.0);
            return;
        }
        if (!glyphButton(widget) && !page && !tab)
            break;
        // Bar buttons (top toolbar, page bar, tab-like tool buttons): no frame; the current one has
        // brighter text and icon, the rest dimmer; the icon is tinted like the text.
        const auto* tb = qstyleoption_cast<const QStyleOptionToolButton*>(o);
        if (!tb)
            break;
        QStyleOptionToolButton copy(*tb);
        QPalette pal = o->palette;
        const QColor bright = c.dark ? QColor(255, 255, 255) : QColor(0, 0, 0); // current: white (7:1 and more)
        // R21: a hovered button keeps its dim label; only the icon lights up (light grey, or coloured on a
        // page button, which also gets a grey line).
        const bool current = on(o, State_On) || (hover && !tk::resolveLook());
        // Page bar: the other pages are dim grey like R21's; elsewhere clearly readable.
        const bool glyphOnly = glyphButton(widget) && tb->toolButtonStyle == Qt::ToolButtonIconOnly && c.dark;
        const QColor col = glyphOnly ? glyphColor(c, enabled, hover, on(o, State_Sunken), on(o, State_On), selectedToolButton(widget),
                                                    widget && qobject_cast<const QToolBar*>(widget->parentWidget()))
                         : current ? bright
                                   : tk::mix(c.window, c.text,
                                         !enabled ? 0.4
                                             : tk::resolveLook() ? (page ? (c.dark ? 0.6 : 0.78) : 0.65)
                                                                 : (page ? (c.dark ? 0.42 : 0.78) : 0.9));
        pal.setColor(QPalette::ButtonText, col);
        pal.setColor(QPalette::WindowText, col);
        copy.palette = pal;
        copy.state |= State_AutoRaise; // Fusion then asks for the (empty) tool plate, not a button face
        if (glyphOnly)
            copy.iconSize = copy.iconSize.boundedTo(QSize(tk::kIconMax, tk::kIconMax));
        if (!tb->icon.isNull() && page && on(o, State_On) && enabled && tk::resolveLook())
            // The current page keeps its multicoloured icon: the Kinoklip set's <name>-active.svg
            // (QIcon::On state) is drawn untinted by the icon engine.
            copy.icon = tb->icon;
        else if (!tb->icon.isNull() && page && hover && enabled && tk::resolveLook()) {
            // Hovered page: the coloured (active) icon, the label stays dim.
            const QPixmap pm = tb->icon.pixmap(copy.iconSize, widget->devicePixelRatioF(), QIcon::Normal, QIcon::On);
            QIcon lit;
            for (QIcon::Mode mode : {QIcon::Normal, QIcon::Active, QIcon::Selected, QIcon::Disabled})
                lit.addPixmap(pm, mode, QIcon::Off);
            copy.icon = lit;
        } else if (!tb->icon.isNull())
            copy.icon = tintedIcon(tb->icon, copy.iconSize, widget->devicePixelRatioF(),
                (hover && !on(o, State_On) && enabled && tk::resolveLook() && c.dark && !glyphOnly) ? c.toolIconHover : col,
                on(o, State_On) ? QIcon::On : QIcon::Off);
        if (page && on(o, State_On))
            p->fillRect(o->rect, c.pageActive);
        QProxyStyle::drawComplexControl(control, &copy, p, widget);
        if (page && on(o, State_On) && tk::resolveLook()) { // R21: a 2 px red line under the current page
            const int h = tk::kPageUnderline;
            p->fillRect(QRect(o->rect.left(), o->rect.bottom() - h + 1, o->rect.width(), h), c.mark);
        }
        if (page && hover && !on(o, State_On)) { // hovered page: a grey underline and the brighter label
            const int h = tk::kPageUnderline;
            p->fillRect(QRect(o->rect.left(), o->rect.bottom() - h + 1, o->rect.width(), h), c.dark ? QColor(146, 146, 146) : tk::mix(c.window, c.text, 0.55));
        }
        if (tab && on(o, State_On)) { // the current page is the near-black tile only
            const int h = tk::kTabUnderline;
            p->fillRect(QRect(o->rect.left(), o->rect.bottom() - h + 1, o->rect.width(), h), c.mark);
        }
        return;
    }
    case CC_GroupBox: {
        const auto* gb = qstyleoption_cast<const QStyleOptionGroupBox*>(o);
        if (!gb)
            break;
        // Header bar over the full width with the title; the body is not framed.
        const QFontMetrics fm(gb->fontMetrics);
        const int barH = std::max(tk::kHeaderHeight, fm.height() + 2 * tk::kPaddingV);
        const QRect bar(o->rect.x(), o->rect.y(), o->rect.width(), barH);
        p->save();
        p->fillRect(bar, c.header);
        p->setPen(enabled ? c.text : c.textDisabled);
        p->drawText(subControlRect(control, o, SC_GroupBoxLabel, widget), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextShowMnemonic, gb->text);
        p->restore();
        if (gb->subControls & SC_GroupBoxCheckBox) {
            QStyleOptionButton box;
            box.QStyleOption::operator=(*o);
            box.rect = subControlRect(control, o, SC_GroupBoxCheckBox, widget);
            drawPrimitive(PE_IndicatorCheckBox, &box, p, widget);
        }
        return;
    }
    default: break;
    }
    QProxyStyle::drawComplexControl(control, o, p, widget);
}

} // namespace kk
