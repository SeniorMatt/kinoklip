// SPDX-License-Identifier: GPL-3.0-or-later
// SurroundPanWindow and SurroundRoom.
#include "ui/audio/SurroundPanWindow.h"

#include "ui/audio/MixerController.h"
#include "ui/common/Metrics.h"

#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <vector>

namespace kk {

namespace {

constexpr int kSliderScale = 10; ///< slider steps per percent

} // namespace

// ---- SurroundRoom ----

SurroundRoom::SurroundRoom(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("SurroundRoom"));
    setMinimumSize(160, 160);
    setToolTip(tr("Drag the dot to place the sound in the room. Double-click to centre it."));
}

void SurroundRoom::setPan(const SurroundPan& pan)
{
    if (pan == m_pan)
        return;
    m_pan = pan;
    update();
}

void SurroundRoom::setChannels(int channels)
{
    if (channels == m_channels)
        return;
    m_channels = channels;
    update();
}

QRectF SurroundRoom::roomRect() const
{
    const double margin = 26.0;
    return QRectF(margin, margin, width() - 2 * margin, height() - 2 * margin);
}

QPointF SurroundRoom::puckPosition(const SurroundPan& pan) const
{
    const QRectF r = roomRect();
    return {r.center().x() + pan.x * r.width() / 2.0, r.center().y() - pan.y * r.height() / 2.0};
}

SurroundPan SurroundRoom::panAt(const QPointF& pos) const
{
    const QRectF r = roomRect();
    SurroundPan p = m_pan;
    p.x = std::clamp((pos.x() - r.center().x()) / (r.width() / 2.0), -1.0, 1.0);
    p.y = std::clamp((r.center().y() - pos.y()) / (r.height() / 2.0), -1.0, 1.0);
    return p;
}

void SurroundRoom::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = roomRect();
    const QColor text = palette().color(QPalette::WindowText);
    const QColor accent = palette().color(QPalette::Highlight);
    p.setPen(QPen(palette().color(QPalette::Mid), 1.0));
    p.setBrush(palette().color(QPalette::Base));
    p.drawRect(r);
    p.drawLine(QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()));
    p.drawLine(QPointF(r.left(), r.center().y()), QPointF(r.right(), r.center().y()));
    struct Speaker
    {
        const char* name;
        double x;
        double y;
    };
    const bool seven = m_channels == 8;
    const double side = seven ? 0.0 : -1.0; // Ls / Rs: the sides in 7.1, the back in 5.1
    std::vector<Speaker> speakers {{"L", -1, 1}, {"C", 0, 1}, {"R", 1, 1}, {"Ls", -1, side},
        {"Rs", 1, side}};
    if (seven)
        speakers.insert(speakers.end(), {{"Lb", -1, -1}, {"Rb", 1, -1}});
    p.setPen(text);
    for (const Speaker& s : speakers) {
        const QPointF at(r.center().x() + s.x * r.width() / 2.0, r.center().y() - s.y * r.height() / 2.0);
        const QRectF box(at.x() - 12, at.y() - 9, 24, 18);
        p.setBrush(palette().color(QPalette::Button));
        p.drawRoundedRect(box, 3, 3);
        p.drawText(box, Qt::AlignCenter, QString::fromLatin1(s.name));
    }
    p.setBrush(accent);
    p.setPen(Qt::NoPen);
    p.drawEllipse(puckPosition(m_pan), 7.0, 7.0);
}

void SurroundRoom::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    m_dragging = true;
    emit dragStarted();
    const SurroundPan p = panAt(event->position());
    emit moved(p.x, p.y);
}

void SurroundRoom::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_dragging)
        return;
    const SurroundPan p = panAt(event->position());
    emit moved(p.x, p.y);
}

void SurroundRoom::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || !m_dragging)
        return;
    m_dragging = false;
    emit dragFinished();
}

void SurroundRoom::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    emit dragStarted();
    emit moved(0.0, 0.0);
    emit dragFinished();
}

// ---- SurroundPanWindow ----

