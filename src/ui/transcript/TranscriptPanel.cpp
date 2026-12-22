// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/transcript/TranscriptPanel.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "matting/ModelCatalog.h"
#include "playback/PlaybackEngine.h"
#include "playback/SourcePlayer.h"
#include "transcribe/ApplySubtitles.h"
#include "transcribe/TranscriptionQueue.h"
#include "transcribe/WhisperModels.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/PanelInfo.h"
#include "ui/dialogs/AiModelDialog.h"
#include "ui/transcript/FillerDialog.h"
#include "ui/transcript/TranscriptView.h"
#include "ui/viewer/ViewerPanel.h"

#include <QAction>
#include <QClipboard>
#include <QComboBox>
#include <QGuiApplication>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace kk {

using textedit::Token;

namespace {
constexpr char kModelKey[] = "transcript/model";
constexpr char kLanguageKey[] = "transcript/language";
constexpr char kPauseKey[] = "transcript/pauseSeconds";

double pauseSeconds()
{
    return std::clamp(QSettings().value(QLatin1String(kPauseKey), 1.0).toDouble(), 0.2, 60.0);
}
} // namespace

TranscriptPanel::TranscriptPanel(AppContext& ctx, QWidget* parent)
    : PanelFrame(tr("Transcript"), parent)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("TranscriptPanel"));
    setPanelInfo(this, tr("Transcript"),
        tr("The words spoken on the timeline or in the source clip; deleting, moving and copying "
           "words edits the video."));
    setPanelKey(QStringLiteral("transcript"));
    m_queue = new TranscriptionQueue(ctx.project, this);

    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    const auto compact = [](QComboBox* box) {
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(6);
    };
    // Three short rows: the panel starts in a column about 240 px wide.
    auto* options = new QGridLayout;
    options->setSpacing(4);
    options->setColumnStretch(0, 1);
    options->setColumnStretch(1, 1);
    m_mode = new QComboBox;
    m_mode->setObjectName(QStringLiteral("TranscriptMode"));
    m_mode->addItem(tr("Timeline"), int(Mode::Timeline));
    m_mode->addItem(tr("Source Clip"), int(Mode::Source));
    m_mode->setToolTip(tr("Show the text of the timeline, or of the clip in the source viewer."));
    m_language = new QComboBox;
    m_language->setObjectName(QStringLiteral("TranscriptLanguage"));
    m_language->setToolTip(tr("The language that is spoken. Auto-detect listens to the start "
                              "and picks it; naming the language is more reliable."));
    for (const auto& l : transcribe::whisperLanguages())
        m_language->addItem(l.name, l.code);
    m_model = new QComboBox;
    m_model->setObjectName(QStringLiteral("TranscriptModel"));
    m_model->setToolTip(tr("Larger speech models are more accurate and slower."));
    for (const auto& m : transcribe::whisperModels())
        m_model->addItem(m.name.section(QStringLiteral(": "), -1), m.id); // "Base", "Small"
    const QSettings settings;
    m_language->setCurrentIndex(std::max(
        0, m_language->findData(settings.value(QLatin1String(kLanguageKey)).toString())));
    const int model = m_model->findData(settings
            .value(QLatin1String(kModelKey), transcribe::defaultWhisperModel().id)
            .toString());
    m_model->setCurrentIndex(std::max(0, model));
    for (QComboBox* box : {m_mode, m_language, m_model}) {
        compact(box);
    }
    options->addWidget(m_mode, 0, 0);
    options->addWidget(m_language, 1, 0);
    options->addWidget(m_model, 1, 1);
    layout->addLayout(options);

    auto* commands = new QHBoxLayout;
    const auto button = [commands, options](const QString& text, const char* name, const QString& tip) {
        auto* b = new QPushButton(text);
        b->setObjectName(QLatin1String(name));
        b->setToolTip(tip);
        b->setAutoDefault(false);
        b->setMinimumWidth(40);
        if (qstrcmp(name, "TranscriptTranscribe") == 0)
            options->addWidget(b, 0, 1);
        else
            commands->addWidget(b, 1);
        return b;
    };
    m_transcribe = button(tr("Transcribe"), "TranscriptTranscribe",
        tr("Write down the speech of every clip shown that has no transcript yet."));
    m_fillers = button(tr("Fillers…"), "TranscriptFillers",
        tr("Find filler words such as um and uh and cut them out."));
    m_pauses = button(tr("Pauses…"), "TranscriptPauses",
        tr("Shorten every pause longer than a time you choose."));
    m_subtitles = button(tr("Subtitles"), "TranscriptSubtitles",
        tr("Create a subtitle track from the text shown."));
    layout->addLayout(commands);

    m_findRow = new QWidget;
    auto* findLayout = new QHBoxLayout(m_findRow);
    findLayout->setContentsMargins(0, 0, 0, 0);
    m_find = new QLineEdit;
    m_find->setObjectName(QStringLiteral("TranscriptFind"));
    m_find->setPlaceholderText(tr("Find words"));
    m_find->setClearButtonEnabled(true);
    m_findCount = new QLabel;
    findLayout->addWidget(m_find, 1);
    findLayout->addWidget(m_findCount);
    m_findRow->hide();
    layout->addWidget(m_findRow);
    setSearchField(m_find);

    m_view = new TranscriptView;
    layout->addWidget(m_view, 1);

    m_queueRow = new QWidget;
    auto* queueLayout = new QHBoxLayout(m_queueRow);
    queueLayout->setContentsMargins(0, 0, 0, 0);
    m_queueLabel = new QLabel;
    m_queueLabel->setMinimumWidth(1);
    m_progress = new QProgressBar;
    m_progress->setRange(0, 1000);
    auto* cancel = new QPushButton(tr("Cancel"));
    cancel->setObjectName(QStringLiteral("TranscriptCancel"));
    cancel->setAutoDefault(false);
    queueLayout->addWidget(m_queueLabel, 1);
    queueLayout->addWidget(m_progress, 1);
    queueLayout->addWidget(cancel);
    m_queueRow->hide();
    layout->addWidget(m_queueRow);
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("TranscriptStatus"));
    m_status->setWordWrap(true);
    m_status->hide();
    layout->addWidget(m_status);
    setContentWidget(body);

    m_rebuildTimer = new QTimer(this);
    m_rebuildTimer->setSingleShot(true);
    m_rebuildTimer->setInterval(0);
    connect(m_rebuildTimer, &QTimer::timeout, this, &TranscriptPanel::rebuildNow);

    connect(cancel, &QPushButton::clicked, m_queue, &TranscriptionQueue::cancel);
    connect(m_queue, &TranscriptionQueue::changed, this, &TranscriptPanel::updateQueue);
    connect(m_queue, &TranscriptionQueue::failed, this,
        [this](const QString& name, const QString& error) {
            m_status->setText(tr("Could not transcribe %1: %2").arg(name, error));
            m_status->show();
        });
    connect(m_mode, &QComboBox::currentIndexChanged, this, [this] {
        rebuildNow();
        updateCurrent();
    });
    connect(m_language, &QComboBox::currentIndexChanged, this, [this] {
        QSettings().setValue(QLatin1String(kLanguageKey), m_language->currentData());
    });
    connect(m_model, &QComboBox::currentIndexChanged, this, [this] {
        QSettings().setValue(QLatin1String(kModelKey), m_model->currentData());
    });
    connect(m_transcribe, &QPushButton::clicked, this, [this] {
        // One call per audio stream: the model is asked for once, and the text may be rebuilt
        // while that question is open.
        QMap<int, QStringList> missing;
        for (const Token& t : m_view->tokens())
            if (t.kind == Token::Kind::Missing)
                missing[t.stream].append(t.mediaId);
        for (auto it = missing.cbegin(); it != missing.cend(); ++it)
            transcribe(it.value(), it.key());
        if (m_view->tokens().isEmpty() && mode() == Mode::Source && m_source)
            transcribe({m_source->sourceMedia()});
    });
    connect(m_fillers, &QPushButton::clicked, this, &TranscriptPanel::removeFillersWithDialog);
    connect(m_pauses, &QPushButton::clicked, this, &TranscriptPanel::removePausesWithDialog);
    connect(m_subtitles, &QPushButton::clicked, this, [this] { createSubtitles(); });
    connect(m_find, &QLineEdit::textChanged, this, [this] { find(0); });
    connect(m_find, &QLineEdit::returnPressed, this, [this] {
        find(QGuiApplication::keyboardModifiers() & Qt::ShiftModifier ? -1 : 1);
    });
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), m_findRow);
    escape->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escape, &QShortcut::activated, this, [this] {
        m_find->clear();
        m_findRow->hide();
        m_view->setFocus();
    });
    connect(m_view, &TranscriptView::tokenActivated, this, &TranscriptPanel::activateToken);
    connect(m_view, &TranscriptView::selectionChanged, this, &TranscriptPanel::selectionChanged);
    connect(m_view, &TranscriptView::deleteRequested, this, &TranscriptPanel::deleteSelection);
    connect(m_view, &TranscriptView::cutRequested, this, &TranscriptPanel::cutSelection);
    connect(m_view, &TranscriptView::copyRequested, this, &TranscriptPanel::copySelection);
    connect(m_view, &TranscriptView::pasteRequested, this, &TranscriptPanel::paste);
    connect(m_view, &TranscriptView::findRequested, this, &TranscriptPanel::showFind);
    connect(m_view, &TranscriptView::wordCorrected, this, &TranscriptPanel::correctWord);
    connect(m_view, &TranscriptView::transcribeRequested, this, [this](int i) {
        const Token t = m_view->tokens().value(i);
        transcribe({t.mediaId}, t.stream);
    });

    Project* project = ctx.project;
    connect(project->timeline(), &Timeline::changed, this, &TranscriptPanel::scheduleRebuild);
    connect(project->timeline(), &Timeline::playheadChanged, this, &TranscriptPanel::updateCurrent);
    connect(project->mediaPool(), &MediaPool::changed, this, &TranscriptPanel::scheduleRebuild);
    connect(project, &Project::projectReset, this, [this] {
        m_clipboard = {};
        m_status->hide();
        scheduleRebuild();
    });
    if (ctx.actions && ctx.actions->contains(QStringLiteral("mediapool.transcribe"))) {
        QAction* action = ctx.actions->action(QStringLiteral("mediapool.transcribe"));
        connect(action, &QAction::triggered, this, [this, action] {
            const QStringList ids = action->data().toStringList();
            if (ids.isEmpty())
                return;
            emit showRequested();
            transcribe(ids);
        });
    }
}

