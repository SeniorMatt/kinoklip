// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/audio/VoiceOverController.h"

#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "media/WavWriter.h"
#include "playback/MonitorControls.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/AppContext.h"
#include "ui/common/MediaStore.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

constexpr int kDecayMs = 33;
constexpr int kClipHoldMs = 2000;
constexpr int kBeepBufferMs = 150;
constexpr const char* kBinName = "Voice Over";

QString safeFileName(QString name)
{
    static const QRegularExpression bad(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]"));
    name.replace(bad, QStringLiteral("_"));
    name = name.trimmed();
    return name.isEmpty() ? QStringLiteral("Audio") : name;
}

} // namespace

VoiceOverController::VoiceOverController(
    AppContext& ctx, AudioInputFactory factory, QObject* parent)
    : QObject(parent)
    , m_ctx(ctx)
    , m_factory(std::move(factory))
    , m_lister(&systemAudioInputs)
    , m_problemCheck(&systemAudioInputProblem)
    , m_monitorFactory(qtAudioMonitorFactory())
{
    ctx.voiceOver = this;
    if (ctx.playback)
        m_heard = [engine = ctx.playback] { return engine->heardSeconds(); };
    m_decayTimer.setInterval(kDecayMs);
    connect(&m_decayTimer, &QTimer::timeout, this, &VoiceOverController::decay);
    m_countTimer.setSingleShot(true);
    m_countTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_countTimer, &QTimer::timeout, this, &VoiceOverController::tickCountIn);
    if (ctx.project) {
        connect(ctx.project, &Project::activeTimelineChanged, this, [this] { checkArmedTrack(); });
        connect(ctx.project->timeline(), &Timeline::changed, this, [this] { checkArmedTrack(); });
    }
}

VoiceOverController::~VoiceOverController()
{
    if (m_state != State::Idle) {
        m_countTimer.stop();
        restoreMute();
        for (Writer& w : m_writers) {
            w.wav->close();
            QFile::remove(w.path);
        }
    }
    if (m_ctx.voiceOver == this)
        m_ctx.voiceOver = nullptr;
}

void VoiceOverController::setDeviceSource(
    std::function<QList<AudioInputDevice>()> lister, std::function<QString()> problemCheck)
{
    m_lister = std::move(lister);
    m_problemCheck = std::move(problemCheck);
    // A replaced source (tests, a device list from elsewhere) is cheap and answers at once.
    m_shownProblem = m_problemCheck ? m_problemCheck() : QString();
    m_shownProblemAge.start();
    m_shownProblemKnown = true;
}

// ---- Arming ----

std::optional<TrackRef> VoiceOverController::armedRef() const
{
    if (!m_armedTrack || !m_ctx.project)
        return std::nullopt;
    if (m_ctx.project->activeTimelineUid() != m_armedTimeline)
        return std::nullopt;
    const TimelineData& data = m_ctx.project->timeline()->data();
    for (size_t i = 0; i < data.audioTracks.size(); ++i) {
        if (data.audioTracks[i].id == m_armedTrack)
            return TrackRef {TrackType::Audio, int(i)};
    }
    return std::nullopt;
}

void VoiceOverController::refuse(const QString& text)
{
    m_lastMessage = text;
    emit message(text, true);
}

QString VoiceOverController::problem() const
{
    if (!m_deviceProblem.isEmpty())
        return m_deviceProblem;
    return m_problemCheck ? m_problemCheck() : QString();
}

QString VoiceOverController::problemForDisplay() const
{
    if (!m_deviceProblem.isEmpty())
        return m_deviceProblem;
    constexpr qint64 kMaxAgeMs = 3000;
    constexpr int kFirstCheckDelayMs = 2500;
    if (m_shownProblemKnown && m_shownProblemAge.elapsed() < kMaxAgeMs)
        return m_shownProblem;
    if (!m_shownProblemKnown) {
        // Not at the first paint: the check loads Qt Multimedia. Later, with the pages built.
        if (!m_shownProblemScheduled) {
            m_shownProblemScheduled = true;
            auto* self = const_cast<VoiceOverController*>(this);
            QTimer::singleShot(kFirstCheckDelayMs, self, [self] {
                self->m_shownProblem = self->m_problemCheck ? self->m_problemCheck() : QString();
                self->m_shownProblemAge.start();
                self->m_shownProblemKnown = true;
                emit self->inputChanged(); // the timeline and the strips draw again
            });
        }
        return {};
    }
    m_shownProblem = m_problemCheck ? m_problemCheck() : QString();
    m_shownProblemAge.restart();
    return m_shownProblem;
}

