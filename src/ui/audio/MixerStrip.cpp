// SPDX-License-Identifier: GPL-3.0-or-later
// MixerStrip layout and gestures.
#include "ui/audio/MixerStrip.h"

#include "core/EffectRegistry.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "core/AudioEffectKeys.h"
#include "core/VoiceIsolation.h"
#include "ui/audio/DynamicsWindow.h"
#include "ui/audio/EqWindow.h"
#include "ui/audio/SendsWindow.h"
#include "ui/audio/SurroundPanWindow.h"
#include "ui/audio/FaderWidget.h"
#include "ui/audio/LevelMeter.h"
#include "ui/audio/MixerController.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/audio/VoiceOverMenu.h"
#include "ui/common/DragMime.h"
#include "ui/common/Metrics.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/TextFit.h"
#include "ui/common/UiFonts.h"
#include "ui/dialogs/NormalizeMixDialog.h"

#include <QApplication>
#include <QComboBox>
#include <QPushButton>
#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QSpinBox>
#include <QToolButton>
#include <QWidgetAction>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace kk {

int MixerStrip::stripWidth()
{
    return style::resolveLook() ? kWidthR21 : kWidthClassic;
}

namespace {

// Resolve 21's strip rows (px).
constexpr int kHeadHeight = 23;
constexpr int kButtonRowHeight = 26;
constexpr int kDynamicsHeight = 67;
constexpr int kEqHeight = 39;
constexpr int kPanHeight = 72;
constexpr int kSmallRowHeight = 27;
constexpr int kSmallButton = 17;
constexpr int kRowMarginX = 4;
constexpr int kRowMarginY = 3;
constexpr int kRowGap = 3;

constexpr AutomationMode kModes[] = {AutomationMode::Off, AutomationMode::Read,
    AutomationMode::Touch, AutomationMode::Latch, AutomationMode::Write, AutomationMode::Trim};

QString modeLabel(AutomationMode m)
{
    switch (m) {
    case AutomationMode::Off:
        return QCoreApplication::translate("kk::MixerStrip", "Off");
    case AutomationMode::Read:
        return QCoreApplication::translate("kk::MixerStrip", "Read");
    case AutomationMode::Touch:
        return QCoreApplication::translate("kk::MixerStrip", "Touch");
    case AutomationMode::Write:
        return QCoreApplication::translate("kk::MixerStrip", "Write");
    case AutomationMode::Latch:
        return QCoreApplication::translate("kk::MixerStrip", "Latch");
    case AutomationMode::Trim:
        return QCoreApplication::translate("kk::MixerStrip", "Trim");
    }
    return {};
}

/// The input level of an armed track (dBFS scale from -48, red above -6, a clip mark).
class InputLevelBar final : public QWidget
{
public:
    explicit InputLevelBar(const VoiceOverController* vo, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_vo(vo)
    {
        setFixedHeight(6);
        setToolTip(QCoreApplication::translate("kk::MixerStrip", "Level of the microphone"));
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const SchemeColors& sc = schemeColors();
        QPainter p(this);
        p.fillRect(rect(), palette().window().color().darker(150));
        const float peak = m_vo ? m_vo->peak() : 0.0f;
        const double db = peak > 0.0f ? 20.0 * std::log10(double(peak)) : -96.0;
        const double t = std::clamp((db + 48.0) / 48.0, 0.0, 1.0);
        p.fillRect(QRect(0, 0, int(t * width()), height()),
            db > -6.0        ? sc.negative
                : db > -18.0 ? sc.neutral
                             : sc.positive);
        if (m_vo && m_vo->clipped())
            p.fillRect(QRect(width() - 4, 0, 4, height()), sc.negative);
    }

private:
    const VoiceOverController* m_vo;
};


/// The hairlines of the strips and the row names column: nearly black, as in Resolve 21.
QColor rowLine()
{
    return mixColors(schemeColors().shadow, Qt::black, 0.5);
}

/// A dark inset box with the input's name (grey italics when there is none).
class StripWell final : public QLabel
{
public:
    explicit StripWell(QWidget* parent = nullptr)
        : QLabel(parent)
    {
        setAlignment(Qt::AlignCenter);
        setMargin(2);
        setFixedHeight(kButtonRowHeight - 2 * kRowMarginY);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        const SchemeColors& sc = schemeColors();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(sc.view.darker(120));
        p.setPen(QPen(rowLine(), 1));
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        p.end();
        QLabel::paintEvent(event);
    }
};

/// One-pixel hairline between the rows of a strip.
class StripSeparator final : public QWidget
{
public:
    explicit StripSeparator(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setFixedHeight(1);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter(this).fillRect(rect(), rowLine());
    }
};

/// The 3 px bar of the track colour on top of a strip.
class StripColorBar final : public QWidget
{
public:
    explicit StripColorBar(MixTarget::Kind kind, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_kind(kind)
    {
        setFixedHeight(3);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const SchemeColors& sc = schemeColors();
        QPainter(this).fillRect(rect(),
            m_kind == MixTarget::Kind::Bus       ? sc.focus
                : m_kind == MixTarget::Kind::Vca ? sc.neutral
                                                 : sc.audioTrack);
    }

private:
    MixTarget::Kind m_kind;
};

/// The small picture button of the dynamics and EQ rows: a dark well with the transfer
/// line (dynamics) or the response line (EQ); lit lines when the section is on.
class StripThumb final : public QToolButton
{
public:
    enum class Kind { Dynamics, Eq };
    StripThumb(Kind kind, int height, QWidget* parent = nullptr)
        : QToolButton(parent)
        , m_kind(kind)
    {
        setCheckable(true);
        setFocusPolicy(Qt::NoFocus);
        setFixedHeight(height);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const SchemeColors& sc = schemeColors();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setBrush(sc.view.darker(120));
        p.setPen(QPen(rowLine(), 1));
        p.drawRoundedRect(r, 5, 5);
        const bool on = isChecked();
        const QRectF in = r.adjusted(3, 3, -3, -3);
        if (m_kind == Kind::Dynamics) {
            p.setPen(QPen(sc.grid, 1));
            p.drawLine(QPointF(in.center().x(), in.top()), QPointF(in.center().x(), in.bottom()));
            p.drawLine(QPointF(in.left(), in.center().y()), QPointF(in.right(), in.center().y()));
            p.setPen(QPen(on ? sc.neutral : sc.textDisabled, 1.5, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(in.bottomLeft(), in.topRight());
        } else {
            p.setPen(QPen(on ? sc.focus : sc.textDisabled, 1.5, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(in.left(), in.center().y()), QPointF(in.right(), in.center().y()));
        }
        if (underMouse()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(sc.hover, 1));
            p.drawRoundedRect(r, 5, 5);
        }
    }

private:
    Kind m_kind;
};

/// The strip's push and toggle buttons: a small raised plate (a dark well for the wide ones),
/// lit in @p lit when on.
class StripButton final : public QToolButton
{
public:
    enum class Look { Well, Plate };
    StripButton(Look look, QWidget* parent = nullptr)
        : QToolButton(parent)
        , m_look(look)
    {
    }
    void setLitColor(const QColor& color) { m_lit = color; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const SchemeColors& sc = schemeColors();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        const bool on = isChecked();
        const bool hot = underMouse() && isEnabled();
        QColor fill = m_look == Look::Plate ? sc.button : sc.view.darker(120);
        if (on && m_look == Look::Plate)
            fill = m_lit.isValid() ? m_lit : sc.highlight;
        else if (on)
            fill = mixColors(fill, sc.button, 0.6);
        if (hot)
            fill = fill.lighter(112);
        p.setBrush(fill);
        p.setPen(QPen(m_look == Look::Plate ? fill.darker(130) : rowLine(), 1));
        p.drawRoundedRect(r, 3, 3);
        QColor text = !isEnabled() ? sc.textDisabled : on && m_look == Look::Plate && m_lit.isValid() ? sc.textOn(m_lit) : sc.text;
        p.setPen(text);
        p.setFont(font());
        p.drawText(rect().adjusted(2, 0, -2, 0), Qt::AlignCenter, fontMetrics().elidedText(this->text(), Qt::ElideRight, width() - 4));
    }

private:
    Look m_look;
    QColor m_lit;
};

QToolButton* toggleButton(const QString& text, const QString& tip,
    StripButton::Look look = StripButton::Look::Well, const QColor& lit = QColor())
{
    QToolButton* b = nullptr;
    if (style::resolveLook()) {
        auto* strip = new StripButton(look);
        strip->setLitColor(lit);
        b = strip;
    } else {
        b = new QToolButton; // the style's own button
    }
    b->setText(text);
    b->setToolTip(tip);
    b->setCheckable(true);
    b->setAutoRaise(false);
    b->setFocusPolicy(Qt::NoFocus);
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return b;
}

QString dbText(double db)
{
    if (db <= kFaderMinDb)
        return QCoreApplication::translate("kk::MixerStrip", "-inf");
    return QString::number(db, 'f', 1);
}

} // namespace

MixerStrip::MixerStrip(
    MixerController* controller, MeterModel* meters, const MixTarget& target, QWidget* parent)
    : QWidget(parent)
    , m_controller(controller)
    , m_meters(meters)
    , m_target(target)
{
    setObjectName(target.isBus()       ? QStringLiteral("BusStrip")
            : target.isVca() ? QStringLiteral("VcaStrip")
                             : QStringLiteral("TrackStrip"));
    const bool r21 = style::resolveLook();
    setFixedWidth(stripWidth());
    auto* layout = new QVBoxLayout(this);
    if (r21) {
        setAutoFillBackground(false);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
    } else {
        layout->setContentsMargins(
            metrics::kSpaceXs, metrics::kSpaceS, metrics::kSpaceXs, metrics::kSpaceS);
        layout->setSpacing(metrics::kSpaceXs);
    }
    const bool bus = target.isBus();
    const bool vca = target.isVca(); // the VCA group's strip: fader, mute, solo, automation
    const bool track = target.isTrack();
    // Resolve 21's strip: a 3 px track colour bar, then rows separated by 1 px hairlines. A row
    // is a fixed-height box around its controls (rowBox); the last row (fader) takes the rest.
    auto rowBox = [this, layout](int height, QWidget* a, QWidget* b = nullptr) {
        layout->addWidget(new StripSeparator);
        auto* box = new QWidget;
        box->setObjectName(QStringLiteral("StripRow"));
        if (height > 0)
            box->setFixedHeight(height);
        auto* h = new QHBoxLayout(box);
        h->setContentsMargins(kRowMarginX, kRowMarginY, kRowMarginX, kRowMarginY);
        h->setSpacing(kRowGap);
        if (a)
            h->addWidget(a, 1);
        if (b)
            h->addWidget(b);
        layout->addWidget(box);
        return box;
    };
    m_input = new QLabel;
    m_input->setAlignment(Qt::AlignCenter);
    if (r21) {
        layout->addWidget(new StripColorBar(target.kind));
        // Header: the track's name (long names are elided; the bottom plate shows it as well).
        m_input->setObjectName(QStringLiteral("StripHead"));
        m_input->setFixedHeight(kHeadHeight);
        m_input->setMargin(3);
        m_input->setAutoFillBackground(true);
        QPalette pal = m_input->palette();
        pal.setColor(QPalette::Window, schemeColors().chromePanelTitle);
        m_input->setPalette(pal);
        layout->addWidget(new StripSeparator);
    }
    layout->addWidget(m_input);

    if (r21) {
        m_eq = new StripThumb(StripThumb::Kind::Eq, kEqHeight - 2 * kRowMarginY);
        m_eq->setToolTip(tr("Equalizer: lit when on; click to edit"));
        m_dynamics = new StripThumb(StripThumb::Kind::Dynamics, kDynamicsHeight - 2 * kRowMarginY);
        m_dynamics->setToolTip(tr("Dynamics (compressor, limiter): lit when on; click to edit"));
    } else {
        m_eq = toggleButton(tr("EQ"), tr("Equalizer: lit when on; click to edit"));
        m_dynamics = toggleButton(
            tr("Dyn"), tr("Dynamics (compressor, limiter): lit when on; click to edit"));
        for (QToolButton* b : {m_eq, m_dynamics})
            layout->addWidget(b);
    }
    // The buttons show the state; a click opens the editor (the state does not toggle).
    connect(m_eq, &QToolButton::clicked, this, [this] {
        refresh(m_frame); // the click toggled the button: show the real state again
        openEq();
    });
    connect(m_dynamics, &QToolButton::clicked, this, [this] {
        refresh(m_frame);
        openDynamics();
    });

    // Sends (spec 137) and Phase Invert: lit when on; Sends opens its window, Ø inverts.
    {
        m_sends = toggleButton(tr("Sends"),
            tr("Sends: copies of this channel's signal into buses, with a level, a pan and Pre / "
               "Post fader; lit when it has an enabled send. Click to edit"));
        m_invert = toggleButton(QStringLiteral("\u00D8"),
            tr("Phase Invert: flips the polarity of the signal before the effects (both "
               "channels; right-click to choose Left or Right)"));
        m_invert->setContextMenuPolicy(Qt::CustomContextMenu);
        m_invert->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        if (!r21) {
            auto* row = new QHBoxLayout;
            row->setSpacing(metrics::kSpaceXs);
            row->addWidget(m_sends, 1);
            row->addWidget(m_invert);
            layout->addLayout(row);
        }
        connect(m_sends, &QToolButton::clicked, this, [this] {
            refresh(m_frame);
            openSends();
        });
        connect(m_invert, &QToolButton::clicked, this, [this] {
            const ChannelStrip* s = mixerops::strip(m_controller->data(), m_target);
            const bool both = s && s->invertLeft && s->invertRight;
            setInvert(!both, !both);
        });
        connect(m_invert, &QToolButton::customContextMenuRequested, this, [this](QPoint pos) {
            const ChannelStrip* s = mixerops::strip(m_controller->data(), m_target);
            if (!s)
                return;
            QMenu menu(this);
            QAction* l = menu.addAction(tr("Invert Left"));
            l->setCheckable(true);
            l->setChecked(s->invertLeft);
            QAction* r = menu.addAction(tr("Invert Right"));
            r->setCheckable(true);
            r->setChecked(s->invertRight);
            const ChannelStrip before = *s;
            QAction* chosen = menu.exec(m_invert->mapToGlobal(pos));
            if (chosen == l)
                setInvert(!before.invertLeft, before.invertRight);
            else if (chosen == r)
                setInvert(before.invertLeft, !before.invertRight);
        });
    }

    if (track) {
        // Voice Isolation (spec 141): one click keeps only the voice of this track; the
        // right-click menu sets the Amount.
        m_voice = toggleButton(tr("Voice"), // the strip is too narrow for the full name
            tr("Voice Isolation (Optional AI): keeps the voice of this track and takes out noise, "
               "music and room sound. Runs on this computer with the built-in RNNoise model; "
               "nothing is downloaded. Right-click to set the Amount."));
        m_voice->setObjectName(QStringLiteral("VoiceIsolationButton"));
        m_voice->setContextMenuPolicy(Qt::CustomContextMenu);
        if (!r21)
            layout->addWidget(m_voice);
        connect(m_voice, &QToolButton::clicked, this, [this](bool on) {
            m_controller->edit(on ? tr("Voice Isolation On") : tr("Voice Isolation Off"),
                [&](TimelineData& d) { return mixerops::setTrackVoiceIsolation(d, m_target.id, on); });
            refresh(m_frame);
        });
        connect(m_voice, &QToolButton::customContextMenuRequested, this, [this](QPoint pos) {
            QMenu menu(this);
            auto* box = new QSpinBox;
            box->setRange(0, 100);
            box->setSuffix(QStringLiteral(" %"));
            box->setValue(int(voiceisolation::amount(mixerops::audioTrack(m_controller->data(), m_target.id)
                    ? mixerops::audioTrack(m_controller->data(), m_target.id)->mix.effects
                    : QVector<EffectInstance> {})));
            box->setToolTip(tr("Amount: how strongly everything that is not a voice is taken "
                               "away. 0 leaves the sound as it is."));
            auto* row = new QWidget;
            auto* rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(8, 2, 8, 2);
            rowLayout->addWidget(new QLabel(tr("Amount")));
            rowLayout->addWidget(box);
            auto* action = new QWidgetAction(&menu);
            action->setDefaultWidget(row);
            menu.addAction(action);
            connect(box, &QSpinBox::editingFinished, &menu, &QMenu::close);
            menu.exec(m_voice->mapToGlobal(pos));
            const double value = box->value();
            m_controller->edit(tr("Voice Isolation Amount"), [&](TimelineData& d) {
                return mixerops::setTrackVoiceIsolationAmount(d, m_target.id, value);
            });
            refresh(m_frame);
        });
    }

    if (track) {
        // Effects section: slots of the track's effects, then the "+" button (spec 133).
        auto* fx = new QWidget;
        fx->setObjectName(QStringLiteral("StripEffects"));
        auto* fxLayout = new QVBoxLayout(fx);
        fxLayout->setContentsMargins(0, 0, 0, 0);
        fxLayout->setSpacing(1);
        auto* slotBox = new QWidget;
        m_slotLayout = new QVBoxLayout(slotBox);
        m_slotLayout->setContentsMargins(0, 0, 0, 0);
        m_slotLayout->setSpacing(1);
        fxLayout->addWidget(slotBox);
        m_addEffect = new QToolButton;
        m_addEffect->setObjectName(QStringLiteral("FxAdd"));
        m_addEffect->setText(tr("+ FX"));
        m_addEffect->setToolTip(tr("Add an audio effect to this track: it processes the whole "
                                   "track after its clips and before the track's EQ, dynamics, "
                                   "pan and fader. You can also drag an effect here from the "
                                   "Effects Library."));
        m_addEffect->setPopupMode(QToolButton::InstantPopup);
        m_addEffect->setFocusPolicy(Qt::NoFocus);
        m_addEffect->setProperty("kkWell", true); // a dropdown: framed like the combo boxes
        m_addEffect->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto* menu = new QMenu(m_addEffect);
        m_addEffect->setMenu(menu);
        connect(menu, &QMenu::aboutToShow, this, [this] {
            emit selectRequested(m_target);
            fillEffectMenu();
        });
        fxLayout->addWidget(m_addEffect);
        m_fxBox = fx;
        if (!r21)
            layout->addWidget(fx);
        setAcceptDrops(true);
    }

    m_bus = new QToolButton;
    m_bus->setObjectName(QStringLiteral("StripBus"));
    m_bus->setPopupMode(QToolButton::InstantPopup);
    m_bus->setFocusPolicy(Qt::NoFocus);
    m_bus->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (!bus) { // tracks (hidden on a VCA strip)
        m_bus->setToolTip(tr("Bus assignment"));
        m_bus->setProperty("kkWell", true); // drawn like the Read combo box below it
        auto* menu = new QMenu(m_bus);
        m_bus->setMenu(menu);
        connect(menu, &QMenu::aboutToShow, this, &MixerStrip::fillBusMenu);
    } else {
        m_bus->setCheckable(true);
        m_bus->setText(tr("Output"));
        m_bus->setToolTip(
            tr("Make this bus the output (heard in playback and rendered by export)"));
        connect(m_bus, &QToolButton::clicked, this, [this] {
            m_controller->edit(tr("Set Output Bus"),
                [this](TimelineData& d) { return mixerops::setOutputBus(d, int(m_target.id)); });
            refresh(m_frame);
        });
    }

    if (!vca) {
        m_pan = new PanKnob;
        m_pan->setFixedHeight(r21 ? kPanHeight - 2 * kRowMarginY : 40);
        connect(m_pan, &PanKnob::pressed, this,
            [this] { m_controller->pressControl(m_target, MixerController::Control::Pan); });
        connect(m_pan, &PanKnob::moved, this, [this](double v) {
            m_controller->moveControl(m_target, MixerController::Control::Pan, v);
        });
        connect(m_pan, &PanKnob::released, this,
            [this] { m_controller->releaseControl(m_target, MixerController::Control::Pan); });
        connect(m_pan, &PanKnob::valueRequested, this, [this](double v) {
            m_controller->setControl(m_target, MixerController::Control::Pan, v);
        });
        // A 5.1 timeline pans in a room: this button replaces the knob (see refresh()).
        if (track) {
            m_surroundPan = new QPushButton(tr("5.1 Pan"));
            m_surroundPan->setObjectName(QStringLiteral("SurroundPanButton"));
            m_surroundPan->setToolTip(tr("5.1 Pan: place this track in the surround room, with "
                                         "an LFE send"));
            m_surroundTip = m_surroundPan->toolTip();
            m_surroundPan->setVisible(false);
            connect(m_surroundPan, &QPushButton::clicked, this, [this] { openSurroundPan(); });
        }
    }
    if (vca) {
        m_spill = toggleButton(tr("Spill"),
            tr("Spill: shows only the tracks of this VCA group next to it"));
        m_spill->setObjectName(QStringLiteral("VcaSpill"));
        connect(m_spill, &QToolButton::clicked, this,
            [this](bool on) { emit spillRequested(int(m_target.id), on); });
    }
    if (!bus) {
        m_automation = new QComboBox;
        m_automation->setObjectName(QStringLiteral("StripAutomation"));
        m_automation->setToolTip(tr("Automation mode of this track: Off ignores the curves, Read plays them, "
                                    "Touch records while a control is held, Latch keeps the last value after "
                                    "the release, Write records all the time, Trim adds your change to the "
                                    "existing curve"));
        m_automation->setFocusPolicy(Qt::NoFocus);
        for (AutomationMode m : kModes)
            m_automation->addItem(modeLabel(m), int(m));
        connect(m_automation, &QComboBox::activated, this, [this](int index) {
            const auto mode = AutomationMode(m_automation->itemData(index).toInt());
            m_controller->edit(tr("Automation Mode"),
                [&](TimelineData& d) {
                    return mixerops::setAutomationMode(
                        d, MixerController::automationId(m_target), mode);
                });
        });
    }

    if (track) {
        m_arm = toggleButton(tr("R"), tr("Record arm (voice-over)"), StripButton::Look::Plate,
            schemeColors().negative);
        m_arm->setContextMenuPolicy(Qt::CustomContextMenu);
        m_arm->installEventFilter(this); // the tooltip text is made when it is shown
        if (VoiceOverController* vo = m_controller->voiceOver()) {
            connect(m_arm, &QToolButton::clicked, this, [this, vo] {
                if ((QApplication::keyboardModifiers() & Qt::ShiftModifier)
                    && !vo->isArmed(m_target.id))
                    vo->armAlso(m_target.id);
                else
                    vo->toggleArm(m_target.id);
                m_arm->setChecked(vo->isArmed(m_target.id)); // a refused arm stays off
            });
            connect(m_arm, &QToolButton::customContextMenuRequested, this, [this, vo](QPoint pos) {
                QMenu menu(this);
                fillVoiceOverInputMenu(menu, vo, m_target.id);
                menu.exec(m_arm->mapToGlobal(pos));
            });
            connect(vo, &VoiceOverController::armedChanged, this, [this] { refresh(m_frame); });
            connect(vo, &VoiceOverController::inputChanged, this, [this] { refresh(m_frame); });
            m_inputLevel = new InputLevelBar(vo);
            m_inputLevel->hide();
            connect(vo, &VoiceOverController::levelChanged, m_inputLevel,
                qOverload<>(&QWidget::update));
        } else {
            m_arm->setEnabled(false);
        }
    }
    m_mute = toggleButton(tr("M"), tr("Mute"), StripButton::Look::Plate, schemeColors().muted);
    if (!bus) {
        m_solo = toggleButton(tr("S"), tr("Solo"), StripButton::Look::Plate, schemeColors().soloed);
        connect(m_solo, &QToolButton::clicked, this, [this](bool on) {
            if (m_target.isVca())
                m_controller->setVcaSolo(int(m_target.id), on);
            else
                m_controller->setTrackSolo(m_target.id, on);
        });
        connect(m_mute, &QToolButton::clicked, this, [this](bool on) {
            if (m_target.isVca())
                m_controller->setVcaMuted(int(m_target.id), on);
            else
                m_controller->setTrackMuted(m_target.id, on);
        });
    } else {
        connect(m_mute, &QToolButton::clicked, this, [this](bool on) {
            m_controller->edit(on ? tr("Mute Bus") : tr("Unmute Bus"), [&](TimelineData& d) {
                BusData* b = mixerops::bus(d, int(m_target.id));
                if (!b || b->strip.muted == on)
                    return false;
                b->strip.muted = on;
                return true;
            });
        });
    }

    m_fader = new FaderWidget;
    m_meter = new LevelMeter(
        meters, bus ? LevelMeter::Source::Bus : LevelMeter::Source::Track, target.id);
    connect(m_fader, &FaderWidget::pressed, this,
        [this] { m_controller->pressControl(m_target, MixerController::Control::Fader); });
    connect(m_fader, &FaderWidget::moved, this, [this](double db) {
        m_controller->moveControl(m_target, MixerController::Control::Fader, db);
        m_value->setText(dbText(db));
    });
    connect(m_fader, &FaderWidget::released, this,
        [this] { m_controller->releaseControl(m_target, MixerController::Control::Fader); });
    connect(m_fader, &FaderWidget::valueRequested, this, [this](double db) {
        m_controller->setControl(m_target, MixerController::Control::Fader, db);
    });

    m_value = new QLabel;
    m_value->setAlignment(Qt::AlignCenter);

    m_name = new QLabel;
    m_name->setAlignment(Qt::AlignCenter);
    m_name->setAutoFillBackground(true);
    m_name->setContextMenuPolicy(Qt::CustomContextMenu);
    m_name->installEventFilter(this); // a double-click renames
    connect(m_name, &QLabel::customContextMenuRequested, this,
        [this](const QPoint& pos) { showNameMenu(m_name->mapToGlobal(pos)); });

    if (r21) {
        // ---- assemble the rows, top to bottom ----
        m_rowWidgets.clear();
        auto addRow = [this](const QString& label, QWidget* row) {
            m_rowWidgets.append({label, row});
        };
        // Input row: where the track records from (nothing while it is not armed); buses have none.
        m_inputName = new StripWell;
        m_inputName->setObjectName(QStringLiteral("StripInput"));
        if (track)
            m_inputName->setText(tr("No Input"));
        addRow(tr("Input"), rowBox(kButtonRowHeight, m_inputName));
        // Track FX row: Voice Isolation and Phase Invert.
        if (m_voice) {
            m_voice->setText(tr("Voice"));
            addRow(tr("Track FX"), rowBox(kButtonRowHeight, m_voice, m_invert));
        } else {
            addRow(tr("Track FX"), rowBox(kButtonRowHeight, nullptr, m_invert));
        }
        addRow(tr("Output"), rowBox(kButtonRowHeight, m_bus, m_spill));
        if (m_fxBox) {
            QWidget* fx = rowBox(0, m_fxBox);
            fx->setMinimumHeight(kButtonRowHeight);
            addRow(tr("Effects"), fx);
        }
        addRow(tr("Dynamics"), rowBox(kDynamicsHeight, m_dynamics));
        addRow(tr("EQ"), rowBox(kEqHeight, m_eq));
        addRow(tr("Bus Sends"), rowBox(kButtonRowHeight, m_sends));
        {
            QWidget* pan = rowBox(kPanHeight, nullptr);
            auto* h = static_cast<QHBoxLayout*>(pan->layout());
            h->addStretch(1);
            if (m_pan)
                h->addWidget(m_pan);
            if (m_surroundPan)
                h->addWidget(m_surroundPan);
            h->addStretch(1);
            addRow(tr("Pan"), pan);
        }
        layout->addWidget(new StripSeparator);
        m_name->setFixedHeight(kHeadHeight);
        m_name->setMargin(3);
        m_name->setObjectName(QStringLiteral("StripName"));
        layout->addWidget(m_name);
        {
            QWidget* msr = rowBox(kSmallRowHeight, nullptr);
            auto* h = static_cast<QHBoxLayout*>(msr->layout());
            h->setSpacing(kRowGap);
            for (QToolButton* b : {m_arm, m_solo, m_mute}) {
                if (!b)
                    continue;
                b->setFixedSize(kSmallButton, kSmallButton);
                h->addWidget(b);
            }
            if (m_inputLevel)
                layout->addWidget(m_inputLevel);
            h->insertStretch(0, 1);
            h->addStretch(1);
        }
        if (m_automation)
            rowBox(kSmallRowHeight, m_automation);
        else
            rowBox(kSmallRowHeight, nullptr);
        {
            layout->addWidget(new StripSeparator);
            auto* faderArea = new QWidget;
            faderArea->setObjectName(QStringLiteral("StripFader"));
            auto* v = new QVBoxLayout(faderArea);
            v->setContentsMargins(kRowMarginX, 4, kRowMarginX, 6);
            v->setSpacing(2);
            v->addWidget(m_value);
            auto* faderRow = new QHBoxLayout;
            faderRow->setSpacing(metrics::kSpaceXs);
            faderRow->addWidget(m_fader, 1);
            faderRow->addWidget(m_meter);
            v->addLayout(faderRow, 1);
            layout->addWidget(faderArea, 1);
        }
        for (QWidget* w : {static_cast<QWidget*>(m_input), static_cast<QWidget*>(m_name),
                 static_cast<QWidget*>(m_value)})
            uifonts::bindLabel(w, uifonts::Role::Small);
        for (QToolButton* b : findChildren<QToolButton*>())
            b->setFont(uifonts::font(uifonts::Role::Small));
        m_automation ? m_automation->setFont(uifonts::font(uifonts::Role::Small)) : void();
    } else {
        // Without the Resolve look the strip is a plain column of controls, top to bottom.
        layout->addWidget(m_bus);
        if (m_spill)
            layout->addWidget(m_spill);
        if (m_pan)
            layout->addWidget(m_pan, 0, Qt::AlignHCenter);
        if (m_surroundPan)
            layout->addWidget(m_surroundPan);
        if (m_automation)
            layout->addWidget(m_automation);
        auto* buttons = new QHBoxLayout;
        buttons->setSpacing(metrics::kSpaceXs);
        for (QToolButton* b : {m_arm, m_mute, m_solo}) {
            if (b)
                buttons->addWidget(b);
        }
        layout->addLayout(buttons);
        if (m_inputLevel)
            layout->addWidget(m_inputLevel);
        auto* faderRow = new QHBoxLayout;
        faderRow->setSpacing(metrics::kSpaceXs);
        faderRow->addWidget(m_fader, 1);
        faderRow->addWidget(m_meter);
        layout->addLayout(faderRow, 1);
        layout->addWidget(m_value);
        layout->addWidget(m_name);
    }

    if (vca) {
        // No sound runs through a VCA: everything but its fader, mute, solo and automation stays
        // empty (the rows keep their height, so the faders line up with the other strips).
        for (QWidget* w : {static_cast<QWidget*>(m_eq), static_cast<QWidget*>(m_dynamics),
                 static_cast<QWidget*>(m_sends), static_cast<QWidget*>(m_invert),
                 static_cast<QWidget*>(m_bus), static_cast<QWidget*>(m_meter)})
            w->setVisible(false);
    }
    refresh(0);
}

void MixerStrip::refresh(int64_t frame)
{
    m_frame = frame;
    const TimelineData& d = m_controller->data();
    const SchemeColors& sc = schemeColors();
    const ChannelStrip* s = mixerops::strip(d, m_target);
    if (!s)
        return;
    const bool vca = m_target.isVca();
    const bool r21 = style::resolveLook();
    QPalette pal = m_name->palette();
    if (r21) {
        // The name plate at the bottom lights up (accent colour) while the strip is selected.
        pal.setColor(QPalette::Window, sc.chromePanelTitle);
        pal.setColor(QPalette::WindowText, m_selected ? sc.neutral : sc.text);
    } else {
        const QColor plate = m_target.isBus() ? sc.focus : vca ? sc.neutral : sc.audioTrack;
        pal.setColor(QPalette::Window, plate);
        pal.setColor(QPalette::WindowText, sc.textOn(plate));
    }
    m_name->setPalette(pal);

    if (m_slotLayout)
        rebuildSlots(d);
    if (vca) {
        refreshVca(d, frame);
        return;
    }
    m_eq->setChecked(s->eq.enabled);
    m_invert->setChecked(s->invertLeft || s->invertRight);
    if (m_voice) {
        const TrackData* t = mixerops::audioTrack(d, m_target.id);
        m_voice->setChecked(t && voiceisolation::isOn(t->mix.effects));
    }
    m_sends->setChecked(std::any_of(s->sends.begin(), s->sends.end(),
        [](const SendData& d) { return d.enabled; }));
    m_dynamics->setChecked(s->dynamics.gateEnabled || s->dynamics.compressorEnabled || s->dynamics.limiterEnabled);
    if (m_target.isBus()) {
        const BusData* b = mixerops::bus(d, int(m_target.id));
        // The strip has a fixed width (as in Resolve): long names are elided, in full as the tip.
        if (b->aux) {
            textfit::setElidedText(m_input, tr("Aux"),
                tr("Aux bus: its input comes from sends only (tracks cannot be routed to it)"));
        } else {
            textfit::setElidedText(
                m_input, tr("Sum"), tr("Input: the tracks routed to this bus, and sends to it"));
        }
        if (r21)
            textfit::setElidedText(m_name, busDisplayName(*b),
                tr("%1. Double-click to rename; right-click for the channel format and delete")
                    .arg(b->mono ? tr("Mono") : tr("Stereo")));
        else
            textfit::setElidedText(m_name,
                QStringLiteral("%1\n%2").arg(busDisplayName(*b), b->mono ? tr("Mono") : tr("Stereo")),
                tr("Double-click to rename; right-click for the channel format and delete"));
        m_bus->setChecked(d.mixer.outputBus == b->id);
        m_mute->setChecked(s->muted);
        if (m_inputName)
            m_inputName->clear();
    } else {
        const TrackData* t = mixerops::audioTrack(d, m_target.id);
        const QString name = mixerops::targetName(d, m_target);
        textfit::setElidedText(m_input, name, tr("Input: the track's clips"));
        if (r21)
            textfit::setElidedText(m_name, name,
                tr("%1. Double-click to rename; right-click for the channel format")
                    .arg(t->mix.mono ? tr("Mono") : tr("Stereo")));
        else
            textfit::setElidedText(m_name,
                QStringLiteral("%1\n%2").arg(name, t->mix.mono ? tr("Mono") : tr("Stereo")),
                tr("Double-click to rename; right-click for the channel format"));
        if (const VcaData* v = mixerops::vcaOf(d, *t))
            m_input->setToolTip(tr("Input: the track's clips. In the VCA group %1")
                    .arg(vcaDisplayName(*v)));
        QStringList buses;
        for (int id : t->mix.buses) {
            if (const BusData* b = mixerops::bus(d, id))
                buses << busDisplayName(*b);
        }
        textfit::setElidedText(m_bus,
            buses.isEmpty()         ? tr("No Bus")
                : buses.size() == 1 ? buses.front()
                                    : tr("%n Buses", nullptr, int(buses.size())),
            tr("Bus assignment: %1")
                .arg(buses.isEmpty() ? tr("none") : buses.join(QStringLiteral(", "))));
        m_mute->setChecked(t->muted);
        m_solo->setChecked(t->solo);
        if (const VoiceOverController* vo = m_controller->voiceOver()) {
            const bool armed = vo->isArmed(t->id);
            if (m_inputName)
                textfit::setElidedText(m_inputName, armed ? vo->inputName(t->id) : tr("No Input"),
                    tr("Input: the microphone the track records from while it is armed (R)"));
            m_arm->setChecked(armed);
            // The full text asks the system for its microphones, which loads Qt Multimedia
            // (half a second at start-up): it is made when the tooltip is about to show
            // (eventFilter), not at every refresh.
            m_arm->setToolTip(tr("Record arm (voice-over)"));
            if (m_inputLevel)
                m_inputLevel->setVisible(armed);
        }
        m_automation->setCurrentIndex(m_automation->findData(int(t->mix.automation)));
    }
    using C = MixerController::Control;
    if (!m_fader->isDragging()) {
        const double db = m_controller->controlValue(m_target, C::Fader, double(frame));
        m_fader->setValue(db);
        m_value->setText(dbText(db));
    }
    if (m_pan)
        m_pan->setValue(m_controller->controlValue(m_target, C::Pan, double(frame)));
    const BusFormat format = m_controller->data().mixer.format;
    const bool surround = isSurround(format);
    const bool mono = format == BusFormat::Mono;
    // A bus of a surround timeline works on all its channels, only its stereo pan means nothing
    // there; on the way to a mono bus no pan does.
    if (m_pan) {
        if (m_panTip.isNull())
            m_panTip = m_pan->toolTip();
        m_pan->setEnabled(!(mono || (surround && m_target.isBus())));
        const bool seven = format == BusFormat::Surround71;
        m_pan->setToolTip(mono ? tr("A mono timeline has no pan")
                : surround && m_target.isBus()
                ? (seven ? tr("A bus has no pan in 7.1: place the tracks with 7.1 Pan")
                         : tr("A bus has no pan in 5.1: place the tracks with 5.1 Pan"))
                : m_panTip);
    }
    // 5.1 / 7.1: the room panner replaces the stereo pan knob of a track.
    if (m_surroundPan) {
        if (format == BusFormat::Surround71) {
            m_surroundPan->setText(tr("7.1 Pan"));
            m_surroundPan->setToolTip(tr("7.1 Pan: place this track in the surround room, with "
                                         "its LFE send"));
        } else {
            m_surroundPan->setText(tr("5.1 Pan"));
            m_surroundPan->setToolTip(m_surroundTip);
        }
        m_surroundPan->setVisible(surround);
        if (m_pan)
            m_pan->setVisible(!surround);
    }
}

void MixerStrip::refreshVca(const TimelineData& d, int64_t frame)
{
    const VcaData* v = mixerops::vca(d, int(m_target.id));
    if (!v)
        return;
    const QString name = vcaDisplayName(*v);
    const int count = int(mixerops::vcaTracks(d, v->id).size());
    textfit::setElidedText(m_input, tr("VCA"),
        tr("VCA group: its fader moves the level of all its tracks together. Right-click the name "
           "to choose the tracks"));
    textfit::setElidedText(m_name, name,
        tr("%1. Double-click to rename; right-click for its tracks and delete").arg(name));
    if (m_inputName)
        textfit::setElidedText(m_inputName, tr("%n Track(s)", nullptr, count),
            tr("Tracks in this VCA group"));
    m_mute->setChecked(v->muted);
    m_solo->setChecked(v->solo);
    m_automation->setCurrentIndex(m_automation->findData(int(v->mix.automation)));
    if (!m_fader->isDragging()) {
        const double db = m_controller->controlValue(
            m_target, MixerController::Control::Fader, double(frame));
        m_fader->setValue(db);
        m_value->setText(dbText(db));
    }
}

void MixerStrip::setSpilled(bool spilled)
{
    if (m_spill)
        m_spill->setChecked(spilled);
}

void MixerStrip::assignVca(int vcaId)
{
    m_controller->edit(tr("Assign to VCA Group"), [&](TimelineData& d) {
        const int id = vcaId < 0 ? mixerops::addVca(d) : vcaId;
        return mixerops::setTrackVca(d, m_target.id, id);
    });
}

SurroundPanWindow* MixerStrip::openSurroundPan()
{
    if (!m_target.isTrack())
        return nullptr;
    if (!m_surroundPanWindow) {
        m_surroundPanWindow = new SurroundPanWindow(m_controller, m_target.id, window());
        m_surroundPanWindow->addActions(window()->actions());
    }
    m_surroundPanWindow->show();
    m_surroundPanWindow->raise();
    m_surroundPanWindow->activateWindow();
    return m_surroundPanWindow;
}

EqWindow* MixerStrip::openEq()
{
    if (m_target.isVca())
        return nullptr;
    if (!m_eqWindow) {
        m_eqWindow = new EqWindow(m_controller, m_target, window());
        m_eqWindow->resize(620, 460);
        // Shortcuts are window-scoped: Space, J / K / L, undo work in the tool window too.
        m_eqWindow->addActions(window()->actions());
    }
    m_eqWindow->show();
    m_eqWindow->raise();
    m_eqWindow->activateWindow();
    return m_eqWindow;
}

DynamicsWindow* MixerStrip::openDynamics()
{
    if (m_target.isVca())
        return nullptr;
    if (!m_dynamicsWindow) {
        m_dynamicsWindow = new DynamicsWindow(m_controller, m_meters, m_target, window());
        m_dynamicsWindow->addActions(window()->actions()); // window-scoped shortcuts
    }
    m_dynamicsWindow->show();
    m_dynamicsWindow->raise();
    m_dynamicsWindow->activateWindow();
    return m_dynamicsWindow;
}

SendsWindow* MixerStrip::openSends()
{
    if (m_target.isVca())
        return nullptr;
    if (!m_sendsWindow) {
        m_sendsWindow = new SendsWindow(m_controller, m_target, window());
        m_sendsWindow->addActions(window()->actions());
    }
    m_sendsWindow->show();
    m_sendsWindow->raise();
    m_sendsWindow->activateWindow();
    return m_sendsWindow;
}

void MixerStrip::setInvert(bool left, bool right)
{
    m_controller->edit(tr("Phase Invert"), [&](TimelineData& d) {
        return mixerops::setStripInvert(d, m_target, left, right);
    });
}

void MixerStrip::fillBusMenu()
{
    QMenu* menu = m_bus->menu();
    menu->clear();
    const TimelineData& d = m_controller->data();
    const TrackData* t = mixerops::audioTrack(d, m_target.id);
    if (!t)
        return;
    for (const BusData& b : d.mixer.buses) {
        QAction* a = menu->addAction(busDisplayName(b));
        a->setCheckable(true);
        if (b.aux) { // send-only input: use the Sends window
            a->setEnabled(false);
            a->setToolTip(tr("Aux bus: tracks reach it with a send, not a route"));
        }
        a->setChecked(t->mix.buses.contains(b.id));
        const int id = b.id;
        connect(a, &QAction::triggered, this, [this, id](bool on) {
            m_controller->edit(
                on ? tr("Assign to Bus") : tr("Remove from Bus"), [&](TimelineData& data) {
                    return mixerops::setTrackRoute(data, m_target.id, id, on);
                });
        });
    }
}

void MixerStrip::setSelected(bool selected)
{
    if (m_selected == selected)
        return;
    m_selected = selected;
    if (style::resolveLook())
        refresh(m_frame); // the name plate lights up
    update();
}

void MixerStrip::mousePressEvent(QMouseEvent* event)
{
    emit selectRequested(m_target);
    QWidget::mousePressEvent(event);
}

void MixerStrip::paintEvent(QPaintEvent* event)
{
    if (!style::resolveLook()) {
        QWidget::paintEvent(event);
        if (!m_selected)
            return;
        QPainter p(this);
        p.setPen(QPen(schemeColors().focus, 2));
        p.setBrush(Qt::NoBrush);
        p.drawRect(rect().adjusted(1, 1, -1, -1));
        return;
    }
    QPainter p(this);
    p.fillRect(rect(), schemeColors().window);
    // The strip's right edge: a hairline like the row separators.
    p.fillRect(QRect(width() - 1, 0, 1, height()), rowLine());
}

quint64 MixerStrip::addEffect(const QString& type)
{
    if (!m_target.isTrack())
        return 0;
    quint64 added = 0;
    m_controller->edit(tr("Add Audio Effect"), [&](TimelineData& d) {
        added = mixerops::addTrackEffect(d, m_target.id, type);
        return added != 0;
    });
    if (added)
        emit selectRequested(m_target);
    return added;
}

void MixerStrip::fillEffectMenu()
{
    QMenu* menu = m_addEffect->menu();
    menu->clear();
    const EffectRegistry& registry = EffectRegistry::instance();
    const QVector<const EffectDescriptor*> effects
        = registry.byCategory(EffectCategory::AudioEffect);
    auto addEntry = [&](QMenu* into, const EffectDescriptor* d) {
        const QString id = d->id;
        QAction* a = into->addAction(d->name);
        a->setToolTip(d->description);
        connect(a, &QAction::triggered, this, [this, id] { addEffect(id); });
    };
    for (const QString& group : registry.groups(EffectCategory::AudioEffect)) {
        QMenu* sub = menu->addMenu(EffectRegistry::groupName(group));
        for (const EffectDescriptor* d : effects) {
            if (d->group == group)
                addEntry(sub, d);
        }
    }
    for (const EffectDescriptor* d : effects) {
        if (d->group.isEmpty())
            addEntry(menu, d);
    }
}

void MixerStrip::rebuildSlots(const TimelineData& d)
{
    const TrackData* t = mixerops::audioTrack(d, m_target.id);
    QVector<quint64> ids;
    QVector<bool> on;
    if (t) {
        for (const EffectInstance& fx : t->mix.effects) {
            ids.append(fx.id);
            on.append(fx.enabled);
        }
    }
    if (ids == m_slotIds && on == m_slotOn)
        return;
    m_slotIds = ids;
    m_slotOn = on;
    if (style::resolveLook())
        QMetaObject::invokeMethod(this, &MixerStrip::rowsChanged, Qt::QueuedConnection);
    while (QLayoutItem* item = m_slotLayout->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->hide();
            w->setProperty("kkRetired", true); // waits for deleteLater()
            w->deleteLater();
        }
        delete item;
    }
    if (!t)
        return;
    const EffectRegistry& registry = EffectRegistry::instance();
    for (const EffectInstance& fx : t->mix.effects) {
        const EffectDescriptor* desc = registry.find(fx.type);
        const QString name = desc ? desc->name : fx.type;
        const quint64 id = fx.id;
        auto* row = new QWidget;
        row->setObjectName(QStringLiteral("FxSlot"));
        // The strip is narrow: the name gets the full width on its own line, the bypass dot
        // and the remove cross sit under it.
        auto* h = new QGridLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(0);
        auto* bypass = new QToolButton;
        bypass->setObjectName(QStringLiteral("FxSlotBypass"));
        bypass->setText(QStringLiteral("●"));
        bypass->setCheckable(true);
        bypass->setChecked(fx.enabled);
        bypass->setAutoRaise(true);
        bypass->setFocusPolicy(Qt::NoFocus);
        bypass->setFixedWidth(style::resolveLook() ? 14 : 18);
        bypass->setToolTip(tr("Lit: the effect is on. Click to bypass %1, click again to switch "
                              "it on.")
                .arg(name));
        auto* label = new QLabel;
        label->setObjectName(QStringLiteral("FxSlotName"));
        label->setProperty("kkEffectId", qulonglong(id));
        // The slot is narrow: the long names get a short one here (the tip has the full name).
        QString slotText = name;
        if (fx.type == QLatin1String(afxid::VoiceIsolation))
            slotText = tr("Voice Iso");
        else if (fx.type == QLatin1String(afxid::LevelerFx))
            slotText = tr("Leveler");
        else if (fx.type == QLatin1String(afxid::NoiseReduction))
            slotText = tr("Denoise");
        else if (fx.type == QLatin1String(afxid::StereoWidth))
            slotText = tr("Width");
        else if (fx.type == QLatin1String(afxid::Multiband))
            slotText = tr("Multiband");
        textfit::setElidedText(label, slotText,
            tr("%1: double-click to open its controls in the Inspector").arg(name));
        if (!fx.enabled) { // bypassed: italic (a disabled label would take no double-click)
            QFont f = label->font();
            f.setItalic(true);
            label->setFont(f);
        }
        label->installEventFilter(this);
        auto* remove = new QToolButton;
        remove->setObjectName(QStringLiteral("FxSlotRemove"));
        remove->setText(QStringLiteral("×"));
        remove->setAutoRaise(true);
        remove->setFocusPolicy(Qt::NoFocus);
        remove->setFixedWidth(style::resolveLook() ? 14 : 18);
        remove->setToolTip(tr("Remove %1 from this track").arg(name));
        label->setAlignment(Qt::AlignCenter);
        h->addWidget(label, 0, 0, 1, 3);
        h->addWidget(bypass, 1, 0);
        h->addWidget(remove, 1, 2);
        h->setColumnStretch(1, 1);
        m_slotLayout->addWidget(row);
        connect(bypass, &QToolButton::clicked, this, [this, id](bool on) {
            emit selectRequested(m_target);
            m_controller->edit(on ? tr("Enable Audio Effect") : tr("Bypass Audio Effect"),
                [&](TimelineData& data) {
                    return mixerops::setTrackEffectEnabled(data, m_target.id, id, on);
                });
        });
        connect(remove, &QToolButton::clicked, this, [this, id] {
            emit selectRequested(m_target);
            m_controller->edit(tr("Remove Audio Effect"), [&](TimelineData& data) {
                return mixerops::removeTrackEffect(data, m_target.id, id);
            });
        });
    }
}

void MixerStrip::dragEnterEvent(QDragEnterEvent* event)
{
    if (!m_target.isTrack() || !event->mimeData()->hasFormat(QLatin1String(mime::Effect)))
        return;
    const QString id = QString::fromUtf8(event->mimeData()->data(QLatin1String(mime::Effect)));
    const EffectDescriptor* d = EffectRegistry::instance().find(id);
    if (d && d->category == EffectCategory::AudioEffect)
        event->acceptProposedAction();
}

void MixerStrip::dragMoveEvent(QDragMoveEvent* event)
{
    event->acceptProposedAction();
}

void MixerStrip::dropEvent(QDropEvent* event)
{
    const QString id = QString::fromUtf8(event->mimeData()->data(QLatin1String(mime::Effect)));
    if (addEffect(id))
        event->acceptProposedAction();
}

bool MixerStrip::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_arm && event->type() == QEvent::ToolTip) {
        if (const VoiceOverController* vo = m_controller->voiceOver(); vo && m_target.isTrack())
            m_arm->setToolTip(voiceOverArmTooltip(vo, m_target.id));
        return false;
    }
    if (event->type() == QEvent::MouseButtonDblClick && watched != m_name) {
        const QVariant id = watched->property("kkEffectId");
        if (id.isValid() && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
            emit selectRequested(m_target);
            emit effectOpenRequested(m_target, id.toULongLong());
            return true;
        }
    }
    if (watched == m_name && event->type() == QEvent::MouseButtonPress)
        emit selectRequested(m_target);
    if (watched == m_name && event->type() == QEvent::MouseButtonDblClick
        && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
        askRename();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void MixerStrip::askRename()
{
    const TimelineData& d = m_controller->data();
    const bool bus = m_target.isBus();
    const bool vca = m_target.isVca();
    const QString current = mixerops::targetName(d, m_target);
    if (m_namePrompt) {
        if (const auto name = m_namePrompt(current))
            renameTarget(*name);
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, vca ? tr("Rename VCA Group") : bus ? tr("Rename Bus") : tr("Rename Track"),
        tr("Name:"), QLineEdit::Normal, current, &ok);
    if (ok)
        renameTarget(name);
}

void MixerStrip::renameTarget(const QString& name)
{
    const bool bus = m_target.isBus();
    const QString trimmed = name.trimmed();
    if (m_target.isVca()) {
        m_controller->edit(tr("Rename VCA Group"), [&](TimelineData& data) {
            return mixerops::renameVca(data, int(m_target.id), trimmed);
        });
        return;
    }
    m_controller->edit(bus ? tr("Rename Bus") : tr("Rename Track"), [&](TimelineData& data) {
        if (bus)
            return mixerops::renameBus(data, int(m_target.id), trimmed);
        TrackData* t = mixerops::audioTrack(data, m_target.id);
        if (!t || t->name == trimmed)
            return false;
        t->name = trimmed;
        return true;
    });
}

void MixerStrip::showNameMenu(const QPoint& globalPos)
{
    if (m_target.isVca()) {
        showVcaMenu(globalPos);
        return;
    }
    const TimelineData& d = m_controller->data();
    QMenu menu;
    const bool bus = m_target.isBus();
    const bool mono = bus ? mixerops::bus(d, int(m_target.id))->mono
                          : mixerops::audioTrack(d, m_target.id)->mix.mono;
    QAction* monoAction = menu.addAction(tr("Mono"));
    monoAction->setCheckable(true);
    monoAction->setChecked(mono);
    QAction* stereoAction = menu.addAction(tr("Stereo"));
    stereoAction->setCheckable(true);
    stereoAction->setChecked(!mono);
    QAction* rename = nullptr;
    QAction* remove = nullptr;
    QAction* aux = nullptr;
    if (!bus) {
        menu.addSeparator();
        rename = menu.addAction(tr("Rename Track…"));
        QMenu* groups = menu.addMenu(tr("VCA Group"));
        const TrackData* t = mixerops::audioTrack(d, m_target.id);
        auto entry = [&](const QString& text, int id) {
            QAction* a = groups->addAction(text);
            a->setCheckable(id >= 0);
            a->setChecked(id >= 0 && t->mix.vca == id);
            a->setData(id);
        };
        entry(tr("None"), 0);
        for (const VcaData& v : d.mixer.vcas)
            entry(vcaDisplayName(v), v.id);
        groups->addSeparator();
        entry(tr("New VCA Group"), -1);
        connect(groups, &QMenu::triggered, this,
            [this](QAction* a) { assignVca(a->data().toInt()); });
    } else {
        menu.addSeparator();
        rename = menu.addAction(tr("Rename Bus…"));
        remove = menu.addAction(tr("Delete Bus"));
        remove->setEnabled(m_target.id != quint64(kMainBusId));
        const BusData* thisBus = mixerops::bus(d, int(m_target.id));
        aux = menu.addAction(tr("Aux Bus (send only)"));
        aux->setCheckable(true);
        aux->setChecked(thisBus && thisBus->aux);
        aux->setEnabled(m_target.id != quint64(kMainBusId)
            && int(m_target.id) != d.mixer.outputBus);
        aux->setToolTip(tr("An aux bus takes its input from sends only: tracks cannot be "
                           "routed to it. The main bus and the output bus cannot be aux buses"));
    }
    menu.addSeparator();
    QAction* normalize = menu.addAction(tr("Normalize Audio Levels…"));
    normalize->setToolTip(tr("Measure the whole mix of this channel and move its fader by one "
                             "gain so it reaches a loudness or peak target"));
    QAction* chosen = menu.exec(globalPos);
    if (!chosen || (chosen->parent() != &menu)) // the VCA Group entries act by themselves
        return;
    if (chosen == normalize) {
        // The output bus is the main mix (what is heard and rendered).
        const bool mainMix = bus && int(m_target.id) == d.mixer.outputBus;
        normalizeMix(m_controller->project(),
            mainMix ? std::nullopt : std::optional<MixTarget>(m_target), this);
        return;
    }
    if (chosen == monoAction || chosen == stereoAction) {
        const bool wantMono = chosen == monoAction;
        m_controller->edit(tr("Channel Format"), [&](TimelineData& data) {
            return bus ? mixerops::setBusMono(data, int(m_target.id), wantMono)
                       : mixerops::setTrackMono(data, m_target.id, wantMono);
        });
    } else if (chosen == rename) {
        askRename();
    } else if (aux && chosen == aux) {
        const bool on = aux->isChecked();
        m_controller->edit(on ? tr("Make Aux Bus") : tr("Make Normal Bus"),
            [&](TimelineData& data) { return mixerops::setBusAux(data, int(m_target.id), on); });
    } else if (chosen == remove) {
        m_controller->edit(tr("Delete Bus"),
            [&](TimelineData& data) { return mixerops::removeBus(data, int(m_target.id)); });
    }
}

void MixerStrip::showVcaMenu(const QPoint& globalPos)
{
    const TimelineData& d = m_controller->data();
    const int id = int(m_target.id);
    QMenu menu;
    QAction* rename = menu.addAction(tr("Rename VCA Group…"));
    QMenu* tracks = menu.addMenu(tr("Tracks"));
    for (const TrackData& t : d.audioTracks) {
        QAction* a = tracks->addAction(mixerops::targetName(d, MixTarget::track(t.id)));
        a->setCheckable(true);
        a->setChecked(t.mix.vca == id);
        const quint64 trackId = t.id;
        connect(a, &QAction::triggered, this, [this, trackId, id](bool on) {
            m_controller->edit(tr("Assign to VCA Group"), [&](TimelineData& data) {
                return mixerops::setTrackVca(data, trackId, on ? id : 0);
            });
        });
    }
    tracks->setEnabled(!d.audioTracks.empty());
    QAction* clear = menu.addAction(tr("Clear Automation"));
    const VcaData* v = mixerops::vca(d, id);
    clear->setEnabled(v && !v->mix.automationKeys.values.isEmpty());
    menu.addSeparator();
    QAction* remove = menu.addAction(tr("Delete VCA Group"));
    QAction* chosen = menu.exec(globalPos);
    if (chosen == rename) {
        askRename();
    } else if (chosen == clear) {
        m_controller->edit(tr("Clear Automation"), [&](TimelineData& data) {
            const quint64 owner = mixerops::vcaAutomationId(id);
            const bool level = mixerops::clearAutomation(data, owner, mixkeys::kVolumeDb);
            const bool mute = mixerops::clearAutomation(data, owner, mixkeys::kMute);
            return level || mute;
        });
    } else if (chosen == remove) {
        m_controller->edit(tr("Delete VCA Group"),
            [&](TimelineData& data) { return mixerops::removeVca(data, id); });
    }
}

} // namespace kk
