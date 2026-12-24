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
        if (m_writer) {
            m_writer->close();
            QFile::remove(m_takePath);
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
    if (trackId == m_armedTrack && m_input)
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

bool VoiceOverController::toggleArm(quint64 trackId)
{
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
    if (!track || track->locked)
        disarm();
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
    m_decayTimer.start();
}

void VoiceOverController::closeInput()
{
    m_decayTimer.stop();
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
}

void VoiceOverController::onSamples(const std::vector<float>& block)
{
    if (block.empty())
        return;
    float peak = 0.0f;
    for (const float s : block)
        peak = std::max(peak, std::fabs(s));
    m_blockPeak = std::max(m_blockPeak, peak);
    m_peak = std::max(m_peak, peak);
    if (peak >= 0.99f)
        m_clipTimer.start();
    if (m_state == State::Recording && m_writer && m_input) {
        const int channels = std::max(1, m_input->channels());
        const int64_t frames = int64_t(block.size()) / channels;
        if (!m_writer->write(block.data(), frames)) {
            abortTake(tr("The recording could not be written: %1").arg(m_writer->error()));
            return;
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
    // their difference. Several blocks, the median of them (blocks arrive with jitter).
    if (!m_heard || m_syncSeconds.size() >= 64 || !m_writer || !m_input)
        return;
    const auto heard = m_heard();
    if (!heard || *heard < 0.05)
        return;
    m_syncSeconds.push_back(double(m_writer->framesWritten()) / m_input->sampleRate()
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
    m_countRemaining = prefs::voiceOverCountInSeconds();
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
    const QString base = takeBaseName(m_armedTrack);
    m_takeNumber = nextTakeNumber(base);
    const QString folder = takeFolder();
    if (!QDir().mkpath(folder)) {
        setState(State::Idle);
        refuse(tr("The folder for the take could not be created: %1").arg(folder));
        return;
    }
    m_takePath
        = QDir(folder).filePath(QStringLiteral("%1 take %2.wav").arg(base).arg(m_takeNumber));
    m_writer = std::make_unique<media::WavWriter>();
    if (!m_writer->open(m_takePath, m_input->sampleRate(), std::max(1, m_input->channels()),
            prefs::voiceOverBits())) {
        const QString why = m_writer->error();
        m_writer.reset();
        setState(State::Idle);
        refuse(tr("The take could not be created: %1").arg(why));
        return;
    }
    m_startFrame = m_ctx.project->timeline()->playhead();
    m_finishing = false;
    m_syncSeconds.clear();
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
    if (m_ctx.playback && m_ctx.playback->isPlaying())
        m_ctx.playback->stop();
    restoreMute();
    finishTake();
    m_finishing = false;
}

void VoiceOverController::abortTake(const QString& text)
{
    m_finishing = true;
    QObject::disconnect(m_rateConnection);
    if (m_ctx.playback && m_ctx.playback->isPlaying())
        m_ctx.playback->stop();
    if (m_writer) {
        m_writer->close();
        m_writer.reset();
    }
    restoreMute();
    QFile::remove(m_takePath);
    setState(State::Idle);
    m_finishing = false;
    refuse(text);
}

void VoiceOverController::finishTake()
{
    const int rate = m_input ? m_input->sampleRate() : 48000;
    const int channels = m_input ? std::max(1, m_input->channels()) : 1;
    int64_t measuredUs = m_input ? m_input->latencyUs() : 0;
    if (!m_syncSeconds.empty()) {
        auto middle = m_syncSeconds.begin() + m_syncSeconds.size() / 2;
        std::nth_element(m_syncSeconds.begin(), middle, m_syncSeconds.end());
        measuredUs = std::llround(*middle * 1e6);
    }
    const int64_t latencyUs = measuredUs + int64_t(prefs::voiceOverLatencyMs()) * 1000;
    const bool closed = m_writer && m_writer->close();
    const int64_t sampleFrames = m_writer ? m_writer->framesWritten() : 0;
    const QString writeError = m_writer ? m_writer->error() : QString();
    m_writer.reset();
    setState(State::Idle);

    if (!closed || sampleFrames < 1) {
        QFile::remove(m_takePath);
        const QString text = closed ? tr("Nothing was recorded: the microphone delivered no sound.")
                                    : tr("The take could not be saved: %1").arg(writeError);
        refuse(text);
        return;
    }

    Take take;
    take.path = m_takePath;
    take.number = m_takeNumber;
    take.startFrame = m_startFrame;
    take.sampleFrames = sampleFrames;
    take.sampleRate = rate;
    take.channels = channels;
    take.latencyUs = latencyUs;
    take.trackName = takeBaseName(m_armedTrack);

    // A single-file project keeps its media inside the file: copy the take in first.
    QStringList paths {m_takePath};
    if (m_ctx.mediaStore && m_ctx.mediaStore->storesMedia()) {
        if (!m_ctx.mediaStore->storeMedia(paths, QApplication::activeWindow())) {
            m_lastTake = take;
            refuse(tr("The take was recorded but not added to the project. It is saved as %1")
                       .arg(QDir::toNativeSeparators(m_takePath)));
            return;
        }
        take.path = paths.first();
        if (take.path != m_takePath)
            QFile::remove(m_takePath);
    }

    Project* project = m_ctx.project;
    MediaPool* pool = project->mediaPool();
    const auto ref = armedRef();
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
    const ImportResult imported = project->importMedia({take.path}, binId);
    if (imported.importedIds.isEmpty()) {
        project->cancelEdit();
        m_lastTake = take;
        refuse(tr("The take could not be added to the media pool: %1")
                   .arg(imported.warnings.join(QLatin1Char(' '))));
        return;
    }
    take.mediaId = imported.importedIds.first();
    const MediaItem* item = pool->item(take.mediaId);
    const TimelineData& data = project->timeline()->data();
    if (item && ref && data.track(*ref) && !data.track(*ref)->locked) {
        const Rational fps = data.fps;
        const int64_t mediaUs
            = item->info.durationUs > 0 ? item->info.durationUs : sampleFrames * 1000000 / rate;
        // The sound reaches the file `latency` after it happened: skip that much at the head
        // so the voice sits where it was spoken against the picture (sub-frame exact).
        int64_t skipUs = std::clamp<int64_t>(latencyUs, -60'000'000, std::max<int64_t>(0, mediaUs - 1));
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
        clip.start = take.startFrame + lateFrames;
        clip.sourceInUs = skipUs;
        clip.sourceDurationUs = item->info.durationUs;
        clip.duration = std::max<int64_t>(1, usToFrames(mediaUs - skipUs, fps));
        TimelineData& edit = project->timeline()->mutableData();
        take.clipId = editops::overwriteClip(edit, *ref, clip);
        take.clipStart = clip.start;
        take.clipDuration = clip.duration;
        take.sourceInUs = skipUs;
    }
    project->endEdit();
    m_lastTake = take;
    if (!take.clipId)
        emit message(
            tr("The take was added to the media pool; its track is gone or locked."), true);
    else
        m_lastMessage.clear();
    emit takeFinished(take);
}

} // namespace kk