bool VoiceOverController::arm(quint64 trackId)
{
    if (m_state != State::Idle) {
        refuse(tr("Stop the recording before arming another track."));
        return false;
    }
    if (trackId == m_armedTrack && m_input && m_also.empty())
        return true;
    const TimelineData& data = m_ctx.project->timeline()->data();
    const TrackData* track = nullptr;
    for (const TrackData& t : data.audioTracks) {
        if (t.id == trackId)
            track = &t;
    }
    if (!track) {
        refuse(tr("Only audio tracks can be armed."));
        return false;
    }
    if (track->locked) {
        refuse(tr("The track is locked. Unlock it to record onto it."));
        return false;
    }
    m_deviceProblem.clear();
    const QString why = problem();
    if (!why.isEmpty()) {
        refuse(why);
        return false;
    }
    const quint64 previous = m_armedTrack;
    m_also.clear();
    m_armedTrack = trackId;
    m_armedTimeline = m_ctx.project->activeTimelineUid();
    openInput();
    if (!m_input) {
        m_armedTrack = 0;
        m_armedTimeline = 0;
        if (previous)
            emit armedChanged();
        refuse(m_deviceProblem.isEmpty() ? tr("The microphone could not be opened.")
                                         : m_deviceProblem);
        return false;
    }
    m_lastMessage.clear();
    emit armedChanged();
    return true;
}

void VoiceOverController::disarm()
{
    if (m_state != State::Idle)
        stopRecording();
    if (!m_armedTrack)
        return;
    closeInput();
    m_armedTrack = 0;
    m_armedTimeline = 0;
    m_also.clear();
    if (m_preview)
        openInput();
    emit armedChanged();
}

bool VoiceOverController::startPreview()
{
    m_preview = true;
    if (m_input)
        return true;
    m_deviceProblem.clear();
    const QString why = problem();
    if (why.isEmpty())
        openInput();
    if (!m_input) {
        refuse(why.isEmpty() ? m_deviceProblem : why);
        return false;
    }
    m_lastMessage.clear();
    return true;
}

void VoiceOverController::stopPreview()
{
    m_preview = false;
    if (!m_armedTrack)
        closeInput();
}

quint64 VoiceOverController::addRecordingTrack()
{
    Project* project = m_ctx.project;
    project->beginEdit(tr("Add Track"));
    const int index = editops::addTrack(project->timeline()->mutableData(), TrackType::Audio);
    project->endEdit();
    const auto& tracks = project->timeline()->data().audioTracks;
    if (index < 0 || index >= int(tracks.size()))
        return 0;
    const quint64 id = tracks[size_t(index)].id;
    if (m_inputs.contains(0))
        m_inputs.insert(id, m_inputs.value(0));
    return id;
}

std::vector<quint64> VoiceOverController::armedTracks() const
{
    std::vector<quint64> tracks;
    if (m_armedTrack) {
        tracks.push_back(m_armedTrack);
        tracks.insert(tracks.end(), m_also.begin(), m_also.end());
    }
    return tracks;
}

bool VoiceOverController::armAlso(quint64 trackId)
{
    if (!m_armedTrack || !m_input)
        return arm(trackId);
    if (isArmed(trackId))
        return true;
    if (m_state != State::Idle) {
        refuse(tr("Stop the recording before arming another track."));
        return false;
    }
    const TrackData* track = nullptr;
    for (const TrackData& t : m_ctx.project->timeline()->data().audioTracks) {
        if (t.id == trackId)
            track = &t;
    }
    if (!track || track->locked) {
        refuse(track ? tr("The track is locked. Unlock it to record onto it.")
                     : tr("Only audio tracks can be armed."));
        return false;
    }
    if (inputFor(trackId) != inputFor(m_armedTrack)) {
        refuse(tr("Tracks recorded at the same time must use the same input."));
        return false;
    }
    const int count = int(m_also.size()) + 2;
    if (count > m_input->channels()) {
        refuse(tr("The input has %n channel(s): it cannot record that many tracks at once.",
            nullptr, m_input->channels()));
        return false;
    }
    m_also.push_back(trackId);
    m_lastMessage.clear();
    emit armedChanged();
    return true;
}

int VoiceOverController::channelFor(quint64 trackId) const
{
    const int channels = m_input ? m_input->channels() : 0;
    const int chosen = m_channels.value(trackId, -1);
    if (chosen >= 0 && chosen < channels)
        return chosen;
    if (m_also.empty())
        return -1;
    const std::vector<quint64> tracks = armedTracks();
    const auto it = std::find(tracks.begin(), tracks.end(), trackId);
    return it == tracks.end() ? -1 : int(it - tracks.begin()) % std::max(1, channels);
}

void VoiceOverController::setChannelFor(quint64 trackId, int channel)
{
    if (channel < 0)
        m_channels.remove(trackId);
    else
        m_channels.insert(trackId, channel);
    emit inputChanged();
}