void TranscriptPanel::setSourceViewer(ViewerPanel* viewer)
{
    m_source = viewer;
    if (!viewer)
        return;
    connect(viewer, &ViewerPanel::sourceMediaChanged, this, [this] {
        if (mode() == Mode::Source)
            scheduleRebuild();
    });
    if (SourcePlayer* player = viewer->sourcePlayer())
        connect(player->engine(), &PlaybackEngine::positionChanged, this,
            &TranscriptPanel::updateCurrent);
}

TranscriptPanel::Mode TranscriptPanel::mode() const
{
    return Mode(m_mode->currentData().toInt());
}

void TranscriptPanel::setMode(Mode mode)
{
    m_mode->setCurrentIndex(m_mode->findData(int(mode)));
}

QString TranscriptPanel::statusText() const
{
    return m_status->isHidden() ? QString() : m_status->text();
}

TimelineData TranscriptPanel::shownData() const
{
    if (mode() == Mode::Timeline)
        return m_ctx.project->timeline()->data();
    // Source: the whole clip as the only clip of a scratch timeline at its own frame rate.
    const MediaItem* item = m_source
        ? m_ctx.project->mediaPool()->item(m_source->sourceMedia())
        : nullptr;
    const Rational fps = m_source && m_source->sourcePlayer() && item
        ? m_source->sourcePlayer()->fps()
        : SourcePlayer::kFallbackFps;
    TimelineData data = makeDefaultTimeline(QStringLiteral("source"), fps);
    if (item && item->info.durationUs > 0) {
        ClipData clip;
        clip.id = 1;
        clip.kind = ClipKind::Media;
        clip.mediaId = item->id;
        clip.name = item->name;
        clip.duration = std::max<int64_t>(1,
            int64_t(std::ceil(double(item->info.durationUs) * fps.num / (1e6 * fps.den) - 1e-6)));
        clip.sourceDurationUs = item->info.durationUs;
        data.audioTracks.front().clips = {clip};
    }
    return data;
}

