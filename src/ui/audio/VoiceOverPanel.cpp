// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/audio/VoiceOverPanel.h"

#include "core/Preferences.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/common/AppContext.h"
#include "ui/common/Icons.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHideEvent>
#include <QShowEvent>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {
constexpr int kFloorDb = -48;
}

VoiceOverPanel::VoiceOverPanel(AppContext& ctx, QWidget* parent)
    : QDialog(parent, Qt::Tool)
    , m_ctx(ctx)
    , m_vo(ctx.voiceOver)
{
    setObjectName(QStringLiteral("VoiceOverPanel"));
    setWindowTitle(tr("Voice-Over"));
    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    layout->addLayout(form);

    m_input = new QComboBox;
    m_input->setObjectName(QStringLiteral("VoiceOverInput"));
    m_input->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_input->setMinimumContentsLength(24);
    m_input->setToolTip(tr("The microphone or line input to record from."));
    form->addRow(tr("Input"), m_input);
    m_level = new QProgressBar;
    m_level->setObjectName(QStringLiteral("VoiceOverLevel"));
    m_level->setRange(kFloorDb, 0);
    m_level->setTextVisible(false);
    m_level->setToolTip(tr("Level of the input"));
    form->addRow(tr("Level"), m_level);
    m_track = new QComboBox;
    m_track->setObjectName(QStringLiteral("VoiceOverTrack"));
    m_track->setToolTip(tr("The audio track the take is put on, from the playhead. A new track "
                           "leaves the others as they are."));
    form->addRow(tr("Record onto"), m_track);
    m_countIn = new QSpinBox;
    m_countIn->setObjectName(QStringLiteral("VoiceOverPanelCountIn"));
    m_countIn->setRange(0, 10);
    m_countIn->setSuffix(tr(" s"));
    m_countIn->setSpecialValueText(tr("None"));
    m_countIn->setToolTip(tr("Seconds counted down before the recording starts."));
    form->addRow(tr("Count-in"), m_countIn);
    m_offset = new QSpinBox;
    m_offset->setObjectName(QStringLiteral("VoiceOverPanelOffset"));
    m_offset->setRange(-1000, 1000);
    m_offset->setSuffix(tr(" ms"));
    m_offset->setToolTip(tr("Kinoklip measures the delay of the sound devices. Raise this if "
                            "your voice still comes in late, lower it if it comes early."));
    form->addRow(tr("Manual offset"), m_offset);
    m_mute = new QCheckBox(tr("Mute the timeline while recording"));
    m_mute->setObjectName(QStringLiteral("VoiceOverMute"));
    m_mute->setToolTip(tr("Silences the speakers or headphones while you speak. The project "
                          "is not changed."));
    form->addRow(QString(), m_mute);
    auto* monitor = new QCheckBox(tr("Hear the input (use headphones)"));
    monitor->setObjectName(QStringLiteral("VoiceOverMonitor"));
    monitor->setToolTip(tr("Plays what the input hears while this window is open. Use "
                           "headphones, or the sound feeds back."));
    form->addRow(QString(), monitor);
    if (m_vo) {
        monitor->setChecked(m_vo->monitoring());
        connect(monitor, &QCheckBox::toggled, m_vo, &VoiceOverController::setMonitoring);
        connect(m_vo, &VoiceOverController::inputChanged, monitor, [this, monitor] {
            const QSignalBlocker block(monitor);
            monitor->setChecked(m_vo->monitoring());
        });
    }

    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("VoiceOverStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    m_record = new QPushButton;
    m_record->setObjectName(QStringLiteral("VoiceOverRecord"));
    m_record->setAutoDefault(false);
    m_record->setToolTip(tr("Starts the count-in and the recording, or stops it."));
    layout->addWidget(m_record);

    connect(m_countIn, &QSpinBox::valueChanged, this,
        [](int v) { QSettings().setValue(QLatin1String(prefs::kVoiceOverCountIn), v); });
    connect(m_offset, &QSpinBox::valueChanged, this,
        [](int v) { QSettings().setValue(QLatin1String(prefs::kVoiceOverLatencyMs), v); });
    connect(m_mute, &QCheckBox::toggled, this,
        [](bool on) { QSettings().setValue(QLatin1String(prefs::kVoiceOverMute), on); });
    connect(m_record, &QPushButton::clicked, this, &VoiceOverPanel::toggleRecording);
    if (!m_vo) {
        m_record->setEnabled(false);
        return;
    }
    connect(m_input, &QComboBox::activated, this, [this] {
        m_vo->setInputFor(target(), m_input->currentData().toByteArray());
    });
    connect(m_track, &QComboBox::activated, this, [this] {
        QSettings().setValue(QStringLiteral("voiceOver/newTrack"), target() == 0);
        openMeter();
    });
    connect(m_vo, &VoiceOverController::levelChanged, this, [this] {
        const float peak = m_vo->peak();
        const int db = peak > 0 ? int(std::lround(20.0 * std::log10(peak))) : kFloorDb;
        m_level->setValue(std::clamp(db, kFloorDb, 0));
    });
    connect(m_vo, &VoiceOverController::stateChanged, this, [this] { refresh(); });
    connect(m_vo, &VoiceOverController::countInTick, this, [this](int left) {
        if (left > 0)
            m_status->setText(tr("Recording in %1…").arg(left));
    });
    connect(m_vo, &VoiceOverController::message, this,
        [this](const QString& text) { m_status->setText(text); });
    connect(m_vo, &VoiceOverController::takeFinished, this,
        [this](const VoiceOverController::Take& take) {
            // A take cut short by the device keeps saying why.
            const QString problem = m_vo->problem();
            m_status->setText(
                problem.isEmpty() ? tr("Take %1 added.").arg(take.number) : problem);
        });
    if (ctx.project && ctx.project->timeline()) {
        connect(ctx.project->timeline(), &Timeline::changed, this, [this] {
            if (isVisible())
                fillTracks();
        });
    }
}

quint64 VoiceOverPanel::target() const
{
    return m_track->currentData().toULongLong();
}

void VoiceOverPanel::fillInputs()
{
    const QSignalBlocker block(m_input);
    m_input->clear();
    if (!m_vo)
        return;
    const QList<AudioInputDevice> devices = m_vo->inputs();
    if (!devices.isEmpty())
        m_input->addItem(tr("Default (%1)").arg(devices.first().description), QByteArray());
    for (const AudioInputDevice& d : devices)
        m_input->addItem(d.description, d.id);
    const quint64 track = target();
    if (m_vo->hasOwnInput(track))
        m_input->setCurrentIndex(std::max(0, m_input->findData(m_vo->inputFor(track))));
}

void VoiceOverPanel::fillTracks()
{
    const QSignalBlocker block(m_track);
    const quint64 before = m_track->count() ? target() : 0;
    const bool first = m_track->count() == 0;
    m_track->clear();
    m_track->addItem(tr("A new track"), qulonglong(0));
    const TimelineData& data = m_ctx.project->timeline()->data();
    for (size_t i = 0; i < data.audioTracks.size(); ++i) {
        const TrackData& t = data.audioTracks[i];
        if (!t.locked)
            m_track->addItem(trackDisplayName(t, int(i)), qulonglong(t.id));
    }
    quint64 wanted = before;
    if (first) {
        wanted = m_vo->armedTrackId();
        if (!wanted && !QSettings().value(QStringLiteral("voiceOver/newTrack"), false).toBool()
            && m_track->count() > 1)
            wanted = m_track->itemData(1).toULongLong();
    }
    m_track->setCurrentIndex(std::max(0, m_track->findData(qulonglong(wanted))));
}

void VoiceOverPanel::openMeter()
{
    if (!m_vo || m_vo->state() != VoiceOverController::State::Idle)
        return;
    const quint64 track = target();
    if (track) {
        if (!m_vo->isArmed(track))
            m_armedByPanel = m_vo->arm(track);
    } else {
        if (m_armedByPanel)
            m_vo->disarm();
        m_armedByPanel = false;
        // An armed track (from its R button) keeps its input open; a new one replaces it.
        if (m_vo->armedTrackId())
            m_vo->disarm();
        m_vo->startPreview();
    }
    fillInputs();
}

void VoiceOverPanel::toggleRecording()
{
    if (!m_vo)
        return;
    if (m_vo->state() != VoiceOverController::State::Idle) {
        m_vo->stopRecording();
        return;
    }
    m_status->clear();
    quint64 track = target();
    if (!track) {
        if (!m_vo->problem().isEmpty()) {
            m_status->setText(m_vo->problem());
            return;
        }
        track = m_vo->addRecordingTrack();
        fillTracks();
        m_track->setCurrentIndex(std::max(0, m_track->findData(qulonglong(track))));
    }
    if (!m_vo->isArmed(track)) {
        if (!m_vo->arm(track))
            return;
        m_armedByPanel = true;
    }
    m_vo->startRecording();
}

void VoiceOverPanel::refresh()
{
    const bool busy = m_vo && m_vo->state() != VoiceOverController::State::Idle;
    m_record->setText(busy ? tr("Stop") : tr("Record"));
    m_input->setEnabled(!busy);
    m_track->setEnabled(!busy);
    m_countIn->setEnabled(!busy);
    if (m_vo && m_vo->state() == VoiceOverController::State::Recording)
        m_status->setText(tr("Recording…"));
}

void VoiceOverPanel::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    {
        const QSignalBlocker a(m_countIn), b(m_offset), c(m_mute);
        m_countIn->setValue(prefs::voiceOverCountInSeconds());
        m_offset->setValue(prefs::voiceOverLatencyMs());
        m_mute->setChecked(
            QSettings().value(QLatin1String(prefs::kVoiceOverMute), false).toBool());
    }
    m_level->setValue(kFloorDb);
    m_status->clear();
    m_track->clear();
    fillTracks();
    refresh();
    openMeter();
}