void VoiceOverController::setMonitoring(bool on)
{
    if (m_monitoring == on)
        return;
    m_monitoring = on;
    openMonitor();
    emit inputChanged();
}

void VoiceOverController::openMonitor()
{
    m_monitor.reset();
    if (!m_monitoring || !m_input || !m_monitorFactory)
        return;
    m_monitor = m_monitorFactory(m_input->sampleRate(), std::max(1, m_input->channels()), 40);
    if (!m_monitor)
        refuse(tr("The input cannot be played on the output device."));
}

bool VoiceOverController::toggleArm(quint64 trackId)
{
    if (isArmed(trackId) && trackId != m_armedTrack) {
        m_also.erase(std::remove(m_also.begin(), m_also.end(), trackId), m_also.end());
        emit armedChanged();
        return true;
    }
    if (isArmed(trackId) && !m_also.empty() && m_state == State::Idle) {
        m_armedTrack = m_also.front();
        m_also.erase(m_also.begin());
        emit armedChanged();
        return true;
    }
    if (isArmed(trackId)) {
        disarm();
        return true;
    }
    return arm(trackId);
}

void VoiceOverController::checkArmedTrack()
{
    if (!m_armedTrack || m_state != State::Idle)
        return;
    const auto ref = armedRef();
    const TrackData* track = ref ? m_ctx.project->timeline()->data().track(*ref) : nullptr;
    if (!track || track->locked) {
        disarm();
        return;
    }
    const auto gone = [this](quint64 id) {
        const auto& tracks = m_ctx.project->timeline()->data().audioTracks;
        return std::none_of(tracks.begin(), tracks.end(),
            [id](const TrackData& t) { return t.id == id && !t.locked; });
    };
    const auto end = std::remove_if(m_also.begin(), m_also.end(), gone);
    if (end != m_also.end()) {
        m_also.erase(end, m_also.end());
        emit armedChanged();
    }
}

// ---- Input ----

QList<AudioInputDevice> VoiceOverController::inputs() const
{
    return m_lister ? m_lister() : QList<AudioInputDevice>();
}

QByteArray VoiceOverController::inputFor(quint64 trackId) const
{
    const auto it = m_inputs.constFind(trackId);
    if (it != m_inputs.constEnd())
        return *it;
    return prefs::audioInputDevice().toUtf8();
}

void VoiceOverController::setInputFor(quint64 trackId, const QByteArray& deviceId)
{
    if (deviceId.isEmpty())
        m_inputs.remove(trackId);
    else
        m_inputs.insert(trackId, deviceId);
    emit inputChanged();
    if (!trackId && !m_armedTrack && m_preview) {
        openInput();
        if (!m_input)
            refuse(m_deviceProblem);
        return;
    }
    if (isArmed(trackId) && m_state == State::Idle) {
        openInput();
        if (!m_input) {
            disarm();
            refuse(m_deviceProblem);
        }
    }
}

QString VoiceOverController::inputName(quint64 trackId) const
{
    const QByteArray id = inputFor(trackId);
    const QList<AudioInputDevice> devices = inputs();
    if (!id.isEmpty()) {
        for (const AudioInputDevice& d : devices) {
            if (d.id == id)
                return d.description;
        }
    }
    if (!devices.isEmpty())
        return devices.first().description;
    return tr("No input");
}

void VoiceOverController::openInput()
{
    closeInput();
    m_deviceProblem.clear();
    QString error;
    m_input = m_factory ? m_factory(inputFor(m_armedTrack), &error) : nullptr;
    if (!m_input) {
        m_deviceProblem = error.isEmpty() ? tr("No microphone was found.") : error;
        return;
    }
    connect(m_input.get(), &AudioInput::samples, this, &VoiceOverController::onSamples);
    connect(m_input.get(), &AudioInput::failed, this, &VoiceOverController::onInputFailed);
    if (!m_input->start()) {
        m_deviceProblem = m_input->error().isEmpty() ? tr("The microphone could not be opened.")
                                                     : m_input->error();
        m_input.reset();
        return;
    }
    m_openDevice = inputFor(m_armedTrack);
    if (m_openDevice.isEmpty()) {
        const QList<AudioInputDevice> devices = inputs();
        if (!devices.isEmpty())
            m_openDevice = devices.first().id;
    }
    m_decayTimer.start();
    openMonitor();
}

void VoiceOverController::closeInput()
{
    m_decayTimer.stop();
    m_monitor.reset();
    if (m_input) {
        m_input->disconnect(this);
        m_input->stop();
        m_input.release()->deleteLater(); // may be called from the input's own signal
    }
    m_peak = 0.0f;
    m_clipTimer.invalidate();
    emit levelChanged();
}