void TranscriptPanel::scheduleRebuild()
{
    m_dirty = true;
    if (isVisible())
        m_rebuildTimer->start();
}

void TranscriptPanel::showEvent(QShowEvent* event)
{
    PanelFrame::showEvent(event);
    if (m_dirty)
        rebuildNow();
    updateCurrent();
}

void TranscriptPanel::rebuildNow()
{
    m_rebuildTimer->stop();
    m_dirty = false;
    const TimelineData data = shownData();
    MediaPool* pool = m_ctx.project->mediaPool();
    QVector<Token> tokens = textedit::timelineTokens(
        data, [pool](const QString& id) { return pool->item(id); }, {pauseSeconds()});

    // The selection stays on its words when they are still there.
    const auto [a, b] = m_view->selection();
    const Token first = m_view->tokens().value(a);
    const Token last = m_view->tokens().value(b);
    m_fps = data.fps;
    m_view->setTokens(std::move(tokens), data.fps);
    if (a >= 0) {
        const auto indexOf = [this](const Token& t) {
            const QVector<Token>& list = m_view->tokens();
            for (int i = 0; i < list.size(); ++i)
                if (list[i].clipId == t.clipId && list[i].wordIndex == t.wordIndex
                    && list[i].kind == t.kind)
                    return i;
            return -1;
        };
        const int x = indexOf(first);
        const int y = indexOf(last);
        if (x >= 0 && y >= 0 && y - x == b - a)
            m_view->select(x, y);
    }
    updateButtons();
    updateCurrent();
}