void VoiceOverPanel::hideEvent(QHideEvent* event)
{
    if (m_vo && !event->spontaneous()) {
        if (m_vo->state() != VoiceOverController::State::Idle)
            m_vo->stopRecording();
        if (m_armedByPanel)
            m_vo->disarm();
        m_armedByPanel = false;
        m_vo->stopPreview();
    }
    QDialog::hideEvent(event);
}

void openVoiceOverPanel(AppContext& ctx, QWidget* window)
{
    auto* panel = window->findChild<VoiceOverPanel*>();
    if (!panel)
        panel = new VoiceOverPanel(ctx, window);
    panel->show();
    panel->raise();
    panel->activateWindow();
}

QToolButton* makeVoiceOverButton(AppContext& ctx, QWidget* parent, int iconSize)
{
    auto* button = new QToolButton(parent);
    button->setObjectName(QStringLiteral("VoiceOverButton"));
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setToolTip(VoiceOverPanel::tr("Record a voice-over"));
    button->setIconSize(QSize(iconSize, iconSize));
    button->setIcon(paletteIcon(QStringLiteral("microphone"),
        [](QPainter& p, const QSizeF& size, const QColor& color) {
            const double w = size.width();
            const double h = size.height();
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawRoundedRect(QRectF(w * 0.37, h * 0.08, w * 0.26, h * 0.5), w * 0.13, w * 0.13);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(color, std::max(1.0, w * 0.08), Qt::SolidLine, Qt::RoundCap));
            p.drawArc(QRectF(w * 0.24, h * 0.18, w * 0.52, h * 0.54), 180 * 16, 180 * 16);
            p.drawLine(QPointF(w * 0.5, h * 0.72), QPointF(w * 0.5, h * 0.9));
            p.drawLine(QPointF(w * 0.34, h * 0.9), QPointF(w * 0.66, h * 0.9));
        }));
    QObject::connect(button, &QToolButton::clicked, button, [&ctx, button] {
        openVoiceOverPanel(ctx, button->window());
    });
    return button;
}

} // namespace kk