void VoiceOverController::onInputFailed(const QString& text)
{
    m_deviceProblem = text;
    if (m_state == State::Recording) {
        // Keep what was recorded so far: the take is finished as if Stop was pressed.
        emit message(text, true);
        stopRecording();
    } else if (m_state == State::CountIn) {
        stopRecording();
        refuse(text);
    }
    if (m_armedTrack && m_state == State::Idle) {
        closeInput();
        m_armedTrack = 0;
        m_armedTimeline = 0;
        m_also.clear();
        emit armedChanged();
        refuse(text);
    }
}

// ---- Level ----

bool VoiceOverController::clipped() const
{
    return m_clipTimer.isValid() && m_clipTimer.elapsed() < kClipHoldMs;
}

void VoiceOverController::decay()
{
    const float before = m_peak;
    m_peak = std::max(m_blockPeak, m_peak * 0.82f);
    m_blockPeak = 0.0f;
    if (m_peak < 0.002f)
        m_peak = 0.0f;
    if (m_peak != before)
        emit levelChanged();
    if (m_state == State::Recording)
        checkDevicePresent();
    // Some devices just stop delivering when they are unplugged.
    if (m_state == State::Recording && m_lastBlock.isValid()
        && m_lastBlock.elapsed() > kSilentInputMs)
        onInputFailed(tr("The microphone stopped delivering sound. What was recorded is kept."));
}

void VoiceOverController::onSamples(const std::vector<float>& block)
{
    if (block.empty())
        return;
    m_lastBlock.start();
    float peak = 0.0f;
    for (const float s : block)
        peak = std::max(peak, std::fabs(s));
    m_blockPeak = std::max(m_blockPeak, peak);
    m_peak = std::max(m_peak, peak);
    if (peak >= 0.99f)
        m_clipTimer.start();
    if (m_monitor)
        m_monitor->write(block);
    if (m_state == State::Recording && !m_writers.empty() && m_input) {
        const int channels = std::max(1, m_input->channels());
        const int64_t frames = int64_t(block.size()) / channels;
        std::vector<float> one;
        for (Writer& w : m_writers) {
            const float* data = block.data();
            if (w.channel >= 0) {
                one.resize(size_t(frames));
                for (int64_t i = 0; i < frames; ++i)
                    one[size_t(i)] = block[size_t(i * channels + w.channel)];
                data = one.data();
            }
            if (!w.wav->write(data, frames)) {
                abortTake(tr("The recording could not be written: %1").arg(w.wav->error()));
                return;
            }
        }
        measureSync();
    }
    if (!m_levelEmit.isValid() || m_levelEmit.elapsed() >= kDecayMs) {
        m_levelEmit.start();
        emit levelChanged();
    }
}

// ---- Recording ----

void VoiceOverController::measureSync()
{
    // The newest sample was captured `latency` ago and is framesWritten/rate into the file;
    // playback has been heard for E seconds: the take's head before the playback started is
    // their difference. Many blocks, after the streams have settled (blocks arrive late, never
    // early, which lowers the difference: a high percentile of them is used).
    if (!m_heard || m_syncSeconds.size() >= 400 || m_writers.empty() || !m_input)
        return;
    const auto heard = m_heard();
    if (!heard || *heard < 0.5)
        return;
    m_syncSeconds.push_back(double(m_writers.front().wav->framesWritten()) / m_input->sampleRate()
        + double(m_input->latencyUs()) / 1e6 - *heard);
}

void VoiceOverController::restoreMute()
{
    if (m_muteChanged)
        MonitorControls::shared().setMute(m_muteBefore);
    m_muteChanged = false;
}

void VoiceOverController::setState(State state)
{
    if (m_state == state)
        return;
    m_state = state;
    emit stateChanged(state);
}

bool VoiceOverController::startRecording()
{
    if (m_state != State::Idle) {
        refuse(tr("A recording is already under way."));
        return false;
    }
    if (!m_armedTrack) {
        refuse(tr("Arm an audio track first: click the R button of the track."));
        return false;
    }
    const auto ref = armedRef();
    const TrackData* track = ref ? m_ctx.project->timeline()->data().track(*ref) : nullptr;
    if (!track) {
        disarm();
        refuse(tr("The armed track is gone. Arm a track again."));
        return false;
    }
    if (track->locked) {
        refuse(tr("The track is locked. Unlock it to record onto it."));
        return false;
    }
    if (!m_input) {
        openInput();
        if (!m_input) {
            refuse(m_deviceProblem);
            return false;
        }
    }
    if (m_ctx.playback) {
        if (m_ctx.playback->isPlaying()) {
            refuse(tr("Stop playback before recording."));
            return false;
        }
        const int64_t end = m_ctx.playback->duration();
        if (end <= 0 || m_ctx.project->timeline()->playhead() >= end) {
            refuse(tr("There is nothing to play from the playhead on. Move the playhead before "
                      "the end of the timeline: recording stops where playback stops."));
            return false;
        }
    }
    m_lastMessage.clear();
    m_countRemaining = m_cue ? 0 : prefs::voiceOverCountInSeconds();
    if (m_countRemaining <= 0) {
        m_countRemaining = 0;
        beginTake();
        return m_state == State::Recording;
    }
    setState(State::CountIn);
    emit countInTick(m_countRemaining);
    m_countTotal = m_countRemaining;
    m_countClock.start();
    m_countTimer.start(1000);
    return true;
}