void TranscriptPanel::updateButtons()
{
    bool words = false;
    bool missing = false;
    for (const Token& t : m_view->tokens()) {
        words |= t.kind == Token::Kind::Word;
        missing |= t.kind == Token::Kind::Missing;
    }
    m_transcribe->setEnabled(missing);
    m_fillers->setEnabled(words && mode() == Mode::Timeline);
    m_pauses->setEnabled(words && mode() == Mode::Timeline);
    m_subtitles->setEnabled(words && mode() == Mode::Timeline);
}

void TranscriptPanel::updateCurrent()
{
    if (!isVisible())
        return;
    int64_t frame = m_ctx.project->timeline()->playhead();
    bool playing = m_ctx.playback && m_ctx.playback->isPlaying();
    if (mode() == Mode::Source) {
        SourcePlayer* player = m_source ? m_source->sourcePlayer() : nullptr;
        frame = player ? player->engine()->position() : -1;
        playing = player && player->engine()->isPlaying();
    }
    // Follow while playing; a playhead moved by hand also scrolls, unless the text has focus.
    m_view->setCurrentFrame(frame, playing || !m_view->hasFocus());
}

void TranscriptPanel::activateToken(int index)
{
    if (index < 0 || index >= m_view->tokens().size())
        return;
    const auto frame = int64_t(std::ceil(m_view->tokens()[index].start - 1e-6));
    if (mode() == Mode::Timeline)
        m_ctx.project->timeline()->setPlayhead(frame);
    else if (m_source && m_source->sourcePlayer())
        m_source->sourcePlayer()->engine()->seek(frame);
}

