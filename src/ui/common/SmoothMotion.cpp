// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/common/SmoothMotion.h"

#include "core/Preferences.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/SmoothWheelScroller.h"

#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QGraphicsView>
#include <QOpenGLWidget>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTextEdit>
#include <QVariantAnimation>
#include <QWidget>

#include <algorithm>
#include <cmath>

namespace kk::smoothmotion {

namespace {

constexpr int kHoverMs = 120;
constexpr int kZoomMs = 140;
constexpr int kPanelMs = 150;
constexpr char kHoverProperty[] = "kkHoverFade";
constexpr char kFaderProperty[] = "kkHoverFader";
constexpr char kScrollerProperty[] = "kkSmoothWheelInstalled";

struct State
{
    bool loaded = false;
    bool computed = false;
    std::optional<bool> forced;
};

State& state()
{
    static State s;
    return s;
}

bool computeEnabled()
{
    if (!prefs::smoothMotionEnabled() || reducedMotionRequested())
        return false;
    const bool offscreen = QGuiApplication::platformName() == QLatin1String("offscreen")
        && !qEnvironmentVariableIsSet("KK_ANIMATIONS");
    return !offscreen;
}

/// Animates a level 0..1 of one widget between hovered and not.
class HoverFader : public QObject
{
public:
    explicit HoverFader(QWidget* w)
        : QObject(w)
        , m_widget(w)
    {
        m_anim = new QVariantAnimation(this);
        m_anim->setEasingCurve(QEasingCurve::OutQuad);
        connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            m_level = v.toDouble();
            if (m_widget)
                m_widget->update();
        });
        w->installEventFilter(this);
        w->setProperty(kFaderProperty, QVariant::fromValue<QObject*>(this));
    }

    double level(bool hovered)
    {
        if (!enabled())
            return hovered ? 1.0 : 0.0;
        // The style says hovered but no Enter reached us yet (first paint): jump.
        if (hovered && m_target == 0 && m_anim->state() != QAbstractAnimation::Running) {
            m_target = 1;
            m_level = 1;
        }
        return m_level;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        switch (event->type()) {
        case QEvent::Enter:
        case QEvent::HoverEnter:
            retarget(1);
            break;
        case QEvent::Leave:
        case QEvent::HoverLeave:
        case QEvent::Hide:
        case QEvent::EnabledChange:
            retarget(0);
            break;
        default: break;
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void retarget(int target)
    {
        if (target == m_target)
            return;
        m_target = target;
        m_anim->stop();
        const int ms = duration(kHoverMs);
        if (ms <= 0 || !m_widget || !m_widget->isVisible()) {
            m_level = target;
            return;
        }
        m_anim->setDuration(ms);
        m_anim->setStartValue(m_level);
        m_anim->setEndValue(double(target));
        m_anim->start();
    }

    QPointer<QWidget> m_widget;
    QVariantAnimation* m_anim = nullptr;
    double m_level = 0;
    int m_target = 0;
};

/// A veil that fades off a panel that just opened (cheaper than a graphics effect).
class PanelVeil : public QWidget
{
public:
    explicit PanelVeil(QWidget* panel)
        : QWidget(panel)
    {
        setObjectName(QStringLiteral("kkPanelVeil"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setGeometry(panel->rect());
        raise();
        show();
        auto* anim = new QVariantAnimation(this);
        anim->setDuration(duration(kPanelMs));
        anim->setStartValue(0.85);
        anim->setEndValue(0.0);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            m_alpha = v.toDouble();
            update();
        });
        connect(anim, &QVariantAnimation::finished, this, &QObject::deleteLater);
        anim->start();
        panel->installEventFilter(this);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setOpacity(m_alpha);
        p.fillRect(rect(), palette().window());
    }
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Resize && watched == parentWidget()) {
            setGeometry(parentWidget()->rect());
            raise();
        }
        return QWidget::eventFilter(watched, event);
    }

private:
    double m_alpha = 0.85;
};

bool wantsScroller(QAbstractScrollArea* area)
{
    if (area->property(kScrollerProperty).toBool() || area->property("kkNoSmoothWheel").toBool())
        return false;
    if (qobject_cast<QTextEdit*>(area) || qobject_cast<QPlainTextEdit*>(area)
        || qobject_cast<QGraphicsView*>(area))
        return false;
    if (area->window() && area->window()->windowType() == Qt::Popup)
        return false;
    if (area->parentWidget() && area->parentWidget()->inherits("QComboBoxPrivateContainer"))
        return false;
    // Those that already have one (SmoothWheelScroller in the Media Pool) keep theirs.
    return area->findChildren<SmoothWheelScroller*>(Qt::FindDirectChildrenOnly).isEmpty();
}