void VoiceOverController::tickCountIn()
{
    if (m_state != State::CountIn) {
        m_countTimer.stop();
        return;
    }
    // What is left follows the clock: the timer is only a wake-up call for the next second.
    const qint64 elapsed = m_countClock.elapsed();
    const int left = m_countTotal - int(elapsed / 1000);
    if (left > 0) {
        if (left != m_countRemaining) {
            m_countRemaining = left;
            emit countInTick(m_countRemaining);
        }
        m_countTimer.start(int(1000 - elapsed % 1000));
        return;
    }
    m_countTimer.stop();
    m_countRemaining = 0;
    beginTake();
}

QString VoiceOverController::takeFolder() const
{
    if (m_ctx.mediaStore && m_ctx.mediaStore->storesMedia()) {
        // The take is copied into the project file when it is finished; it is written aside.
        return QStandardPaths::writableLocation(QStandardPaths::TempLocation)
            + QStringLiteral("/kinoklip-voice-over");
    }
    const QString project = m_ctx.project ? m_ctx.project->filePath() : QString();
    const QString own = m_ctx.project ? m_ctx.project->settings().recordFolder : QString();
    if (!own.isEmpty()) {
        if (QDir::isAbsolutePath(own))
            return own;
        if (!project.isEmpty())
            return QFileInfo(project).absolutePath() + QLatin1Char('/') + own;
    }
    if (!project.isEmpty())
        return QFileInfo(project).absolutePath() + QStringLiteral("/Voice Over");
    // Never saved: the application's data folder (Save As moves nothing; relink if needed).
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/Voice Over");
}

QString VoiceOverController::takeBaseName(quint64 trackId) const
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    for (size_t i = 0; i < data.audioTracks.size(); ++i) {
        if (data.audioTracks[i].id == trackId)
            return safeFileName(trackDisplayName(data.audioTracks[i], int(i)));
    }
    return QStringLiteral("Audio");
}

int VoiceOverController::nextTakeNumber(const QString& base) const
{
    const QRegularExpression re(
        QStringLiteral("^%1 take (\\d+)\\.wav$").arg(QRegularExpression::escape(base)),
        QRegularExpression::CaseInsensitiveOption);
    int highest = 0;
    auto consider = [&](const QString& fileName) {
        const auto m = re.match(fileName);
        if (m.hasMatch())
            highest = std::max(highest, m.captured(1).toInt());
    };
    const QDir dir(takeFolder());
    for (const QString& f : dir.entryList(QDir::Files))
        consider(f);
    if (m_ctx.project) {
        for (const MediaItem& item : m_ctx.project->mediaPool()->items()) {
            consider(item.name);
            consider(QFileInfo(item.path).fileName());
        }
    }
    return highest + 1;
}

QString VoiceOverController::nextTakeFileName(quint64 trackId) const
{
    const QString base = takeBaseName(trackId);
    return QStringLiteral("%1 take %2.wav").arg(base).arg(nextTakeNumber(base));
}

