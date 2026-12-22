// SPDX-License-Identifier: GPL-3.0-or-later
// RippleDeleteSilenceDialog implementation.
#include "ui/dialogs/RippleDeleteSilenceDialog.h"

#include "core/AudioTransitions.h"
#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/MediaPool.h"
#include "core/Plural.h"
#include "core/Project.h"
#include "core/Serialization.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/DialogSizing.h"
#include "ui/dialogs/NormalizeAudioDialog.h"
#include "ui/timeline/TimelineWidget.h"

#include <QCoreApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

namespace kk {

namespace ops = editops;

namespace {

constexpr int kPollMs = 50;

} // namespace

QVector<quint64> silenceTargets(const Project& project, const SelectionModel& selection)
{
    const TimelineData& d = project.timeline()->data();
    QVector<quint64> ids;
    // Audio clips of media or of compound / nested timelines (a selected video clip brings its
    // linked audio).
    const auto consider = [&](quint64 id) {
        const auto loc = ops::findClip(d, id);
        if (!loc || loc->track.type != TrackType::Audio || d.track(loc->track)->locked)
            return;
        const ClipData& c = d.track(loc->track)->clips[size_t(loc->clipIndex)];
        if ((c.kind == ClipKind::Media || c.kind == ClipKind::Nested) && !ids.contains(id))
            ids.append(id);
    };
    for (const quint64 id : selection.clips()) {
        consider(id);
        for (const quint64 linked : ops::linkedClips(d, id))
            consider(linked);
    }
    std::sort(ids.begin(), ids.end(), [&d](quint64 a, quint64 b) {
        const ClipData* ca = ops::clipById(d, a);
        const ClipData* cb = ops::clipById(d, b);
        return ca->start != cb->start ? ca->start < cb->start : a < b;
    });
    QVector<quint64> out;
    QSet<quint64> groups;
    for (const quint64 id : std::as_const(ids)) {
        const ClipData* c = ops::clipById(d, id);
        if (c->linkGroup != 0 && groups.contains(c->linkGroup))
            continue; // the other half of a linked pair: it follows the first one's cuts
        if (c->linkGroup != 0)
            groups.insert(c->linkGroup);
        out.append(id);
    }
    return out;
}

RippleDeleteSilenceDialog::RippleDeleteSilenceDialog(
    Project* project, QVector<quint64> clipIds, QWidget* parent)
    : QDialog(parent)
    , m_project(project)
    , m_clips(std::move(clipIds))
{
    setObjectName(QStringLiteral("RippleDeleteSilenceDialog"));
    setWindowTitle(tr("Ripple Delete Silence"));
    QSettings settings;
    settings.beginGroup(QStringLiteral("rippleDeleteSilence"));

    m_threshold = new QDoubleSpinBox;
    m_threshold->setObjectName(QStringLiteral("SilenceThreshold"));
    m_threshold->setRange(-90.0, -1.0);
    m_threshold->setDecimals(1);
    m_threshold->setSuffix(tr(" dB"));
    m_threshold->setValue(settings.value(QStringLiteral("threshold"), -40.0).toDouble());
    m_threshold->setToolTip(tr("Audio quieter than this counts as silence"));
    auto millis = [&](const char* name, const QString& key, int value, const QString& tip) {
        auto* box = new QSpinBox;
        box->setObjectName(QString::fromLatin1(name));
        box->setRange(0, 60000);
        box->setSingleStep(50);
        box->setSuffix(tr(" ms"));
        box->setValue(settings.value(key, value).toInt());
        box->setToolTip(tip);
        return box;
    };
    m_minSilence = millis("SilenceMinLength", QStringLiteral("minLength"), 500,
        tr("Silent parts shorter than this stay"));
    m_minSilence->setRange(10, 60000);
    m_padBefore = millis("SilencePadBefore", QStringLiteral("padBefore"), 100,
        tr("Audio kept before the speech that follows a silent part"));
    m_padAfter = millis("SilencePadAfter", QStringLiteral("padAfter"), 100,
        tr("Audio kept after the speech that comes before a silent part"));
    m_transition = new QComboBox;
    m_transition->setObjectName(QStringLiteral("SilenceTransition"));
    m_transition->addItem(tr("Fade"), QString());
    for (const EffectDescriptor* desc :
        EffectRegistry::instance().byCategory(EffectCategory::AudioTransition))
        m_transition->addItem(desc->name, desc->id);
    const int transitionIndex = m_transition->findData(
        settings.value(QStringLiteral("transition"), audiotransitions::defaultId()).toString());
    m_transition->setCurrentIndex(transitionIndex >= 0 ? transitionIndex : 0);
    m_transition->setToolTip(tr("The audio transition put on every new cut, or a plain fade"));
    m_fade = new QSpinBox;
    m_fade->setObjectName(QStringLiteral("SilenceFade"));
    m_fade->setRange(0, 60);
    m_fade->setSuffix(tr(" frames"));
    m_fade->setSpecialValueText(tr("None"));
    m_fade->setValue(settings.value(QStringLiteral("transitionFrames"), 3).toInt());
    m_fade->setToolTip(tr("Length of the audio transition or fade at every new cut, in frames"));

    m_sourceSpeed = new QCheckBox(tr("Use normal clip speed as basis"));
    m_sourceSpeed->setObjectName(QStringLiteral("SilenceSourceSpeed"));
    m_sourceSpeed->setChecked(settings.value(QStringLiteral("useSourceSpeed"), false).toBool());
    m_sourceSpeed->setToolTip(tr("Off: the minimum length and the padding count in timeline time, "
                                 "so a sped-up clip's silences are shorter. On: they count in the "
                                 "clip's own, normal speed"));

    auto* form = new QFormLayout;
    form->addRow(tr("Threshold"), m_threshold);
    form->addRow(tr("Minimum silence length"), m_minSilence);
    form->addRow(tr("Padding before"), m_padBefore);
    form->addRow(tr("Padding after"), m_padAfter);
    form->addRow(tr("Audio Transition"), m_transition);
    form->addRow(tr("Audio Transition length"), m_fade);
    form->addRow(QString(), m_sourceSpeed);

    m_preview = new QLabel;
    m_preview->setObjectName(QStringLiteral("SilencePreview"));
    m_progress = new QProgressBar;
    m_progress->setObjectName(QStringLiteral("SilenceProgress"));
    m_progress->setRange(0, 1000);
    m_progress->setTextVisible(false);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    m_buttons->button(QDialogButtonBox::Ok)->setText(tr("Ripple Delete Silence"));
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
    connect(m_buttons, &QDialogButtonBox::accepted, this, [this] {
        applyCuts();
        QDialog::accept();
    });
    connect(m_buttons, &QDialogButtonBox::rejected, this, &RippleDeleteSilenceDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_preview);
    layout->addWidget(m_progress);
    layout->addWidget(m_buttons);

    for (QDoubleSpinBox* box : {m_threshold})
        connect(box, &QDoubleSpinBox::valueChanged, this, [this] { refresh(); });
    for (QSpinBox* box : {m_minSilence, m_padBefore, m_padAfter, m_fade})
        connect(box, &QSpinBox::valueChanged, this, [this] { refresh(); });
    connect(m_transition, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    connect(m_sourceSpeed, &QCheckBox::toggled, this, [this] { refresh(); });
    // The red areas on the timeline go away with the dialog.
    connect(this, &QDialog::finished, this, [this] { showHighlight({}); });

    m_poll = new QTimer(this);
    m_poll->setInterval(kPollMs);
    connect(m_poll, &QTimer::timeout, this, &RippleDeleteSilenceDialog::pollProgress);
    // The dialog does not block the window: edits of the timeline while it is open re-plan (or
    // analyse again), after a short pause so a drag does not restart the analysis every frame.
    m_changeTimer = new QTimer(this);
    m_changeTimer->setSingleShot(true);
    m_changeTimer->setInterval(250);
    connect(m_changeTimer, &QTimer::timeout, this, &RippleDeleteSilenceDialog::timelineChanged);
    connect(project->timeline(), &Timeline::changed, this, [this] {
        if (!m_applied)
            m_changeTimer->start();
    });
    startAnalysis();
    setMinimumWidth(380);
    dialogsizing::fit(this);
}

QList<QByteArray> RippleDeleteSilenceDialog::signatures() const
{
    const TimelineData& d = m_project->timeline()->data();
    QList<QByteArray> out;
    std::shared_ptr<const TimelineData> snapshot;
    std::shared_ptr<const MediaPathMap> media;
    for (const quint64 id : std::as_const(m_clips)) {
        const ClipData* c = ops::clipById(d, id);
        QByteArray sig;
        if (c && c->kind == ClipKind::Media) {
            const MediaItem* item = m_project->mediaPool()->item(c->mediaId);
            const audionorm::Source s = silencecut::sourceOf(d, item ? item->path : QString(), *c);
            // The shown range is not part of it: a clip cut, moved or retimed within the
            // analysed audio keeps its levels (analysedRangeCovers()).
            sig = QStringLiteral("%1|%2|").arg(s.path).arg(s.audioStream).toUtf8()
                + QJsonDocument(serialization::attributesToJson(s.attributes)).toJson(QJsonDocument::Compact);
        } else if (c && c->kind == ClipKind::Nested) {
            if (!snapshot) {
                snapshot = m_project->timeline()->snapshot();
                media = makeMediaPathMap(m_project->mediaPool()->state());
            }
            sig = silencecut::mixSignature(*snapshot, id, media);
        }
        out.append(sig);
    }
    return out;
}

std::vector<std::pair<int64_t, int64_t>> RippleDeleteSilenceDialog::shownRanges() const
{
    const TimelineData& d = m_project->timeline()->data();
    std::vector<std::pair<int64_t, int64_t>> out;
    for (const quint64 id : std::as_const(m_clips)) {
        const ClipData* c = ops::clipById(d, id);
        if (c && c->kind == ClipKind::Media) {
            const audionorm::Source s = silencecut::sourceOf(d, QString(), *c);
            out.emplace_back(s.startUs, s.endUs);
        } else {
            out.emplace_back(0, 0); // compound clips: the signature covers everything
        }
    }
    return out;
}

bool RippleDeleteSilenceDialog::analysedRangeCovers() const
{
    const auto now = shownRanges();
    for (size_t i = 0; i < now.size() && i < m_ranges.size(); ++i) {
        if (now[i].first < m_ranges[i].first || now[i].second > m_ranges[i].second)
            return false;
    }
    return now.size() == m_ranges.size();
}

std::optional<std::vector<silencecut::Levels>> RippleDeleteSilenceDialog::knownLevels() const
{
    const TimelineData& d = m_project->timeline()->data();
    std::shared_ptr<const TimelineData> snapshot;
    std::shared_ptr<const MediaPathMap> media;
    std::vector<silencecut::Levels> out;
    for (const quint64 id : std::as_const(m_clips)) {
        const ClipData* c = ops::clipById(d, id);
        std::optional<silencecut::Levels> levels;
        if (c && c->kind == ClipKind::Media) {
            const MediaItem* item = m_project->mediaPool()->item(c->mediaId);
            levels = silencecut::cachedLevels(
                silencecut::sourceOf(d, item ? item->path : QString(), *c));
        } else if (c && c->kind == ClipKind::Nested) {
            if (!snapshot) {
                snapshot = m_project->timeline()->snapshot();
                media = makeMediaPathMap(m_project->mediaPool()->state());
            }
            if (silencecut::mixIsCached(*snapshot, id, media))
                levels = silencecut::analyseMix(*snapshot, id, media);
        } else {
            levels = silencecut::Levels(); // the clip is gone: nothing to measure
        }
        if (!levels)
            return std::nullopt;
        out.push_back(std::move(*levels));
    }
    return out;
}

void RippleDeleteSilenceDialog::startAnalysis()
{
    // The sources are copied now: the worker never touches the project. A compound or nested
    // clip is analysed through the mixer on a snapshot (its mixed-down audio).
    const TimelineData& d = m_project->timeline()->data();
    m_ranges = shownRanges();
    for (const TrackData& track : d.audioTracks) {
        for (const ClipData& c : track.clips)
            m_seen.insert(c.id);
    }
    if (auto known = knownLevels()) {
        m_levels = std::move(*known);
        m_progress->setVisible(false);
        refresh();
        return;
    }
    std::vector<audionorm::Source> sources;
    std::vector<bool> nested;
    bool anyNested = false;
    for (const quint64 id : std::as_const(m_clips)) {
        audionorm::Source s;
        const ClipData* c = ops::clipById(d, id);
        if (c && c->kind == ClipKind::Media) {
            const MediaItem* item = m_project->mediaPool()->item(c->mediaId);
            s = silencecut::sourceOf(d, item ? item->path : QString(), *c);
        }
        sources.push_back(s);
        nested.push_back(c && c->kind == ClipKind::Nested);
        anyNested = anyNested || nested.back();
    }
    std::shared_ptr<const TimelineData> snapshot;
    std::shared_ptr<const MediaPathMap> media;
    if (anyNested) {
        snapshot = m_project->timeline()->snapshot();
        media = makeMediaPathMap(m_project->mediaPool()->state());
    }
    m_signatures = signatures();
    ++m_runs;
    const QVector<quint64> clips = m_clips;
    m_plans.clear();
    m_levels.clear();
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
    m_progress->setValue(0);
    m_progress->setVisible(true);
    m_preview->setText(tr("Analysing the audio…"));
    m_shared = std::make_shared<Shared>();
    m_future = QtConcurrent::run([sources, nested, clips, snapshot, media, shared = m_shared] {
        std::vector<silencecut::Levels> out;
        const double count = double(std::max<size_t>(1, sources.size()));
        for (size_t i = 0; i < sources.size(); ++i) {
            if (shared->cancel)
                break;
            const auto progress
                = [&](double f) { shared->permille = int(1000.0 * (double(i) + f) / count); };
            out.push_back(nested[i]
                    ? silencecut::analyseMix(*snapshot, clips[qsizetype(i)], media, &shared->cancel, progress)
                    : silencecut::analyse(sources[i], &shared->cancel, progress));
        }
        return out;
    });
    m_poll->start();
}

void RippleDeleteSilenceDialog::adoptSplitPieces()
{
    const TimelineData& d = m_project->timeline()->data();
    const int64_t frameUs = int64_t(1e6 / d.fps.toDouble()) + 1;
    QSet<quint64> groups;
    for (const quint64 id : std::as_const(m_clips)) {
        if (const ClipData* c = ops::clipById(d, id); c && c->linkGroup)
            groups.insert(c->linkGroup);
    }
    const qsizetype count = std::min<qsizetype>(m_clips.size(), qsizetype(m_ranges.size()));
    for (const TrackData& track : d.audioTracks) {
        for (const ClipData& piece : track.clips) {
            if (m_seen.contains(piece.id)
                || (piece.kind != ClipKind::Media && piece.kind != ClipKind::Nested))
                continue;
            m_seen.insert(piece.id);
            if (piece.linkGroup && groups.contains(piece.linkGroup))
                continue; // the other half of a stereo pair already counts
            const audionorm::Source mine = silencecut::sourceOf(d, QString(), piece);
            // A split piece shows source audio an analysed clip showed and no longer does; a
            // pasted or duplicated copy shows the same audio as the clip still there.
            const int64_t slack = int64_t(2.0 * double(frameUs) * std::max(1.0, piece.speed));
            for (qsizetype i = 0; i < count; ++i) {
                const ClipData* origin = ops::clipById(d, m_clips[i]);
                const auto [lo, hi] = m_ranges[size_t(i)];
                const bool sameMedia = origin
                    ? origin->mediaId == piece.mediaId && origin->nestedUid == piece.nestedUid
                        && origin->audioStream == piece.audioStream
                    : false;
                if (!sameMedia || mine.startUs < lo - slack || mine.endUs > hi + slack)
                    continue;
                const audionorm::Source left = silencecut::sourceOf(d, QString(), *origin);
                if (std::min(mine.endUs, left.endUs) - std::max(mine.startUs, left.startUs)
                    > slack)
                    continue;
                m_clips.append(piece.id);
                if (piece.linkGroup)
                    groups.insert(piece.linkGroup);
                break;
            }
        }
    }
}

void RippleDeleteSilenceDialog::timelineChanged()
{
    if (m_applied)
        return;
    adoptSplitPieces();
    if (m_future.isValid()) {
        if (signatures() == m_signatures && analysedRangeCovers())
            return; // only positions changed: the running analysis still fits
        // Something the levels come from changed: stop the old analysis and start over.
        m_shared->cancel = true;
        m_poll->stop();
        m_future.waitForFinished();
        m_future = {};
    }
    startAnalysis(); // instant when everything was measured before
}

RippleDeleteSilenceDialog::~RippleDeleteSilenceDialog()
{
    showHighlight({});
    if (m_shared)
        m_shared->cancel = true;
    if (m_future.isValid())
        m_future.waitForFinished();
}

silencecut::Params RippleDeleteSilenceDialog::params() const
{
    silencecut::Params p;
    p.thresholdDb = m_threshold->value();
    p.minSilenceSec = m_minSilence->value() / 1000.0;
    p.padBeforeSec = m_padBefore->value() / 1000.0;
    p.padAfterSec = m_padAfter->value() / 1000.0;
    p.fadeFrames = m_fade->value();
    p.audioTransition = m_transition->currentData().toString();
    p.useSourceSpeed = m_sourceSpeed->isChecked();
    return p;
}

void RippleDeleteSilenceDialog::setParams(const silencecut::Params& p)
{
    m_threshold->setValue(p.thresholdDb);
    m_minSilence->setValue(int(p.minSilenceSec * 1000.0 + 0.5));
    m_padBefore->setValue(int(p.padBeforeSec * 1000.0 + 0.5));
    m_padAfter->setValue(int(p.padAfterSec * 1000.0 + 0.5));
    m_fade->setValue(p.fadeFrames);
    const int index = m_transition->findData(p.audioTransition);
    m_transition->setCurrentIndex(index >= 0 ? index : 0);
    m_sourceSpeed->setChecked(p.useSourceSpeed);
}

bool RippleDeleteSilenceDialog::isAnalysing() const
{
    return m_future.isValid();
}

void RippleDeleteSilenceDialog::waitForAnalysis()
{
    if (m_future.isValid())
        m_future.waitForFinished();
    pollProgress();
}

QString RippleDeleteSilenceDialog::previewText() const
{
    return m_preview->text();
}

void RippleDeleteSilenceDialog::pollProgress()
{
    if (m_shared)
        m_progress->setValue(m_shared->permille);
    if (m_future.isValid() && m_future.isFinished()) {
        m_poll->stop();
        finishAnalysis();
    }
}

void RippleDeleteSilenceDialog::finishAnalysis()
{
    m_levels = m_future.result();
    m_future = {};
    m_progress->setVisible(false);
    if (m_shared && m_shared->cancel)
        return;
    refresh();
}

void RippleDeleteSilenceDialog::refresh()
{
    if (m_future.isValid())
        return; // still analysing
    const TimelineData& d = m_project->timeline()->data();
    const silencecut::Params p = params();
    m_plans.clear();
    int skipped = 0;
    for (size_t i = 0; i < size_t(m_clips.size()); ++i) {
        if (!ops::clipById(d, m_clips[qsizetype(i)]))
            continue; // deleted while the dialog is open
        silencecut::Levels none;
        silencecut::Plan plan = silencecut::planClip(
            d, m_clips[qsizetype(i)], i < m_levels.size() ? m_levels[i] : none, p);
        if (!plan.skipReason.isEmpty())
            ++skipped;
        m_plans.push_back(std::move(plan));
    }
    const int n = silencecut::count(m_plans);
    QString text = plural(n, tr("%n silent part"), tr("%n silent parts"))
        + tr(", %1 s").arg(silencecut::seconds(m_plans, d.fps), 0, 'f', 1);
    if (skipped > 0)
        text += QLatin1Char('\n') + plural(skipped, tr("%n clip skipped (no audio)"),
                      tr("%n clips skipped (no audio)"));
    m_preview->setText(text);
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(n > 0);
    showHighlight(silencecut::highlightOf(d, m_plans));
}

const silencecut::Highlight& RippleDeleteSilenceDialog::highlight() const
{
    return m_highlight;
}

void RippleDeleteSilenceDialog::showHighlight(const silencecut::Highlight& highlight)
{
    m_highlight = highlight;
    // Every timeline view of the window (Edit, Cut, Audio pages) shows the silent areas red.
    QWidget* top = parentWidget() ? parentWidget()->window() : nullptr;
    if (!top)
        return;
    for (TimelineWidget* timeline : top->findChildren<TimelineWidget*>())
        timeline->setSilenceHighlight(highlight);
}

int RippleDeleteSilenceDialog::applyCuts()
{
    if (m_changeTimer->isActive()) { // an edit not yet looked at: the levels may be stale
        m_changeTimer->stop();
        timelineChanged();
    }
    waitForAnalysis();
    refresh();
    const silencecut::Params p = params();
    QSettings settings;
    settings.beginGroup(QStringLiteral("rippleDeleteSilence"));
    settings.setValue(QStringLiteral("threshold"), p.thresholdDb);
    settings.setValue(QStringLiteral("minLength"), m_minSilence->value());
    settings.setValue(QStringLiteral("padBefore"), m_padBefore->value());
    settings.setValue(QStringLiteral("padAfter"), m_padAfter->value());
    settings.setValue(QStringLiteral("transitionFrames"), p.fadeFrames);
    settings.setValue(QStringLiteral("transition"), p.audioTransition);
    settings.setValue(QStringLiteral("useSourceSpeed"), p.useSourceSpeed);
    if (silencecut::count(m_plans) == 0)
        return 0;
    m_applied = true;
    m_project->beginEdit(tr("Ripple Delete Silence"));
    const int made = silencecut::apply(m_project->timeline()->mutableData(), m_plans, p);
    m_project->endEdit();
    return made;
}

void RippleDeleteSilenceDialog::reject()
{
    if (m_future.isValid()) {
        m_shared->cancel = true;
        m_poll->stop();
        m_future.waitForFinished();
        m_future = {};
    }
    QDialog::reject();
}

} // namespace kk