void TranscriptPanel::selectionChanged()
{
    if (mode() != Mode::Source || !m_source || !m_source->sourcePlayer())
        return;
    const auto [a, b] = m_view->selection();
    if (a < 0)
        return;
    // In and Out around the selected words, with a little of the silence beside them.
    const QVector<Token>& tokens = m_view->tokens();
    const double margin = textedit::kCutMarginSeconds * m_fps.toDouble();
    const double before = a > 0 ? std::max(0.0, tokens[a].start - tokens[a - 1].end) : margin;
    const double after = b + 1 < tokens.size()
        ? std::max(0.0, tokens[b + 1].start - tokens[b].end)
        : margin;
    const auto in = int64_t(std::floor(tokens[a].start - std::min(margin, before / 2) + 1e-6));
    const auto out = int64_t(std::ceil(tokens[b].end + std::min(margin, after / 2) - 1e-6));
    m_source->sourcePlayer()->setMarks(std::max<int64_t>(0, in), std::max(out, in + 1));
}

bool TranscriptPanel::runCut(const QString& label,
    const std::function<bool(TimelineData&)>& cut, int64_t playhead)
{
    Project* project = m_ctx.project;
    const bool nested = project->isEditing();
    project->beginEdit(label);
    const bool changed = cut(project->timeline()->mutableData());
    if (changed || nested)
        project->endEdit();
    else
        project->cancelEdit();
    m_status->setVisible(!changed);
    if (!changed)
        m_status->setText(tr("Nothing was changed: a track of these words is locked."));
    else
        project->timeline()->setPlayhead(playhead);
    rebuildNow();
    return changed;
}

void TranscriptPanel::deleteSelection()
{
    if (mode() != Mode::Timeline)
        return;
    if (m_dirty)
        rebuildNow();
    const auto [a, b] = m_view->selection();
    if (a < 0)
        return;
    const QVector<Token> tokens = m_view->tokens();
    const TimelineData& data = m_ctx.project->timeline()->data();
    const textedit::Range range = textedit::cutRange(data, tokens, a, b);
    runCut(
        tr("Delete Words"),
        [&](TimelineData& d) { return textedit::removeRanges(d, tokens, {range}) > 0; }, range.in);
}

void TranscriptPanel::copySelection()
{
    const auto [a, b] = m_view->selection();
    if (a < 0)
        return;
    QGuiApplication::clipboard()->setText(m_view->selectedText());
    if (mode() != Mode::Timeline)
        return;
    const TimelineData& data = m_ctx.project->timeline()->data();
    m_clipboard = textedit::copyTokens(
        data, m_view->tokens(), textedit::cutRange(data, m_view->tokens(), a, b));
}

void TranscriptPanel::cutSelection()
{
    if (mode() != Mode::Timeline)
        return;
    if (m_dirty)
        rebuildNow();
    const auto [a, b] = m_view->selection();
    if (a < 0)
        return;
    const QVector<Token> tokens = m_view->tokens();
    const TimelineData& data = m_ctx.project->timeline()->data();
    const textedit::Range range = textedit::cutRange(data, tokens, a, b);
    const editops::Clipboard board = textedit::copyTokens(data, tokens, range);
    const QString text = m_view->selectedText();
    if (runCut(
            tr("Cut Words"),
            [&](TimelineData& d) { return textedit::removeRanges(d, tokens, {range}) > 0; },
            range.in)) {
        m_clipboard = board;
        QGuiApplication::clipboard()->setText(text);
    }
}

