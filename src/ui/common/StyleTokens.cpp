// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/common/StyleTokens.h"

#include "core/Preferences.h"
#include "ui/common/SchemeColors.h"

#include <QAbstractButton>
#include <QApplication>
#include <QSettings>
#include <QStyle>

#include <algorithm>

namespace kk::style {

int controlHeight(int fontHeight)
{
    return std::max(kControlHeight, fontHeight + 2 * kPaddingV + 2);
}

QColor mix(const QColor& a, const QColor& b, double t)
{
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
        a.blueF() + (b.blueF() - a.blueF()) * t, a.alphaF() + (b.alphaF() - a.alphaF()) * t);
}

Colors colors(const QPalette& p)
{
    Colors c;
    c.window = p.color(QPalette::Active, QPalette::Window);
    c.text = p.color(QPalette::Active, QPalette::WindowText);
    c.textDisabled = p.color(QPalette::Disabled, QPalette::WindowText);
    c.dark = c.window.lightness() < 128;
    const QColor black(0, 0, 0), white(255, 255, 255);
    if (c.dark) {
        c.well = mix(c.window, black, 0.38);
        c.wellHover = mix(c.well, c.text, 0.06);
        c.popup = mix(c.window, black, 0.30);
        c.header = mix(c.window, black, 0.18);
    } else {
        c.well = p.color(QPalette::Active, QPalette::Base);
        c.wellHover = mix(c.well, black, 0.03);
        c.popup = p.color(QPalette::Active, QPalette::Base);
        c.header = mix(c.window, black, 0.06);
    }
    c.button = p.color(QPalette::Active, QPalette::Button);
    c.buttonHover = c.dark ? mix(c.button, white, 0.08) : mix(c.button, black, 0.05);
    c.buttonPressed = c.dark ? mix(c.button, black, 0.25) : mix(c.button, black, 0.14);
    c.border = mix(c.window, c.text, c.dark ? 0.14 : 0.22);
    c.accent = p.color(QPalette::Active, QPalette::Highlight);
    c.accentText = p.color(QPalette::Active, QPalette::HighlightedText);
    c.focus = c.accent;
    c.groove = c.dark ? mix(c.window, black, 0.45) : mix(c.window, black, 0.18);
    c.handle = mix(c.window, c.text, c.dark ? 0.72 : 0.45);
    c.toolHover = mix(c.window, c.text, 0.10);
    c.toolPressed = mix(c.window, c.text, 0.18);
    c.mark = schemeColors().focus.isValid() ? schemeColors().focus : c.accent;
    c.bar = c.dark ? mix(c.window, black, 0.43) : mix(c.window, black, 0.1);
    c.barLine = c.dark ? mix(c.window, black, 0.78) : mix(c.window, black, 0.25);
    c.pageActive = c.dark ? black : mix(c.window, white, 0.5);
    c.faderCap = mix(c.window, c.text, c.dark ? 0.62 : 0.3);
    c.faderCapLine = mix(c.faderCap, black, 0.65);
    c.faderGroove = c.groove;
    c.knobBody = c.dark ? mix(c.window, black, 0.30) : mix(c.window, black, 0.06);
    c.knobArc = c.mark;
    c.wheelDisc = c.dark ? mix(c.window, black, 0.45) : mix(c.window, black, 0.12);
    c.wheelRingOuter = c.dark ? mix(c.window, black, 0.75) : mix(c.window, black, 0.25);
    c.wheelLine = mix(c.wheelDisc, c.text, 0.22);
    c.nodeFill = c.dark ? mix(c.window, black, 0.28) : mix(c.window, white, 0.5);
    {
        const bool redish = c.accent.hslHue() < 20 || c.accent.hslHue() > 340;
        // The Resolve look is always red: the Kinoklip scheme's Highlight is a grey-violet (selection
        // rows), while the focus decoration (c.mark) is the red.
        c.hot = (c.dark && (redish || resolveLook())) ? QColor(230, 75, 61) : c.accent;
        c.field = c.dark ? mix(c.window, black, 0.22) : c.well;
        c.fieldBorder = c.dark ? mix(c.window, black, 0.82) : c.border;
        c.toolIcon = c.dark ? QColor(132, 132, 132) : mix(c.window, c.text, 0.6);
        c.toolIconHover = c.dark ? QColor(220, 220, 221) : c.text;
        c.toolIconOn = c.dark ? white : black;
        c.menuHighlight = c.dark ? c.field : mix(c.window, black, 0.08);
        c.menuText = c.dark ? mix(c.window, c.text, 0.82) : c.text;
        c.menuTextSel = c.dark ? QColor(232, 238, 242) : c.text;
        c.menuTextDisabled = mix(c.window, c.text, 0.32);
        c.scrollTrack = c.dark ? mix(c.window, white, 0.025) : mix(c.window, black, 0.04);
        c.scrollThumb = c.dark ? QColor(90, 95, 102) : mix(c.window, black, 0.35);
        c.handle = c.dark ? QColor(145, 145, 145) : c.handle; // slider knob (R21 #919191), the same in every state
        c.tipBase = c.dark ? black : p.color(QPalette::Active, QPalette::ToolTipBase);
        c.tipText = c.dark ? QColor(238, 242, 246) : p.color(QPalette::Active, QPalette::ToolTipText);
    }
    c.nodeBorder = c.dark ? mix(c.window, black, 0.6) : mix(c.window, black, 0.25);
    return c;
}

namespace {
int s_resolveOverride = -1;
int s_resolveLive = -1; ///< set by setResolveLook(): the value of the running session
}

bool resolveLook()
{
    if (s_resolveOverride >= 0)
        return s_resolveOverride != 0;
    if (s_resolveLive >= 0)
        return s_resolveLive != 0;
    // The first value of a session: the environment variable (tests, screenshots) wins over the
    // setting. Later changes go through setResolveLook().
    static const bool initial = [] {
        if (qEnvironmentVariableIsSet("KK_RESOLVE_LOOK"))
            return qEnvironmentVariableIntValue("KK_RESOLVE_LOOK") != 0;
        return QSettings().value(QLatin1String(prefs::kResolveLook), true).toBool(); // on by default since 2.0
    }();
    return initial;
}

void setResolveLook(bool on)
{
    s_resolveLive = on ? 1 : 0;
}

void setResolveLookOverride(int on)
{
    s_resolveOverride = on;
}

int panelTitleHeight() { return resolveLook() ? kPanelTitleHeight : kPanelTitleHeightClassic; }
int pageBarHeight() { return resolveLook() ? kPageBarHeight : kPageBarHeightClassic; }
int pageButtonWidth() { return resolveLook() ? kPageButtonWidth : kPageButtonWidthClassic; }
int pageButtonGap() { return resolveLook() ? kPageButtonGap : 0; }
int pageIcon() { return resolveLook() ? kPageIcon : kPageIconClassic; }

bool kinoklipActive()
{
    // With an application style sheet QApplication::style() is the style sheet's wrapper, so Theme
    // also records the choice in a property.
    if (qApp && qApp->property("kkKinoklipStyle").toBool())
        return true;
    const QStyle* s = QApplication::style();
    return s && qstrcmp(s->metaObject()->className(), "kk::KinoklipStyle") == 0;
}

void setToggle(QAbstractButton* button, bool toggle)
{
    if (button)
        button->setProperty("kkToggle", toggle);
}

bool isToggle(const QAbstractButton* button)
{
    return button && button->property("kkToggle").toBool();
}

} // namespace kk::style