class AppFilter : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Show) {
            if (auto* area = qobject_cast<QAbstractScrollArea*>(watched)) {
                if (wantsScroller(area)) {
                    area->setProperty(kScrollerProperty, true);
                    new SmoothWheelScroller(
                        area, [area] { return std::max(1, area->verticalScrollBar()->singleStep()); },
                        3.0);
                }
            } else if (auto* panel = qobject_cast<PanelFrame*>(watched)) {
                if (!event->spontaneous() && enabled()) {
                    // Only a panel that opens again, not the first show of the page.
                    if (panel->property("kkShownBefore").toBool() && panel->isVisible()
                        && panel->findChildren<QOpenGLWidget*>().isEmpty()
                        && !panel->findChild<QWidget*>(QStringLiteral("kkPanelVeil"), Qt::FindDirectChildrenOnly))
                        new PanelVeil(panel);
                    panel->setProperty("kkShownBefore", true);
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

} // namespace

bool reducedMotionRequested()
{
    if (qEnvironmentVariableIsSet("KK_REDUCED_MOTION")) {
        const QByteArray v = qgetenv("KK_REDUCED_MOTION").trimmed();
        if (!v.isEmpty() && v != "0")
            return true;
    }
    const QString path = QStandardPaths::locate(
        QStandardPaths::GenericConfigLocation, QStringLiteral("kdeglobals"));
    if (!path.isEmpty()) {
        const QSettings kde(path, QSettings::IniFormat);
        bool ok = false;
        const double f = kde.value(QStringLiteral("KDE/AnimationDurationFactor")).toDouble(&ok);
        if (ok && f <= 0.0)
            return true;
    }
    return false;
}

bool enabled()
{
    State& s = state();
    if (s.forced)
        return *s.forced;
    if (!s.loaded) {
        s.loaded = true;
        s.computed = computeEnabled();
    }
    return s.computed;
}

void setEnabledForTesting(std::optional<bool> on)
{
    state().forced = on;
}

void reload()
{
    State& s = state();
    s.loaded = true;
    s.computed = computeEnabled();
}

int duration(int baseMs)
{
    return enabled() ? baseMs : 0;
}

void install(QApplication& app)
{
    static QPointer<AppFilter> filter;
    if (filter)
        return;
    filter = new AppFilter(&app);
    app.installEventFilter(filter);
}

void attachHoverFade(QWidget* widget)
{
    if (!widget || widget->property(kHoverProperty).toBool())
        return;
    widget->setProperty(kHoverProperty, true);
    new HoverFader(widget);
}

double hoverLevel(const QWidget* widget, bool hovered)
{
    if (!widget || !enabled())
        return hovered ? 1.0 : 0.0;
    auto* fader = static_cast<HoverFader*>(widget->property(kFaderProperty).value<QObject*>());
    return fader ? fader->level(hovered) : (hovered ? 1.0 : 0.0);
}

// ---- SmoothZoom ------------------------------------------------------------------------

SmoothZoom::SmoothZoom(QObject* parent, Apply apply)
    : QObject(parent)
    , m_apply(std::move(apply))
{
    m_anim = new QVariantAnimation(this);
    m_anim->setStartValue(0.0);
    m_anim->setEndValue(1.0);
    m_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        const double eased = v.toDouble();
        const double step = eased - m_doneEased;
        m_doneEased = eased;
        if (step != 0.0)
            m_apply(m_anchor, std::exp(m_totalLog * step));
    });
}

void SmoothZoom::zoomBy(QPointF anchor, double factor)
{
    if (factor <= 0.0)
        return;
    const int ms = duration(kZoomMs);
    if (ms <= 0) {
        m_apply(anchor, factor);
        return;
    }
    // What is left of the running zoom joins the new one (the anchor follows the pointer).
    const double left = isAnimating() ? m_totalLog * (1.0 - m_doneEased) : 0.0;
    m_anim->stop();
    m_totalLog = left + std::log(factor);
    m_doneEased = 0;
    m_anchor = anchor;
    m_anim->setDuration(ms);
    m_anim->start();
}

bool SmoothZoom::isAnimating() const
{
    return m_anim->state() == QAbstractAnimation::Running;
}

void SmoothZoom::finish()
{
    if (!isAnimating())
        return;
    m_anim->stop();
    const double step = 1.0 - m_doneEased;
    m_doneEased = 1.0;
    if (step > 0.0)
        m_apply(m_anchor, std::exp(m_totalLog * step));
}

} // namespace kk::smoothmotion