void VoiceOverController::beginTake()
{
    const QString folder = takeFolder();
    if (!QDir().mkpath(folder)) {
        setState(State::Idle);
        refuse(tr("The folder for the take could not be created: %1").arg(folder));
        return;
    }
    m_writers.clear();
    QHash<QString, int> used; // two armed tracks may have the same name
    for (const quint64 trackId : armedTracks()) {
        Writer w;
        w.trackId = trackId;
        w.channel = channelFor(trackId);
        w.base = takeBaseName(trackId);
        w.number = std::max(nextTakeNumber(w.base), used.value(w.base) + 1);
        used.insert(w.base, w.number);
        w.path = QDir(folder).filePath(QStringLiteral("%1 take %2.wav").arg(w.base).arg(w.number));
        w.wav = std::make_unique<media::WavWriter>();
        const int channels = w.channel >= 0 ? 1 : std::max(1, m_input->channels());
        if (!w.wav->open(w.path, m_input->sampleRate(), channels, prefs::voiceOverBits())) {
            const QString why = w.wav->error();
            for (Writer& made : m_writers) {
                made.wav->close();
                QFile::remove(made.path);
            }
            m_writers.clear();
            setState(State::Idle);
            refuse(tr("The take could not be created: %1").arg(why));
            return;
        }
        m_writers.push_back(std::move(w));
    }
    m_startFrame = m_ctx.project->timeline()->playhead();
    m_finishing = false;
    m_beeps = 0;
    m_lastPlayhead = m_startFrame - 1;
    if (m_cue) {
        m_cueConnection = connect(m_ctx.project->timeline(), &Timeline::playheadChanged, this,
            [this] { followCue(m_ctx.project->timeline()->playhead()); });
    }
    m_syncSeconds.clear();
    m_lastBlock.start();
    if (QSettings().value(QLatin1String(prefs::kVoiceOverMute), false).toBool()) {
        m_muteBefore = MonitorControls::shared().mute();
        m_muteChanged = true;
        MonitorControls::shared().setMute(true);
    }
    setState(State::Recording);
    emit countInTick(0);
    if (m_ctx.playback) {
        m_rateConnection
            = connect(m_ctx.playback, &PlaybackEngine::rateChanged, this, [this](double rate) {
                  if (rate == 0.0 && m_state == State::Recording && !m_finishing)
                      stopRecording();
              });
        m_ctx.playback->play();
    }
}

bool VoiceOverController::recordCue(quint64 cueId)
{
    if (m_state != State::Idle) {
        refuse(tr("A recording is already under way."));
        return false;
    }
    std::optional<AdrCue> cue;
    for (const AdrCue& c : m_ctx.project->timeline()->data().adrCues) {
        if (c.id == cueId)
            cue = c;
    }
    if (!cue)
        return false;
    const double fps = m_ctx.project->timeline()->data().fps.toDouble();
    const int preRoll = std::clamp(
        QSettings().value(QStringLiteral("adr/preRollSeconds"), 4).toInt(), 0, 20);
    m_ctx.project->timeline()->setPlayhead(
        std::max<int64_t>(0, cue->in - std::llround(preRoll * fps)));
    m_cue = cue;
    if (QSettings().value(QStringLiteral("adr/beeps"), true).toBool())
        openBeeper(); // open before the first beep is due
    if (!startRecording()) {
        m_cue.reset();
        return false;
    }
    return true;
}

void VoiceOverController::followCue(int64_t playhead)
{
    if (!m_cue || m_state != State::Recording || m_finishing)
        return;
    const double fps = m_ctx.project->timeline()->data().fps.toDouble();
    if (QSettings().value(QStringLiteral("adr/beeps"), true).toBool()) {
        // Three beeps, one second apart, the last one a second before the cue.
        for (int second = 3; second >= 1; --second) {
            const int64_t at = m_cue->in - std::llround(second * fps);
            if (at >= m_startFrame && m_lastPlayhead < at && playhead >= at)
                playBeep();
        }
    }
    m_lastPlayhead = playhead;
    // Half a second more than the cue: the input delivers late. The clip ends at the cue.
    if (playhead >= m_cue->out + std::llround(fps / 2)) {
        // Queued: this is called from the playback engine's own tick.
        QMetaObject::invokeMethod(
            this,
            [this] {
                if (m_cue && m_state == State::Recording)
                    stopRecording();
            },
            Qt::QueuedConnection);
    }
}

void VoiceOverController::playBeep()
{
    ++m_beeps;
    openBeeper();
    if (!m_beeper)
        return;
    // 100 ms of 1 kHz, then silence up to the buffer's length: a sound server starts playing
    // only when the buffer is full.
    std::vector<float> tone(48000 * kBeepBufferMs / 1000, 0.0f);
    for (size_t i = 0; i < 4800; ++i)
        tone[i] = 0.3f * float(std::sin(2.0 * 3.14159265358979 * 1000.0 * double(i) / 48000.0));
    m_beeper->write(tone);
}

void VoiceOverController::openBeeper()
{
    if (!m_beeper && m_monitorFactory)
        m_beeper = m_monitorFactory(48000, 1, kBeepBufferMs);
}

void VoiceOverController::checkDevicePresent()
{
    // A sound server may move the stream of a microphone that was unplugged to another one
    // without a word: look for the device itself.
    if (m_openDevice.isEmpty() || (m_presentChecked.isValid() && m_presentChecked.elapsed() < 500))
        return;
    m_presentChecked.start();
    const QList<AudioInputDevice> devices = inputs();
    if (std::none_of(devices.begin(), devices.end(),
            [this](const AudioInputDevice& d) { return d.id == m_openDevice; }))
        onInputFailed(tr("The microphone was disconnected. What was recorded is kept."));
}