void TranscriptPanel::paste()
{
    if (mode() != Mode::Timeline || m_clipboard.isEmpty())
        return;
    if (m_dirty)
        rebuildNow();
    const QVector<Token> tokens = m_view->tokens();
    const TimelineData& data = m_ctx.project->timeline()->data();
    // Before the selected word, else after the last word.
    const int at = m_view->selection().first;
    int64_t frame = data.duration();
    if (at >= 0) {
        frame = textedit::cutRange(data, tokens, at, at).in;
    } else {
        for (int i = int(tokens.size()) - 1; i >= 0; --i) {
            if (tokens[i].kind == Token::Kind::Word) {
                frame = textedit::cutRange(data, tokens, i, i).out;
                break;
            }
        }
    }
    const editops::Clipboard board = m_clipboard;
    m_view->clearSelection();
    runCut(
        tr("Paste Words"),
        [&](TimelineData& d) {
            return !editops::pasteClips(d, board, frame, board.baseVideoTrack, board.baseAudioTrack,
                true)
                        .isEmpty();
        },
        frame);
}

int TranscriptPanel::removeRuns(const QVector<std::pair<int, int>>& runs)
{
    if (mode() != Mode::Timeline || runs.isEmpty())
        return 0;
    const QVector<Token> tokens = m_view->tokens();
    const TimelineData& data = m_ctx.project->timeline()->data();
    QVector<textedit::Range> ranges;
    for (const auto& [first, last] : runs)
        ranges.append(textedit::cutRange(data, tokens, first, last));
    int cuts = 0;
    runCut(
        tr("Remove Fillers"),
        [&](TimelineData& d) { return (cuts = textedit::removeRanges(d, tokens, ranges)) > 0; },
        m_ctx.project->timeline()->playhead());
    return cuts;
}

int TranscriptPanel::removePauses(double seconds)
{
    if (mode() != Mode::Timeline)
        return 0;
    if (m_dirty)
        rebuildNow();
    const QVector<Token> tokens = m_view->tokens();
    const QVector<textedit::Range> ranges
        = textedit::pauseRanges(m_ctx.project->timeline()->data(), tokens, seconds);
    if (ranges.isEmpty()) {
        m_status->setText(tr("There are no pauses that long."));
        m_status->show();
        return 0;
    }
    int cuts = 0;
    runCut(
        tr("Remove Pauses"),
        [&](TimelineData& d) { return (cuts = textedit::removeRanges(d, tokens, ranges)) > 0; },
        m_ctx.project->timeline()->playhead());
    return cuts;
}

QString TranscriptPanel::shownLanguage() const
{
    for (const Token& t : m_view->tokens()) {
        if (t.kind != Token::Kind::Word)
            continue;
        const MediaItem* item = m_ctx.project->mediaPool()->item(t.mediaId);
        const MediaTranscript* tr = item ? item->transcript(t.stream) : nullptr;
        if (tr && !tr->language.isEmpty())
            return tr->language;
    }
    return m_language->currentData().toString();
}

void TranscriptPanel::removeFillersWithDialog()
{
    const QVector<Token> listed = m_view->tokens();
    FillerDialog dialog(listed, m_fps, shownLanguage(), window());
    if (dialog.exec() != QDialog::Accepted)
        return;
    // The list points into the text as it was: something (a finished transcription) may have
    // changed it meanwhile.
    const bool same = std::equal(listed.cbegin(), listed.cend(), m_view->tokens().cbegin(),
        m_view->tokens().cend(), [](const Token& a, const Token& b) {
            return a.clipId == b.clipId && a.wordIndex == b.wordIndex && a.start == b.start;
        });
    if (same) {
        removeRuns(dialog.chosenRuns());
    } else {
        m_status->setText(tr("The text changed while the list was open. Open Fillers again."));
        m_status->show();
    }
}

void TranscriptPanel::removePausesWithDialog()
{
    bool ok = false;
    const double seconds = QInputDialog::getDouble(window(), tr("Remove Pauses"),
        tr("Remove pauses longer than (seconds):"), pauseSeconds(), 0.2, 60.0, 1, &ok);
    if (!ok)
        return;
    QSettings().setValue(QLatin1String(kPauseKey), seconds);
    rebuildNow();
    removePauses(seconds);
}

