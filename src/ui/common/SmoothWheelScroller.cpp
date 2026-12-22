#include "ui/common/SmoothWheelScroller.h"

#include "ui/common/SmoothMotion.h"

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QEasingCurve>
#include <QGuiApplication>
#include <QScrollBar>
#include <QVariantAnimation>
#include <QWheelEvent>

#include <algorithm>

namespace {
constexpr int kDefaultDurationMs = 130;
constexpr int kWheelNotch = 120; ///< QWheelEvent::angleDelta() of one notch
constexpr int kDefaultLines = 3;
int g_duration = -1;
} // namespace

SmoothWheelScroller::SmoothWheelScroller(
    QAbstractScrollArea* area, std::function<int()> rowHeight, double rowsPerNotch)
    : QObject(area)
    , m_area(area)
    , m_rowHeight(std::move(rowHeight))
    , m_rowsPerNotch(rowsPerNotch)
{
    area->viewport()->installEventFilter(this);
    m_anim = new QVariantAnimation(this);
    m_anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
        if (!m_area)
            return;
        m_setting = true;
        m_area->verticalScrollBar()->setValue(qRound(v.toDouble()));
        m_setting = false;
    });
    QScrollBar* bar = area->verticalScrollBar();
    m_bar = bar;
    // Anything else moving the bar (drag, keys, scrollTo) takes over from the animation.
    connect(bar, &QScrollBar::valueChanged, this, [this] {
        if (!m_setting)
            stop();
    });
    connect(bar, &QScrollBar::rangeChanged, this, [this](int, int max) {
        m_target = std::min(m_target, double(max));
    });
    if (auto* view = qobject_cast<QAbstractItemView*>(area)) {
        auto connectModel = [this](QAbstractItemModel* model) {
            if (!model)
                return;
            connect(model, &QAbstractItemModel::modelReset, this, [this] { stop(); });
        };
        connectModel(view->model());
    }
}

void SmoothWheelScroller::setAnimationDuration(int ms)
{
    g_duration = ms;
}

int SmoothWheelScroller::animationDuration()
{
    if (g_duration >= 0)
        return g_duration;
    // Off with the "Smooth motion" preference, reduced motion and on the offscreen platform.
    return kk::smoothmotion::duration(kDefaultDurationMs);
}

bool SmoothWheelScroller::isAnimating() const
{
    return m_anim->state() == QAbstractAnimation::Running;
}

int SmoothWheelScroller::targetValue() const
{
    if (isAnimating())
        return qRound(m_target);
    return m_area ? m_area->verticalScrollBar()->value() : 0;
}

bool SmoothWheelScroller::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Wheel && m_area && watched == m_area->viewport())
        return handleWheel(static_cast<QWheelEvent*>(event));
    return QObject::eventFilter(watched, event);
}

bool SmoothWheelScroller::handleWheel(const QWheelEvent* event)
{
    if (event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier))
        return false;
    const QPoint pixels = event->pixelDelta();
    const QPoint angle = event->angleDelta();
    if (pixels.y() == 0 && angle.y() == 0)
        return false; // horizontal
    QScrollBar* bar = m_area->verticalScrollBar();
    // Nothing to scroll: the wheel goes on to the parent (a scroll area around this one).
    if (bar->maximum() <= bar->minimum())
        return false;
    if (pixels.y() != 0) {
        // Touchpad: follow the fingers exactly, no animation.
        stop();
        double delta = pixels.y() + m_remainder;
        const int whole = int(delta);
        m_remainder = delta - whole;
        bar->setValue(bar->value() - whole);
        return true;
    }
    const double lines = std::max(1, QApplication::wheelScrollLines());
    const double row = std::max(1, m_rowHeight ? m_rowHeight() : 20);
    const double step = angle.y() * row * m_rowsPerNotch * (lines / kDefaultLines) / kWheelNotch;
    // Extend the target we are heading for, not where the bar is right now.
    // (Kept fractional while the bar still sits at the rounded target, so notches add up exactly.)
    const double base = qRound(m_target) == bar->value() || isAnimating()
        ? m_target
        : double(bar->value());
    moveTo(base - step);
    return true;
}

void SmoothWheelScroller::moveTo(double exact)
{
    QScrollBar* bar = m_area->verticalScrollBar();
    exact = std::clamp(exact, double(bar->minimum()), double(bar->maximum()));
    m_target = exact;
    const int target = qRound(exact);
    const int ms = animationDuration();
    if (ms <= 0 || target == bar->value()) {
        m_anim->stop();
        m_setting = true;
        bar->setValue(target);
        m_setting = false;
        m_target = exact;
        return;
    }
    m_anim->stop();
    m_anim->setDuration(ms);
    m_anim->setStartValue(double(bar->value()));
    m_anim->setEndValue(double(target));
    m_anim->start();
}

void SmoothWheelScroller::stop()
{
    m_anim->stop();
    // A view resets its model while it is being destroyed: the scroll bar may be gone by then
    // although the view still answers (macOS crashed here, Linux happened to get away with it).
    if (m_bar)
        m_target = m_bar->value();
}