bool VoiceOverController::chooseTake(quint64 cueId, int index)
{
    Project* project = m_ctx.project;
    if (m_state != State::Idle)
        return false;
    const TimelineData& data = project->timeline()->data();
    const AdrCue* cue = nullptr;
    for (const AdrCue& c : data.adrCues) {
        if (c.id == cueId)
            cue = &c;
    }
    if (!cue || index < 0 || index >= int(cue->takes.size()))
        return false;
    const AdrTake take = cue->takes[size_t(index)];
    const MediaItem* item = project->mediaPool()->item(take.mediaId);
    std::optional<TrackRef> ref;
    for (size_t i = 0; i < data.audioTracks.size(); ++i) {
        if (data.audioTracks[i].id == take.trackId && !data.audioTracks[i].locked)
            ref = TrackRef {TrackType::Audio, int(i)};
    }
    if (!item || !ref) {
        refuse(tr("That take or its track is gone or locked."));
        return false;
    }
    const Rational fps = data.fps;
    ClipData clip;
    clip.kind = ClipKind::Media;
    clip.mediaId = take.mediaId;
    clip.name = item->name;
    clip.start = cue->in;
    clip.sourceInUs = take.sourceInUs;
    clip.sourceDurationUs = item->info.durationUs;
    clip.duration = std::clamp<int64_t>(usToFrames(item->info.durationUs - take.sourceInUs, fps), 1,
        std::max<int64_t>(1, cue->out - cue->in));
    project->beginEdit(tr("Choose Take"));
    TimelineData& edit = project->timeline()->mutableData();
    for (AdrCue& c : edit.adrCues) {
        if (c.id == cueId)
            c.chosen = index;
    }
    editops::overwriteClip(edit, *ref, clip);
    project->endEdit();
    return true;
}

bool VoiceOverController::cancelCountIn()
{
    if (m_state != State::CountIn)
        return false;
    stopRecording();
    return true;
}

void VoiceOverController::toggleRecording()
{
    if (m_state == State::Idle)
        startRecording();
    else
        stopRecording();
}

void VoiceOverController::stopRecording()
{
    if (m_state == State::Idle || m_finishing)
        return;
    if (m_state == State::CountIn) {
        m_countTimer.stop();
        m_countRemaining = 0;
        setState(State::Idle);
        emit countInTick(0);
        return;
    }
    m_finishing = true;
    QObject::disconnect(m_rateConnection);
    QObject::disconnect(m_cueConnection);
    if (m_ctx.playback && m_ctx.playback->isPlaying())
        m_ctx.playback->stop();
    restoreMute();
    finishTake();
    m_cue.reset();
    m_beeper.reset();
    m_finishing = false;
}

void VoiceOverController::abortTake(const QString& text)
{
    m_finishing = true;
    QObject::disconnect(m_rateConnection);
    if (m_ctx.playback && m_ctx.playback->isPlaying())
        m_ctx.playback->stop();
    restoreMute();
    for (Writer& w : m_writers) {
        w.wav->close();
        QFile::remove(w.path);
    }
    m_writers.clear();
    QObject::disconnect(m_cueConnection);
    m_cue.reset();
    m_beeper.reset();
    setState(State::Idle);
    m_finishing = false;
    refuse(text);
}