SurroundPanWindow::SurroundPanWindow(
    MixerController* controller, quint64 trackId, QWidget* parent)
    : QWidget(parent, Qt::Tool)
    , m_controller(controller)
    , m_trackId(trackId)
{
    setObjectName(QStringLiteral("SurroundPanWindow"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceM, metrics::kSpaceM, metrics::kSpaceM, metrics::kSpaceM);
    layout->setSpacing(metrics::kSpaceM);

    m_room = new SurroundRoom;
    layout->addWidget(m_room, 1);

    auto* form = new QFormLayout;
    auto addField = [&](const QString& label, const QString& tip, double min, QDoubleSpinBox*& spin,
                        QSlider*& slider, const QString& name) {
        spin = new QDoubleSpinBox;
        spin->setObjectName(name + QStringLiteral("Spin"));
        spin->setRange(min, 100.0);
        spin->setDecimals(1);
        spin->setSuffix(QStringLiteral(" %"));
        spin->setKeyboardTracking(false);
        spin->setAccelerated(true);
        spin->setToolTip(tip);
        slider = new QSlider(Qt::Horizontal);
        slider->setObjectName(name + QStringLiteral("Slider"));
        slider->setRange(int(min * kSliderScale), 100 * kSliderScale);
        slider->setToolTip(tip);
        auto* row = new QHBoxLayout;
        row->addWidget(slider, 1);
        row->addWidget(spin);
        form->addRow(label, row);
    };
    addField(tr("Left - Right"), tr("-100 is the left speaker, +100 the right speaker"), -100.0,
        m_xSpin, m_xSlider, QStringLiteral("SurroundX"));
    addField(tr("Back - Front"), tr("-100 is the rear wall, +100 the front wall"), -100.0,
        m_ySpin, m_ySlider, QStringLiteral("SurroundY"));
    addField(tr("LFE send"), tr("How much of this track goes to the LFE (subwoofer) channel"),
        0.0, m_lfeSpin, m_lfeSlider, QStringLiteral("SurroundLfe"));
    layout->addLayout(form);

    auto* reset = new QPushButton(tr("Reset"));
    reset->setObjectName(QStringLiteral("SurroundReset"));
    reset->setToolTip(tr("Front centre, no LFE send"));
    layout->addWidget(reset, 0, Qt::AlignRight);
    connect(reset, &QPushButton::clicked, this, [this] { setPan(SurroundPan {}); });

    // A drag (room or slider) is one undo step in total; a typed value is one step.
    auto current = [this] {
        const TrackData* t = mixerops::audioTrack(m_controller->data(), m_trackId);
        return t ? t->mix.surround : SurroundPan {};
    };
    connect(m_room, &SurroundRoom::dragStarted, this,
        [this] { m_controller->beginGesture(tr("Surround Pan")); });
    connect(m_room, &SurroundRoom::moved, this, [this, current](double x, double y) {
        SurroundPan p = current();
        p.x = x;
        p.y = y;
        apply(p);
    });
    connect(m_room, &SurroundRoom::dragFinished, this, [this] { m_controller->endGesture(); });
    for (QSlider* s : {m_xSlider, m_ySlider, m_lfeSlider}) {
        connect(s, &QSlider::sliderPressed, this,
            [this] { m_controller->beginGesture(tr("Surround Pan")); });
        connect(s, &QSlider::sliderReleased, this, [this] { m_controller->endGesture(); });
    }
    connect(m_xSlider, &QSlider::valueChanged, this, [this, current](int v) {
        SurroundPan p = current();
        p.x = v / (100.0 * kSliderScale);
        apply(p);
    });
    connect(m_ySlider, &QSlider::valueChanged, this, [this, current](int v) {
        SurroundPan p = current();
        p.y = v / (100.0 * kSliderScale);
        apply(p);
    });
    connect(m_lfeSlider, &QSlider::valueChanged, this, [this, current](int v) {
        SurroundPan p = current();
        p.lfe = v / (100.0 * kSliderScale);
        apply(p);
    });
    connect(m_xSpin, &QDoubleSpinBox::valueChanged, this, [this, current](double v) {
        SurroundPan p = current();
        p.x = v / 100.0;
        apply(p);
    });
    connect(m_ySpin, &QDoubleSpinBox::valueChanged, this, [this, current](double v) {
        SurroundPan p = current();
        p.y = v / 100.0;
        apply(p);
    });
    connect(m_lfeSpin, &QDoubleSpinBox::valueChanged, this, [this, current](double v) {
        SurroundPan p = current();
        p.lfe = v / 100.0;
        apply(p);
    });

    connect(m_controller, &MixerController::mixChanged, this, &SurroundPanWindow::refresh);
    refresh();
}

void SurroundPanWindow::apply(const SurroundPan& pan)
{
    const auto change = [this, pan](TimelineData& d) {
        return mixerops::setTrackSurround(d, m_trackId, pan);
    };
    if (m_controller->inGesture())
        m_controller->updateGesture(change);
    else
        m_controller->edit(tr("Surround Pan"), change);
}

void SurroundPanWindow::setPan(const SurroundPan& pan)
{
    apply(pan);
}

void SurroundPanWindow::refresh()
{
    const TrackData* track = mixerops::audioTrack(m_controller->data(), m_trackId);
    if (!track) {
        close();
        return;
    }
    const SurroundPan& p = track->mix.surround;
    const bool seven = m_controller->data().mixer.format == BusFormat::Surround71;
    setWindowTitle((seven ? tr("7.1 Pan - %1") : tr("5.1 Pan - %1")).arg(track->name));
    m_room->setChannels(seven ? 8 : 6);
    const QString yTip = seven
        ? tr("-100 is the rear wall, 0 the side speakers, +100 the front wall")
        : tr("-100 is the rear wall, +100 the front wall");
    m_ySpin->setToolTip(yTip);
    m_ySlider->setToolTip(yTip);
    m_room->setPan(p);
    const QSignalBlocker b1(m_xSpin), b2(m_ySpin), b3(m_lfeSpin);
    const QSignalBlocker b4(m_xSlider), b5(m_ySlider), b6(m_lfeSlider);
    m_xSpin->setValue(p.x * 100.0);
    m_ySpin->setValue(p.y * 100.0);
    m_lfeSpin->setValue(p.lfe * 100.0);
    m_xSlider->setValue(int(std::lround(p.x * 100.0 * kSliderScale)));
    m_ySlider->setValue(int(std::lround(p.y * 100.0 * kSliderScale)));
    m_lfeSlider->setValue(int(std::lround(p.lfe * 100.0 * kSliderScale)));
}

} // namespace kk