quint64 TranscriptPanel::createSubtitles()
{
    if (mode() != Mode::Timeline)
        return 0;
    if (m_dirty)
        rebuildNow();
    const double frameUs = 1e6 / m_fps.toDouble();
    transcribe::Transcript transcript;
    transcript.language = shownLanguage();
    bool fresh = true;
    for (const Token& t : m_view->tokens()) {
        if (t.kind != Token::Kind::Word) {
            fresh = true;
            continue;
        }
        const auto start = int64_t(std::llround(t.start * frameUs));
        const auto end = int64_t(std::llround(t.end * frameUs));
        if (fresh || t.paragraph)
            transcript.segments.append({start, end, t.text, {}});
        else
            transcript.segments.last().text += QLatin1Char(' ') + t.text;
        transcript.segments.last().endUs = end;
        transcript.segments.last().words.append({t.text, start, end});
        fresh = false;
    }
    return transcribe::addSubtitleTrackFromTranscript(
        m_ctx.project, transcript, {}, 0, tr("Create Subtitles from Transcript"));
}

void TranscriptPanel::correctWord(int token, const QString& text)
{
    const Token t = m_view->tokens().value(token);
    const QString word = text.simplified();
    MediaPool* pool = m_ctx.project->mediaPool();
    const MediaItem* item = pool->item(t.mediaId);
    const MediaTranscript* stored = item ? item->transcript(t.stream) : nullptr;
    if (!stored || t.kind != Token::Kind::Word || t.wordIndex < 0
        || t.wordIndex >= stored->words.size() || word.isEmpty())
        return;
    MediaTranscript changed = *stored;
    changed.words[t.wordIndex].text = word;
    m_ctx.project->beginEdit(tr("Correct Word"));
    m_ctx.project->markEditKeepsPlaying();
    pool->setTranscript(t.mediaId, changed);
    m_ctx.project->endEdit();
    rebuildNow();
}

void TranscriptPanel::transcribe(const QStringList& mediaIds, int stream)
{
    m_status->hide();
    transcribe::BackendOptions options;
    options.language = m_language->currentData().toString();
    if (!m_queue->hasBackendFactory()) {
        const auto* model = transcribe::whisperModelById(m_model->currentData().toString());
        if (!transcribe::whisperAvailable() || !model) {
            m_status->setText(transcribe::whisperUnavailableReason());
            m_status->show();
            return;
        }
        const matting::ModelInfo& vad = transcribe::whisperVadModel();
        if ((!matting::isInstalled(*model) || !matting::isInstalled(vad))
            && !ModelDownloadDialog::run(window(), *model, &vad)) {
            m_status->setText(tr("The speech model is needed and was not downloaded."));
            m_status->show();
            return;
        }
        options.modelPath = matting::modelPath(*model);
        options.vadModelPath = matting::modelPath(vad);
    }
    for (const QString& id : mediaIds)
        m_queue->enqueue(id, stream, options);
}

void TranscriptPanel::updateQueue()
{
    m_queueRow->setVisible(m_queue->busy());
    if (!m_queue->busy())
        return;
    const int waiting = m_queue->pending() - 1;
    m_queueLabel->setText(waiting > 0
            ? tr("%1 (%2 more waiting)").arg(m_queue->currentName()).arg(waiting)
            : m_queue->currentName());
    m_progress->setValue(int(m_queue->progress() * 1000));
}

void TranscriptPanel::showFind()
{
    m_findRow->show();
    m_find->setFocus();
    m_find->selectAll();
}

void TranscriptPanel::find(int step)
{
    const int count = m_view->find(m_find->text(), step);
    m_findCount->setText(
        m_find->text().isEmpty() ? QString() : tr("Matches: %1").arg(count));
}

} // namespace kk