void VoiceOverController::finishTake()
{
    const int rate = m_input ? m_input->sampleRate() : 48000;
    const int inputChannels = m_input ? std::max(1, m_input->channels()) : 1;
    int64_t measuredUs = m_input ? m_input->latencyUs() : 0;
    if (!m_syncSeconds.empty()) {
        auto middle = m_syncSeconds.begin() + (m_syncSeconds.size() - 1) * 9 / 10;
        std::nth_element(m_syncSeconds.begin(), middle, m_syncSeconds.end());
        measuredUs = std::llround(*middle * 1e6);
    }
    const int64_t latencyUs = measuredUs + int64_t(prefs::voiceOverLatencyMs()) * 1000;
    std::vector<Take> takes;
    QString problem;
    for (Writer& w : m_writers) {
        Take take;
        take.path = w.path;
        take.number = w.number;
        take.trackName = w.base;
        take.trackId = w.trackId;
        take.startFrame = m_startFrame;
        take.sampleRate = rate;
        take.channels = w.channel >= 0 ? 1 : inputChannels;
        take.latencyUs = latencyUs;
        const bool closed = w.wav->close();
        take.sampleFrames = w.wav->framesWritten();
        if (!closed || take.sampleFrames < 1) {
            QFile::remove(w.path);
            problem = closed ? tr("Nothing was recorded: the microphone delivered no sound.")
                             : tr("The take could not be saved: %1").arg(w.wav->error());
            continue;
        }
        takes.push_back(take);
    }
    m_writers.clear();
    setState(State::Idle);
    if (takes.empty()) {
        refuse(problem);
        return;
    }

    // A single-file project keeps its media inside the file: copy the takes in first.
    if (m_ctx.mediaStore && m_ctx.mediaStore->storesMedia()) {
        for (Take& take : takes) {
            QStringList paths {take.path};
            if (!m_ctx.mediaStore->storeMedia(paths, QApplication::activeWindow())) {
                m_lastTake = take;
                refuse(tr("The take was recorded but not added to the project. It is saved as %1")
                           .arg(QDir::toNativeSeparators(take.path)));
                return;
            }
            if (paths.first() != take.path)
                QFile::remove(take.path);
            take.path = paths.first();
        }
    }

    Project* project = m_ctx.project;
    MediaPool* pool = project->mediaPool();
    project->beginEdit(tr("Voice Over"));
    QString binId;
    for (const Bin& b : pool->bins()) {
        if (b.name == QLatin1String(kBinName) && b.parentId.isEmpty()) {
            binId = b.id;
            break;
        }
    }
    if (binId.isEmpty())
        binId = pool->addBin(QString::fromLatin1(kBinName));
    bool placedAll = true;
    for (Take& take : takes) {
        const ImportResult imported = project->importMedia({take.path}, binId);
        if (imported.importedIds.isEmpty()) {
            project->cancelEdit();
            m_lastTake = take;
            refuse(tr("The take could not be added to the media pool: %1")
                       .arg(imported.warnings.join(QLatin1Char(' '))));
            return;
        }
        take.mediaId = imported.importedIds.first();
        placeTake(take);
        placedAll = placedAll && take.clipId;
    }
    project->endEdit();
    m_lastTakes = takes;
    m_lastTake = takes.front();
    if (!placedAll)
        emit message(
            tr("The take was added to the media pool; its track is gone or locked."), true);
    else
        m_lastMessage.clear();
    for (const Take& take : takes)
        emit takeFinished(take);
}

void VoiceOverController::placeTake(Take& take)
{
    Project* project = m_ctx.project;
    const MediaItem* item = project->mediaPool()->item(take.mediaId);
    const TimelineData& data = project->timeline()->data();
    std::optional<TrackRef> ref;
    for (size_t i = 0; i < data.audioTracks.size(); ++i) {
        if (data.audioTracks[i].id == take.trackId)
            ref = TrackRef {TrackType::Audio, int(i)};
    }
    if (!item || !ref || data.track(*ref)->locked
        || project->activeTimelineUid() != m_armedTimeline)
        return;
    const Rational fps = data.fps;
    const int64_t mediaUs = item->info.durationUs > 0
        ? item->info.durationUs
        : take.sampleFrames * 1000000 / take.sampleRate;
    // The sound reaches the file `latency` after it happened: skip that much at the head
    // so the voice sits where it was spoken against the picture (sub-frame exact).
    // An ADR take starts at its cue; what was recorded in the pre-roll stays in the file.
    const int64_t origin = m_cue ? m_cue->in : take.startFrame;
    int64_t skipUs
        = std::clamp<int64_t>(take.latencyUs + framesToUs(origin - take.startFrame, fps),
            -60'000'000, std::max<int64_t>(0, mediaUs - 1));
    // A negative delay (a negative manual offset): the take starts later on the timeline.
    int64_t lateFrames = 0;
    if (skipUs < 0) {
        lateFrames = usToFramesCeil(-skipUs, fps);
        skipUs += framesToUs(lateFrames, fps);
    }
    ClipData clip;
    clip.kind = ClipKind::Media;
    clip.mediaId = take.mediaId;
    clip.name = QFileInfo(take.path).completeBaseName();
    clip.start = origin + lateFrames;
    clip.sourceInUs = skipUs;
    clip.sourceDurationUs = item->info.durationUs;
    clip.duration = std::max<int64_t>(1, usToFrames(mediaUs - skipUs, fps));
    if (m_cue)
        clip.duration = std::clamp<int64_t>(m_cue->out - clip.start, 1, clip.duration);
    TimelineData& edit = project->timeline()->mutableData();
    take.clipId = editops::overwriteClip(edit, *ref, clip);
    take.clipStart = clip.start;
    take.clipDuration = clip.duration;
    take.sourceInUs = skipUs;
    if (m_cue) {
        for (AdrCue& c : edit.adrCues) {
            if (c.id == m_cue->id) {
                c.takes.push_back({take.mediaId, take.trackId, skipUs});
                c.chosen = int(c.takes.size()) - 1;
            }
        }
    }
}

} // namespace kk
