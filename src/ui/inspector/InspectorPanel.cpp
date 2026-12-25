// SPDX-License-Identifier: GPL-3.0-or-later
// InspectorPanel implementation: structure tracking, generic group building, edit protocol.
#include "ui/inspector/InspectorPanel.h"

#include "compositing/tracking/EffectTrackJob.h"
#include "compositing/tracking/StabilizeJob.h"
#include "core/AudioTransitions.h"
#include "plugins/AudioPluginRegistry.h"
#include "ui/inspector/PluginWindows.h"
#include "plugins/PluginRegistry.h"
#include "core/EditBehaviour.h"
#include "core/EditOps.h"
#include "core/VideoEffectKeys.h"
#include "core/MixerOps.h"
#include "core/ParamKeys.h"
#include "core/Project.h"
#include "core/Retime.h"
#include "core/SelectionModel.h"
#include "core/CaptionAnimation.h"
#include "core/Subtitles.h"
#include "core/Timeline.h"
#include "core/TitleLayers.h"
#include "core/TitlePresets.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/DragMime.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelInfo.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/VimRowOps.h"
#include "ui/effects/EffectActions.h"
#include "ui/help/Guide.h"
#include "ui/inspector/ClipEqEditor.h"
#include "ui/inspector/KeyframeButton.h"
#include "ui/inspector/MultiClipEdit.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/inspector/ParamRows.h"
#include "ui/inspector/ValueField.h"
#include "ui/common/UiFonts.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QCompleter>
#include <QLineEdit>
#include <QListWidget>
#include <QFontMetrics>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QTabBar>
#include <QTabWidget>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>
#include <numeric>
#include <memory>

namespace kk {

namespace {

constexpr int kTabMargin = 0;

/// Virtual clip ids address the default style of a subtitle track (bit 63 + TrackData::id):
/// clip ids are allocated from 1 upwards and never get near it.
constexpr quint64 kTrackStyleBit = quint64(1) << 63;

quint64 trackStyleClipId(quint64 trackId)
{
    return kTrackStyleBit | trackId;
}

/// Virtual clip ids address the effect slots of an audio track (bit 62 + TrackData::id).
constexpr quint64 kTrackFxBit = quint64(1) << 62;

quint64 trackFxClipId(quint64 trackId)
{
    return kTrackFxBit | trackId;
}

bool isTrackFxId(quint64 clipId)
{
    return (clipId & kTrackFxBit) && !(clipId & kTrackStyleBit);
}

TrackData* subtitleTrackById(TimelineData& data, quint64 trackId)
{
    for (TrackData& t : data.subtitleTracks) {
        if (t.id == trackId)
            return &t;
    }
    return nullptr;
}
constexpr int kGroupSpacing = 1;

/// Style sheet of the inspector's own widgets, derived from the palette so it matches both
/// the built-in dark theme and system colours.
QString inspectorStyleSheet(const QPalette& p)
{
    const QColor window = p.color(QPalette::Window);
    const bool dark = window.lightness() < 128;
    const QColor header = dark ? window.lighter(112) : window.darker(104);
    const QColor body = window;
    const QColor gap = dark ? window.darker(140) : window.darker(115);
    QColor dim = p.color(QPalette::WindowText);
    dim.setAlphaF(0.65f);
    return QStringLiteral(R"(
QWidget#InspectorGroupHeader { background: %1; border-top: 1px solid %3; }
QWidget#InspectorGroupBody, QWidget#InspectorTabPage { background: %2; }
QLabel#InspectorGroupTitle { %5 }
QLabel#InspectorParamLabel, QLabel#InspectorClipInfo { color: %4; }
QLabel#InspectorClipName { %5 }
QWidget#InspectorHeader { background: %2; border-bottom: 1px solid %3; }
QScrollArea#InspectorScroll { background: %2; border: none; }
)")
        .arg(header.name(QColor::HexArgb), body.name(QColor::HexArgb), gap.name(QColor::HexArgb),
            dim.name(QColor::HexArgb), uifonts::css(uifonts::Role::PanelTitle));
}

QString tabName(int tab)
{
    switch (tab) {
    case InspectorPanel::VideoTab:
        return InspectorPanel::tr("Video");
    case InspectorPanel::AudioTab:
        return InspectorPanel::tr("Audio");
    case InspectorPanel::EffectsTab:
        return InspectorPanel::tr("Effects");
    case InspectorPanel::TitleTab:
        return InspectorPanel::tr("Title");
    default:
        return InspectorPanel::tr("Transition");
    }
}

constexpr int kTabCount = InspectorPanel::TransitionTab + 1;

} // namespace

InspectorPanel::InspectorPanel(AppContext& ctx, QWidget* parent)
    : PanelFrame(tr("Inspector"), parent)
    , m_ctx(ctx)
{
    markVimForm(this);
    setPanelInfo(this, tr("Inspector"),
        tr("Edits the parameters of the selected clip on the video, audio, effects, title and "
           "transition tabs."));
    setPanelKey(QStringLiteral("inspector")); // in-app help: panel:inspector
    PanelSplitter::setUsableWidth(this, metrics::kInspectorUsableWidth);
    setAcceptDrops(true);
    setStyleSheet(inspectorStyleSheet(QApplication::palette()));
    m_effectTracker = new tracking::TrackerRunner(this);
    m_pluginWindows = new PluginWindows(this);
    connect(m_pluginWindows, &PluginWindows::failed, this, [this](const QString& message) {
        auto* box = new QMessageBox(QMessageBox::Warning, tr("Plugin Window"), message,
            QMessageBox::Ok, window());
        box->setObjectName(QStringLiteral("PluginWindowError"));
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
    });
    connect(m_ctx.project->timeline(), &Timeline::changed, m_pluginWindows, &PluginWindows::sync);
    connect(m_ctx.project, &Project::aboutToSave, m_pluginWindows, &PluginWindows::finishEdits);
    connect(m_ctx.project, &Project::projectReset, m_pluginWindows, &PluginWindows::closeAll);
    connect(m_ctx.project, &Project::activeTimelineAboutToChange, m_pluginWindows,
        &PluginWindows::closeAll);
    connect(m_effectTracker, &tracking::TrackerRunner::finished, this,
        &InspectorPanel::onEffectTrackFinished);
    connect(m_effectTracker, &tracking::TrackerRunner::progress, this,
        [this](int, int) { refreshValues(); });
    m_stabilizer = new tracking::StabilizeRunner(this);
    connect(m_stabilizer, &tracking::StabilizeRunner::finished, this,
        &InspectorPanel::onStabilizeFinished);
    // A plugin was reloaded, enabled or removed: the controls of its effects change.
    connect(&plugins::PluginRegistry::instance(), &plugins::PluginRegistry::changed, this,
        [this] { rebuild(); }, Qt::QueuedConnection);

    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto* header = new QWidget;
    header->setObjectName(QStringLiteral("InspectorHeader"));
    header->setAttribute(Qt::WA_StyledBackground);
    auto* headerLayout = new QVBoxLayout(header);
    headerLayout->setContentsMargins(metrics::kSpaceM, metrics::kSpaceS + metrics::kSpaceXs,
        metrics::kSpaceM, metrics::kSpaceS + metrics::kSpaceXs);
    headerLayout->setSpacing(1);
    m_clipName = new QLabel;
    m_clipName->setObjectName(QStringLiteral("InspectorClipName"));
    m_clipInfo = new QLabel;
    m_clipInfo->setObjectName(QStringLiteral("InspectorClipInfo"));
    auto* nameRow = new QHBoxLayout;
    nameRow->setContentsMargins(0, 0, 0, 0);
    nameRow->addWidget(m_clipName, 1);
    // The whole-clip preset button (level 4 of GitHub issue 74): all tabs at once.
    m_clipPreset = makePresetButton(header, PresetScope {inspectorpresets::Level::Clip, {}, -1, -1},
        tr("Clip presets: save every Inspector tab of this clip, or apply a saved clip preset"));
    m_clipPreset->setObjectName(QStringLiteral("ClipPresetButton"));
    m_clipPreset->hide();
    nameRow->addWidget(m_clipPreset);
    headerLayout->addLayout(nameRow);
    headerLayout->addWidget(m_clipInfo);
    layout->addWidget(header);

    m_tabs = new QTabWidget;
    m_tabs->setDocumentMode(true);
    for (int tab = 0; tab < kTabCount; ++tab) {
        auto* scroll = new QScrollArea;
        scroll->setObjectName(QStringLiteral("InspectorScroll"));
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_tabScroll.append(scroll);
        m_tabs->addTab(scroll, tabName(tab));
    }
    layout->addWidget(m_tabs, 1);
    setContentWidget(content);

    if (ctx.actions) {
        for (const char* id : {"clip.prev_keyframe", "clip.add_keyframe", "clip.next_keyframe"})
            addTitleBarAction(ctx.actions->action(QLatin1String(id)));
        connect(ctx.actions->action(QStringLiteral("clip.add_keyframe")), &QAction::triggered, this,
            &InspectorPanel::toggleKeyframeOnActiveParam);
        connect(ctx.actions->action(QStringLiteral("clip.prev_keyframe")), &QAction::triggered,
            this, [this] { goToKeyframe(false); });
        connect(ctx.actions->action(QStringLiteral("clip.next_keyframe")), &QAction::triggered,
            this, [this] { goToKeyframe(true); });
        // Clip > Add Mask: a mask on the clip the Inspector shows (video clips only).
        const std::pair<const char*, MaskShape> maskActions[]
            = {{"mask.add_rectangle", MaskShape::Rectangle},
                {"mask.add_ellipse", MaskShape::Ellipse}, {"mask.add_polygon", MaskShape::Polygon},
                {"mask.add_bezier", MaskShape::Bezier}, {"mask.add_freehand", MaskShape::Freehand}};
        for (const auto& [id, shape] : maskActions) {
            if (!ctx.actions->contains(QLatin1String(id)))
                continue;
            connect(ctx.actions->action(QLatin1String(id)), &QAction::triggered, this,
                [this, shape = shape] {
                    if (m_structure.onVideoTrack)
                        addMask(shape);
                });
        }
    }
    if (ctx.selection) {
        connect(ctx.selection, &SelectionModel::changed, this, &InspectorPanel::onSelectionChanged);
    }
    Timeline* timeline = ctx.project->timeline();
    connect(timeline, &Timeline::changed, this, &InspectorPanel::onTimelineChanged);
    connect(timeline, &Timeline::playheadChanged, this, &InspectorPanel::refreshValues);
    connect(ctx.project, &Project::projectReset, this, [this] {
        m_trackId = 0;
        showClip(0);
    });
    // Ctrl+S right after typing a title: the typing step closes first (else the project is
    // dirty again just after the save).
    connect(ctx.project, &Project::aboutToSave, this, [this] {
        for (ParamGroupBox* group : std::as_const(m_groups))
            for (ParamRow* row : group->rows())
                row->finishPendingEdit();
    });
    if (ctx.selection) {
        // The mask groups' "edit in the viewer" buttons follow the active mask.
        connect(ctx.selection, &SelectionModel::colorPickerChanged, this,
            &InspectorPanel::refreshValues); // the eyedropper buttons' checked state
        connect(ctx.selection, &SelectionModel::activeMaskChanged, this,
            &InspectorPanel::refreshValues);
        connect(ctx.selection, &SelectionModel::activeEffectChanged, this,
            &InspectorPanel::refreshValues);
    }

    rebuild();
    fitTabs();
}

InspectorPanel::~InspectorPanel()
{
    // Rows call back into this object (ParamEditHost) when they are destroyed with an open
    // gesture; delete them while the InspectorPanel part still exists.
    for (QScrollArea* scroll : std::as_const(m_tabScroll))
        delete scroll->takeWidget();
    for (const QPointer<QWidget>& page : std::as_const(m_retiredPages))
        delete page.data();
    while (m_openEdits > 0)
        endParamEdit();
}

// ---- Public API ----

void InspectorPanel::showTrack(quint64 trackId)
{
    if (!mixerops::audioTrack(m_ctx.project->timeline()->data(), trackId))
        return;
    const bool enter = m_trackId != trackId || m_clipId != 0;
    m_trackId = trackId;
    showClip(0);
    if (enter)
        m_tabs->setCurrentIndex(EffectsTab);
}

void InspectorPanel::inspectTrackEffect(quint64 trackId, quint64 effectId)
{
    m_collapsed.insert(QStringLiteral("fx:%1").arg(effectId), false);
    showTrack(trackId);
    m_tabs->setCurrentIndex(EffectsTab);
    // The groups of the track's slots come in the order of the slots.
    const TrackData* t = mixerops::audioTrack(m_ctx.project->timeline()->data(), trackId);
    int slot = -1;
    for (int i = 0; t && i < t->mix.effects.size(); ++i) {
        if (t->mix.effects[i].id == effectId)
            slot = i;
    }
    int n = 0;
    for (int i = 0; slot >= 0 && i < m_groups.size(); ++i) {
        if (m_groupClip[i] != trackFxClipId(trackId))
            continue;
        if (n++ == slot) {
            m_groups[i]->setCollapsed(false);
            m_tabScroll[EffectsTab]->ensureWidgetVisible(m_groups[i]);
        }
    }
}

void InspectorPanel::showClip(quint64 clipId)
{
    if (clipId != 0)
        m_trackId = 0; // a clip takes the panel back from the track effects
    if (clipId != m_clipId)
        m_titleLayer = 0; // layer ids are per clip
    const Structure structure = computeStructure(clipId);
    m_clipId = structure.clipId;
    m_audioClipId = structure.audioClipId;
    if (structure != m_structure || m_groups.isEmpty()) {
        const auto hasTitleTab = [](const Structure& s) {
            return s.clipId != 0 && (s.kind == ClipKind::Subtitle || s.kind == ClipKind::Title);
        };
        const bool hadTitleTab = hasTitleTab(m_structure);
        m_structure = structure;
        rebuild();
        // A caption's properties are all on the Captions tab (Resolve's subtitle inspector),
        // and a title's text and look on the Title tab, so selecting one shows that tab;
        // leaving them for a clip that has no title goes back to the Video tab (specs 28.15,
        // 14.9).
        if (hasTitleTab(structure) && !hadTitleTab)
            m_tabs->setCurrentIndex(TitleTab);
        else if (hadTitleTab && !hasTitleTab(structure) && m_tabs->currentIndex() == TitleTab)
            m_tabs->setCurrentIndex(VideoTab);
    } else {
        refreshValues();
    }
    updateHeader();
}

void InspectorPanel::followClickedPart(quint64 clickedId)
{
    // Clicking the audio part of a pair shows the Audio tab, the video part the Video tab
    // (spec 24.2); other tabs (effects, title, transition) stay where the user put them.
    const int tab = m_tabs->currentIndex();
    if (tab != VideoTab && tab != AudioTab)
        return;
    const bool audio = clickedId == m_audioClipId && clickedId != 0;
    m_tabs->setCurrentIndex(audio ? AudioTab : VideoTab);
}

int InspectorPanel::selectedItemCount() const
{
    if (!m_ctx.selection)
        return 1;
    // Linked clips count once (a video clip and its audio are one item, spec 24.1).
    const TimelineData& data = m_ctx.project->timeline()->data();
    QSet<quint64> groups;
    int items = 0;
    for (quint64 id : m_ctx.selection->clips()) {
        const ClipData* c = editops::clipById(data, id);
        if (!c)
            continue;
        if (c->linkGroup == 0)
            ++items;
        else if (!groups.contains(c->linkGroup)) {
            groups.insert(c->linkGroup);
            ++items;
        }
    }
    return items;
}

void InspectorPanel::inspect(quint64 clipId, Tab tab)
{
    showClip(clipId);
    if ((m_clipId == clipId || m_structure.transitionClipId == clipId) && clipId != 0)
        m_tabs->setCurrentIndex(tab);
}

InspectorPanel::Tab InspectorPanel::currentTab() const
{
    return Tab(m_tabs->currentIndex());
}

void InspectorPanel::restoreTab(int tab)
{
    m_tabs->setCurrentIndex(tab > 0 && tab < kTabCount && tab != TitleTab ? tab : int(VideoTab));
}

void InspectorPanel::fitTabs()
{
    constexpr int kWidest = 480; // long words of a translation scroll instead
    m_tabs->tabBar()->ensurePolished();
    const int width = std::clamp(
        m_tabs->tabBar()->sizeHint().width() + 2, metrics::kInspectorUsableWidth, kWidest);
    if (PanelSplitter::usableWidth(this) == width)
        return;
    PanelSplitter::setUsableWidth(this, width);
    for (QWidget* w = parentWidget(); w; w = w->parentWidget()) {
        if (qobject_cast<PanelSplitter*>(w)) // they fit their panels again
            QCoreApplication::postEvent(w, new QEvent(QEvent::LayoutRequest));
    }
}

void InspectorPanel::toggleKeyframeOnActiveParam()
{
    if (!m_activeRef || (m_activeRef->clipId != m_clipId && m_activeRef->clipId != m_audioClipId))
        return;
    const ParamRef ref = *m_activeRef;
    const ParamDescriptor desc = m_activeDesc;
    const ClipData* c = clip(ref.clipId);
    if (!c || !desc.isScalar() || !desc.animatable)
        return;
    const int64_t frame = localFrame(ref.clipId);
    const AnimatedValue* anim = paramaccess::animated(*c, ref);
    editClip(anim && anim->hasKeyAt(frame) ? tr("Remove Keyframe") : tr("Add Keyframe"), ref.clipId,
        [ref, desc, frame](ClipData& cd) { paramaccess::toggleKey(cd, ref, desc, frame); });
}

void InspectorPanel::goToKeyframe(bool forward)
{
    // Search every animated row of every group in timeline frames (groups may be bound to
    // different clips: the video clip and its linked audio clip).
    const int64_t playhead = m_ctx.project->timeline()->playhead();
    std::optional<int64_t> best;
    for (int i = 0; i < m_groups.size(); ++i) {
        const ClipData* c = clip(m_groupClip[i]);
        if (!c)
            continue;
        for (const ParamRow* row : m_groups[i]->rows()) {
            const AnimatedValue* anim = paramaccess::animated(*c, row->ref());
            if (!anim)
                continue;
            for (const Keyframe& key : anim->keys) {
                const int64_t frame = c->start + key.frame;
                if (forward ? frame <= playhead : frame >= playhead)
                    continue;
                if (!best || (forward ? frame < *best : frame > *best))
                    best = frame;
            }
        }
    }
    if (best)
        m_ctx.project->timeline()->setPlayhead(*best);
}

// ---- ParamEditHost ----

const ClipData* InspectorPanel::clip(quint64 clipId) const
{
    if (isTrackFxId(clipId)) {
        if (const TrackData* t = mixerops::audioTrack(
                m_ctx.project->timeline()->data(), clipId & ~kTrackFxBit)) {
            m_trackFxProxy = ClipData {};
            m_trackFxProxy.kind = ClipKind::Media;
            m_trackFxProxy.id = clipId;
            m_trackFxProxy.name = t->name;
            m_trackFxProxy.duration = 1;
            m_trackFxProxy.effects = t->mix.effects;
            return &m_trackFxProxy;
        }
        return nullptr;
    }
    if (clipId & kTrackStyleBit) {
        const TimelineData& data = m_ctx.project->timeline()->data();
        for (const TrackData& t : data.subtitleTracks) {
            if (trackStyleClipId(t.id) == clipId) {
                m_trackStyleProxy.kind = ClipKind::Subtitle;
                m_trackStyleProxy.id = clipId;
                m_trackStyleProxy.duration = 1;
                m_trackStyleProxy.title = t.subtitleStyle;
                return &m_trackStyleProxy;
            }
        }
        return nullptr;
    }
    return clipId ? editops::clipById(m_ctx.project->timeline()->data(), clipId) : nullptr;
}

int64_t InspectorPanel::localFrame(quint64 clipId) const
{
    if (clipId & (kTrackStyleBit | kTrackFxBit))
        return 0; // track styles are not animated
    const ClipData* c = clip(clipId);
    if (!c)
        return 0;
    const int64_t local = c->localFrame(m_ctx.project->timeline()->playhead());
    return std::clamp<int64_t>(local, 0, std::max<int64_t>(0, c->duration - 1));
}

void InspectorPanel::beginParamEdit(const QString& label)
{
    ++m_openEdits;
    m_ctx.project->beginEdit(label);
    m_ctx.project->markEditKeepsPlaying(); // a value, not an edit of the cut (spec 48.8)
}

void InspectorPanel::endParamEdit()
{
    if (m_openEdits <= 0)
        return;
    --m_openEdits;
    m_ctx.project->endEdit();
}

void InspectorPanel::modifyClip(quint64 clipId, const std::function<void(ClipData&)>& mutate)
{
    Timeline* timeline = m_ctx.project->timeline();
    TimelineData& data = timeline->mutableData();
    if (isTrackFxId(clipId)) {
        // Track effects: edit a stand-in clip and copy its effect list back to the track.
        if (TrackData* t = mixerops::audioTrack(data, clipId & ~kTrackFxBit)) {
            ClipData proxy;
            proxy.kind = ClipKind::Media;
            proxy.duration = 1;
            proxy.effects = t->mix.effects;
            mutate(proxy);
            t->mix.effects = proxy.effects;
            timeline->notifyChanged();
        }
        return;
    }
    if (clipId & kTrackStyleBit) {
        // Track style: edit a stand-in clip and copy its parameter set back to the track.
        if (TrackData* t = subtitleTrackById(data, clipId & ~kTrackStyleBit)) {
            ClipData proxy;
            proxy.kind = ClipKind::Subtitle;
            proxy.duration = 1;
            proxy.title = t->subtitleStyle;
            mutate(proxy);
            t->subtitleStyle = proxy.title;
            timeline->notifyChanged();
        }
        return;
    }
    if (ClipData* c = editops::clipById(data, clipId)) {
        const bool ownBefore = c->kind == ClipKind::Subtitle && subtitles::hasOwnStyle(*c);
        // Multi-clip editing (spec 24.1): the change also goes to the other selected clips of
        // the same kind, inside the same open edit (one undo step).
        const QVector<quint64> peers = editPeers(clipId);
        const std::optional<ClipData> before
            = peers.isEmpty() ? std::nullopt : std::optional<ClipData>(*c);
        const std::optional<int64_t> durIn
            = c->transitionIn ? std::optional<int64_t>(c->transitionIn->duration) : std::nullopt;
        const std::optional<int64_t> durOut
            = c->transitionOut ? std::optional<int64_t>(c->transitionOut->duration) : std::nullopt;
        mutate(*c);
        {
            // Overlap transitions (spec 273): a new length goes through the ripple, not into
            // the transition alone; the Inspector's own value is put back first.
            for (const bool head : {true, false}) {
                std::optional<TransitionData>& slot = head ? c->transitionIn : c->transitionOut;
                const std::optional<int64_t>& was = head ? durIn : durOut;
                if (!slot || !was || slot->duration == *was || !editops::transitionRipples(*slot))
                    continue;
                const int64_t wanted = slot->duration;
                slot->duration = *was;
                editops::setTransitionDurationOverlap(data, clipId, head, wanted, true);
                c = editops::clipById(data, clipId);
                if (!c)
                    break;
            }
            if (!c) {
                timeline->notifyChanged();
                return;
            }
        }
        if (before) {
            const ClipData after = *c; // peers live in the same track vectors: copy first
            for (quint64 id : peers)
                if (ClipData* peer = editops::clipById(data, id))
                    multiclip::propagate(*before, after, *peer);
            c = editops::clipById(data, clipId);
        }
        // A caption is named after its text (first line), as in Resolve: the Edit Index and
        // the Inspector header follow the typing (spec 28.17).
        const auto nameCaption = [](ClipData& cd) {
            if (cd.kind == ClipKind::Subtitle)
                cd.name = subtitles::captionText(cd).section(QLatin1Char('\n'), 0, 0);
        };
        nameCaption(*c);
        for (quint64 id : peers)
            if (ClipData* peer = editops::clipById(data, id))
                nameCaption(*peer);
        if (c->kind == ClipKind::Subtitle && !ownBefore && subtitles::hasOwnStyle(*c)) {
            // "Custom Style" switched on: start from the track's look (keys the caption does
            // not set yet), so nothing changes until the user edits it.
            if (const auto loc = editops::findClip(data, clipId)) {
                const ParamSet& style = data.track(loc->track)->subtitleStyle;
                for (auto it = style.values.cbegin(); it != style.values.cend(); ++it)
                    c->title.values.insert(it.key(), it.value());
                for (auto it = style.statics.cbegin(); it != style.statics.cend(); ++it)
                    c->title.statics.insert(it.key(), it.value());
            }
        }
        timeline->notifyChanged(); // live update of viewers while the gesture continues
    }
}

QVector<quint64> InspectorPanel::editPeers(quint64 clipId) const
{
    if (!m_ctx.selection || (clipId & (kTrackStyleBit | kTrackFxBit))
        || m_ctx.selection->clips().size() < 2)
        return {};
    return multiclip::peers(m_ctx.project->timeline()->data(), m_ctx.selection->clips(), clipId);
}

bool InspectorPanel::isMixed(const ParamRef& ref, const ParamDescriptor& desc) const
{
    const QVector<quint64> peers = editPeers(ref.clipId);
    if (peers.isEmpty())
        return false;
    const ClipData* shown = clip(ref.clipId);
    if (!shown)
        return false;
    const bool scalar = desc.type == ParamType::Double || desc.type == ParamType::Int;
    const double value
        = scalar ? paramaccess::scalar(*shown, ref, desc, localFrame(ref.clipId)) : 0;
    const QVariant fixed = scalar ? QVariant() : paramaccess::staticValue(*shown, ref, desc);
    for (quint64 id : peers) {
        const ClipData* peer = clip(id);
        const std::optional<ParamRef> pref
            = peer ? multiclip::peerRef(*shown, *peer, ref) : std::nullopt;
        if (!pref)
            continue;
        if (scalar) {
            // Compared at each clip's own playhead frame (the value each one shows).
            if (std::abs(paramaccess::scalar(*peer, *pref, desc, localFrame(id)) - value) > 1e-9)
                return true;
        } else if (paramaccess::staticValue(*peer, *pref, desc) != fixed) {
            return true;
        }
    }
    return false;
}

void InspectorPanel::editClip(
    const QString& label, quint64 clipId, const std::function<void(ClipData&)>& mutate)
{
    beginParamEdit(label);
    modifyClip(clipId, mutate);
    endParamEdit();
}

void InspectorPanel::seekLocalFrame(quint64 clipId, int64_t local)
{
    if (clipId & (kTrackStyleBit | kTrackFxBit))
        return;
    if (const ClipData* c = clip(clipId))
        m_ctx.project->timeline()->setPlayhead(c->start + local);
}

void InspectorPanel::setActiveParam(const ParamRef& ref, const ParamDescriptor& desc)
{
    m_activeRef = ref;
    m_activeDesc = desc;
    // Touching a parameter of a Transform or Feathered Crop effect, or of a Mask effect's shape,
    // selects it for editing in the viewer (GitHub issue 48).
    if (!m_ctx.selection || ref.clipId != m_clipId)
        return;
    const ClipData* c = clip(ref.clipId);
    const EffectInstance* fx = c ? paramaccess::effect(*c, ref.effectId) : nullptr;
    if (!fx)
        return;
    if (ref.scope == ParamScope::Effect && hasViewerHandles(fx->type))
        m_ctx.selection->setActiveEffect(fx->id);
    else if (ref.scope == ParamScope::Mask && fx->mask)
        m_ctx.selection->setActiveMask(fx->id);
}

bool InspectorPanel::hasViewerHandles(const QString& effectType)
{
    return effectType == QLatin1String(fxid::Transform)
        || effectType == QLatin1String(fxid::FeatheredCrop);
}

void InspectorPanel::setColorPicking(const ParamRef& ref, bool on)
{
    if (!m_ctx.selection)
        return;
    if (on)
        m_ctx.selection->setColorPicker({ref.clipId, ref.effectId, ref.key});
    else if (isColorPicking(ref))
        m_ctx.selection->setColorPicker({});
}

bool InspectorPanel::isColorPicking(const ParamRef& ref) const
{
    if (!m_ctx.selection)
        return false;
    const ColorPickTarget& t = m_ctx.selection->colorPicker();
    return t.isActive() && t.clipId == ref.clipId && t.effectId == ref.effectId && t.key == ref.key;
}

QColor InspectorPanel::pickColor(const QColor& initial, const QString& title)
{
    if (m_colorPicker)
        return m_colorPicker(initial, title);
    return QColorDialog::getColor(initial, this, title);
}

QList<std::pair<QString, QString>> InspectorPanel::mediaPoolPictures() const
{
    QList<std::pair<QString, QString>> out;
    if (!m_ctx.project || !m_ctx.project->mediaPool())
        return out;
    for (const MediaItem& item : m_ctx.project->mediaPool()->items()) {
        if (item.kind == MediaItemKind::File && item.info.isStillImage && !item.path.isEmpty())
            out.append({item.name, item.path});
    }
    return out;
}

QString InspectorPanel::pickFile(
    const QString& current, const QString& title, const QString& filter)
{
    if (m_filePicker)
        return m_filePicker(current, title, filter);
    return QFileDialog::getOpenFileName(this, title, current, filter);
}

// ---- Structure ----

InspectorPanel::Structure InspectorPanel::computeStructure(quint64 clipId) const
{
    Structure s;
    const TimelineData& data = m_ctx.project->timeline()->data();
    auto location = clipId ? editops::findClip(data, clipId) : std::nullopt;
    if (!location) {
        if (clipId == 0 && m_trackId != 0) {
            if (const TrackData* t = mixerops::audioTrack(data, m_trackId)) {
                s.trackId = m_trackId;
                for (const EffectInstance& fx : t->mix.effects)
                    s.trackEffectIds.append(fx.id);
            }
        }
        return s;
    }
    // A linked video + audio pair is one item (spec 24.1): the Video tab edits the video
    // member, the Audio tab the audio member, whichever of the two was clicked.
    if (location->track.type == TrackType::Audio) {
        const ClipData& a = data.track(location->track)->clips[size_t(location->clipIndex)];
        if (a.linkGroup != 0) {
            for (quint64 linked : editops::linkedClips(data, clipId)) {
                const auto l = editops::findClip(data, linked);
                if (l && l->track.type == TrackType::Video) {
                    s.audioClipId = clipId;
                    clipId = linked;
                    location = l;
                    break;
                }
            }
        }
    }
    const ClipData& c = data.track(location->track)->clips[size_t(location->clipIndex)];
    s.clipId = clipId;
    s.kind = c.kind;
    s.onVideoTrack = location->track.type == TrackType::Video;
    s.effectIds.reserve(c.effects.size());
    for (const EffectInstance& fx : c.effects) {
        s.effectIds.append(fx.id);
        if (fx.mask) // the shape buttons and rows depend on the shape type
            s.effectMasks.append((fx.id << 4) | quint64(fx.mask->shape));
    }
    if (c.kind == ClipKind::Title) {
        s.titleOrder = titlelayers::order(c);
        for (const quint64 id : s.titleOrder)
            // Visibility only: a layer's name follows its text, so a name in the structure
            // rebuilt the whole tab on every typed key (a frame of squeezed rows while typing
            // fast). refreshValues() renames the list items in place.
            s.titleLayerLabels.append(
                titlelayers::visible(c, id) ? QStringLiteral("+") : QStringLiteral("-"));
        s.titleLayer = s.titleOrder.contains(m_titleLayer) ? m_titleLayer : 0;
    }
    s.maskIds.reserve(c.masks.size());
    for (const MaskData& m : c.masks)
        s.maskIds.append(m.id);
    s.transitionClipId = clipId;
    const ClipData* transitionClip = &c;
    if (m_pinTransitionClip != 0 && m_pinTransitionClip != clipId) {
        for (quint64 linked : editops::linkedClips(data, clipId)) {
            if (linked != m_pinTransitionClip)
                continue;
            if (const ClipData* a = editops::clipById(data, linked)) {
                s.transitionClipId = linked;
                transitionClip = a;
            }
            break;
        }
    }
    // Type, alignment and overlap: a change of any of them rebuilds the Transition tab.
    const auto signature = [](const std::optional<TransitionData>& t) {
        return t ? QStringLiteral("%1 %2 %3").arg(t->type).arg(int(t->alignment)).arg(int(t->overlap))
                 : QString();
    };
    s.transitionIn = signature(transitionClip->transitionIn);
    s.transitionOut = signature(transitionClip->transitionOut);
    if (c.kind == ClipKind::Subtitle) {
        s.subtitleTrackId = data.track(location->track)->id;
        s.ownStyle = subtitles::hasOwnStyle(c);
    }
    if (location->track.type == TrackType::Audio) {
        s.audioClipId = clipId;
    } else if (s.audioClipId == 0 && c.linkGroup != 0) {
        for (quint64 linked : editops::linkedClips(data, clipId)) {
            const auto l = editops::findClip(data, linked);
            if (l && l->track.type == TrackType::Audio) {
                s.audioClipId = linked;
                break;
            }
        }
    }
    // The audio part of a linked video + audio pair has its own effect stack.
    if (s.audioClipId != 0 && s.audioClipId != s.clipId) {
        if (const ClipData* audio = editops::clipById(data, s.audioClipId)) {
            for (const EffectInstance& fx : audio->effects)
                s.audioEffectIds.append(fx.id);
        }
    }
    // The Transition tab also shows the linked partner: the audio clip of a video clip and the
    // video clip of an audio clip, as two sections (#79).
    const quint64 partner
        = s.transitionClipId != clipId ? clipId : (s.audioClipId != clipId ? s.audioClipId : 0);
    if (partner != 0 && partner != s.transitionClipId) {
        if (const ClipData* pc = editops::clipById(data, partner)) {
            s.partnerClipId = partner;
            s.partnerIn = signature(pc->transitionIn);
            s.partnerOut = signature(pc->transitionOut);
        }
    }
    return s;
}

bool InspectorPanel::deferWhileHidden()
{
    // A hidden Inspector (the other page's) would rebuild its tabs for nothing on every
    // selection change; it catches up when its page is shown. Without a shown window (unit
    // tests, headless use) panels follow at once.
    QWidget* top = window();
    if (isVisible() || !top || !top->isVisible())
        return false;
    m_stale = true;
    return true;
}

void InspectorPanel::showEvent(QShowEvent* event)
{
    PanelFrame::showEvent(event);
    if (!m_stale)
        return;
    m_stale = false;
    onSelectionChanged();
}

void InspectorPanel::onSelectionChanged()
{
    if (deferWhileHidden())
        return;
    // A selected transition shows its clip on the Transition tab (spec 13.10).
    if (const auto t = m_ctx.selection->transition()) {
        // An audio transition belongs to the audio part of a linked pair, which the panel
        // otherwise folds into its video clip: the tab shows that audio clip's transitions (#79).
        m_pinTransitionClip = t->clipId;
        inspect(t->clipId, TransitionTab);
        return;
    }
    m_pinTransitionClip = 0;
    const quint64 current = m_ctx.selection->currentClip();
    showClip(current);
    if (current != m_lastCurrent && m_clipId != 0)
        followClickedPart(current);
    m_lastCurrent = current;
}

void InspectorPanel::onTimelineChanged()
{
    if (deferWhileHidden())
        return;
    const Structure structure = computeStructure(m_clipId);
    if (structure != m_structure) {
        // A Mask effect that just came onto the clip is the one being edited: its handles show
        // in the viewer (like a mask added in the Masks section).
        quint64 newMask = 0;
        quint64 newHandles = 0;
        if (structure.clipId == m_structure.clipId) {
            if (const ClipData* now = clip(structure.clipId)) {
                for (const EffectInstance& fx : now->effects) {
                    if (hasViewerHandles(fx.type) && !m_structure.effectIds.contains(fx.id))
                        newHandles = fx.id;
                }
            }
            for (const quint64 entry : structure.effectMasks) {
                const bool known = std::any_of(m_structure.effectMasks.cbegin(),
                    m_structure.effectMasks.cend(),
                    [entry](quint64 old) { return (old >> 4) == (entry >> 4); });
                if (!known)
                    newMask = entry >> 4;
            }
        }
        m_clipId = structure.clipId;
        m_audioClipId = structure.audioClipId;
        m_structure = structure;
        rebuild();
        updateHeader();
        if (newMask && m_ctx.selection)
            m_ctx.selection->setActiveMask(newMask);
        else if (newHandles && m_ctx.selection)
            m_ctx.selection->setActiveEffect(newHandles);
    } else {
        refreshValues();
        updateHeader();
    }
}

// ---- Building ----

void InspectorPanel::clearTabs()
{
    // deleteLater: a rebuild can be triggered from a button inside a group (remove effect),
    // which must not be destroyed inside its own signal.
    for (ParamGroupBox* group : std::as_const(m_groups))
        group->hide();
    m_groups.clear();
    m_groupClip.clear();
    m_groupMeta.clear();
    m_tabPreset.clear();
    for (QScrollArea* scroll : std::as_const(m_tabScroll)) {
        if (QWidget* old = scroll->takeWidget()) {
            old->hide();
            old->deleteLater();
            m_retiredPages.append(old);
        }
    }
    m_addEffect = nullptr;
    m_retiredPages.removeIf([](const QPointer<QWidget>& page) { return page.isNull(); });
}

QVBoxLayout* InspectorPanel::tabLayout(Tab tab) const
{
    return static_cast<QVBoxLayout*>(m_tabScroll[tab]->widget()->layout());
}

void InspectorPanel::addPlaceholder(Tab tab, const QString& text)
{
    QWidget* placeholder = createPlaceholderContent(text);
    placeholder->setMinimumHeight(120);
    tabLayout(tab)->addWidget(placeholder);
}

ParamGroupBox* InspectorPanel::addGroup(
    Tab tab, const QString& key, const QString& title, quint64 clipId)
{
    auto* group = new ParamGroupBox(title);
    group->setCollapsed(m_collapsed.value(key, false));
    connect(group, &ParamGroupBox::collapsedChanged, this,
        [this, key](bool collapsed) { m_collapsed.insert(key, collapsed); });
    tabLayout(tab)->addWidget(group);
    m_groups.append(group);
    m_groupClip.append(clipId);
    GroupMeta meta;
    meta.tab = tab;
    m_groupMeta.append(meta);
    return group;
}

void InspectorPanel::addDescriptorGroup(
    Tab tab, const EffectDescriptor& desc, ParamScope scope, quint64 clipId, quint64 effectId)
{
    ParamGroupBox* group = addGroup(tab, desc.id, desc.name, clipId);
    m_groupMeta.last().descriptorId = desc.id;
    m_groupMeta.last().scope = scope;
    m_groupMeta.last().effectId = effectId;
    attachHelp(group, desc.id, desc.name);
    if (desc.id == QLatin1String(groups::AudioEq)) {
        // The graphical editor sits above the number rows (which stay).
        auto* eq = new ClipEqEditor(*this, clipId);
        group->addWidgetRow({}, eq);
        group->addHeaderRefresh([eq](const ClipData& c) { eq->refresh(c); });
    }
    for (const ParamDescriptor& p : desc.params)
        group->addParam(ParamRef {clipId, scope, effectId, p.key}, p, *this);
    addSectionKeyframeButton(group, desc, scope, clipId, effectId);
    // Resolve keeps these two as fixed sections; "Move to Effects" turns one into an effect.
    if (tab == VideoTab && scope == ParamScope::Transform && clipId == m_clipId) {
        if (desc.id == QLatin1String(groups::Transform))
            addMoveToEffects(group, movetoeffects::Section::Transform);
        else if (desc.id == QLatin1String(groups::Cropping))
            addMoveToEffects(group, movetoeffects::Section::Cropping);
    }
    if (tab == VideoTab && desc.id == QLatin1String(groups::Transform) && m_ctx.actions
        && (clip(clipId) && (clip(clipId)->kind == ClipKind::Media
               || clip(clipId)->kind == ClipKind::Nested))) {
        auto* reframe = new QPushButton(tr("Smart Reframe..."));
        reframe->setObjectName(QStringLiteral("InspectorSmartReframe"));
        QAction* action = m_ctx.actions->action(QStringLiteral("clip.smart_reframe"));
        connect(reframe, &QPushButton::clicked, action, &QAction::trigger);
        group->addWidgetRow(QString(), reframe);
    }
    addGroupPresetButton(int(m_groups.size()) - 1);
    QToolButton* reset = group->addHeaderButton(InspectorGlyph::Reset, tr("Reset all"));
    connect(reset, &QToolButton::clicked, this, [this, group, clipId, name = desc.name] {
        QVector<std::pair<ParamRef, ParamDescriptor>> params;
        for (const ParamRow* row : group->rows())
            params.append({row->ref(), row->descriptor()});
        editClip(tr("Reset %1").arg(name), clipId, [params](ClipData& c) {
            for (const auto& [ref, desc] : params)
                paramaccess::reset(c, ref, desc);
        });
    });
}

void InspectorPanel::attachHelp(ParamGroupBox* group, const QString& effectId, const QString& name)
{
    if (effectId.isEmpty())
        return;
    const QString key = QStringLiteral("effect:") + effectId;
    guide::setHelpContext(group, key);
    if (guide::HelpButton* help = guide::createHelpButton(key))
        group->addHeaderWidget(help);
    if (QAction* howTo = guide::createHowToAction(key, name, group))
        group->addHeaderMenuAction(howTo);
}

void InspectorPanel::addSectionKeyframeButton(ParamGroupBox* group, const EffectDescriptor& desc,
    ParamScope scope, quint64 clipId, quint64 effectId)
{
    // Spec 15.13: one diamond in the section header keys every animatable parameter of the
    // section at once (filled when all of them have a key at the playhead).
    QVector<ParamDescriptor> params;
    for (const ParamDescriptor& p : desc.params) {
        if (p.isScalar() && p.animatable)
            params.append(p);
    }
    if (params.isEmpty() || scope == ParamScope::SolidColor)
        return;
    auto* diamond = new KeyframeButton;
    diamond->setObjectName(QStringLiteral("keyframe-section:") + desc.id);
    diamond->setToolTip(tr("Add or remove keyframes of every %1 parameter").arg(desc.name));
    group->addHeaderWidget(diamond);
    connect(diamond, &KeyframeButton::clicked, this, [this, params, scope, clipId, effectId, desc] {
        const ClipData* c = clip(clipId);
        if (!c)
            return;
        const int64_t frame = localFrame(clipId);
        bool allOnKey = true;
        for (const ParamDescriptor& p : params) {
            const AnimatedValue* v
                = paramaccess::animated(*c, ParamRef {clipId, scope, effectId, p.key});
            allOnKey = allOnKey && v && v->hasKeyAt(frame);
        }
        editClip(allOnKey ? tr("Remove %1 Keyframes").arg(desc.name)
                          : tr("Add %1 Keyframes").arg(desc.name),
            clipId, [&](ClipData& target) {
                ParamSet* set
                    = paramaccess::paramSet(target, ParamRef {clipId, scope, effectId, {}});
                if (!set)
                    return;
                for (const ParamDescriptor& p : params) {
                    AnimatedValue& v = set->animated(p.key, p.def);
                    if (allOnKey)
                        v.removeKey(frame);
                    else if (!v.hasKeyAt(frame))
                        v.setKey(frame, v.valueAt(frame));
                }
            });
    });
    group->setHeaderRefresh([this, diamond, params, scope, clipId, effectId](const ClipData& c) {
        const int64_t playhead = m_ctx.project->timeline()->playhead();
        const int64_t frame = c.localFrame(playhead);
        bool any = false;
        bool all = true;
        for (const ParamDescriptor& p : params) {
            const AnimatedValue* v
                = paramaccess::animated(c, ParamRef {clipId, scope, effectId, p.key});
            any = any || (v && v->isAnimated());
            all = all && v && v->hasKeyAt(frame);
        }
        using S = KeyframeButton::State;
        diamond->setState(all ? S::OnKey : (any ? S::Animated : S::NotAnimated));
        diamond->setEnabled(c.contains(playhead));
    });
}

void InspectorPanel::rebuild()
{
    ++m_rebuildCount;
    QVector<int> scrollPositions;
    for (QScrollArea* scroll : std::as_const(m_tabScroll))
        scrollPositions.append(scroll->verticalScrollBar()->value());
    // Typing in the first line of a title text renames its layer and so rebuilds the tab on
    // every key: the text field being typed in keeps the focus and its cursor.
    QString typingIn;
    int cursorAt = 0;
    int anchorAt = 0;
    if (QWidget* focus = QApplication::focusWidget(); focus && isAncestorOf(focus)) {
        if (auto* text = qobject_cast<QPlainTextEdit*>(focus)) {
            typingIn = text->objectName();
            cursorAt = text->textCursor().position();
            anchorAt = text->textCursor().anchor();
        } else if (auto* line = qobject_cast<QLineEdit*>(focus)) {
            typingIn = line->objectName();
            cursorAt = line->cursorPosition();
            anchorAt = cursorAt;
        }
    }
    clearTabs();
    for (QScrollArea* scroll : std::as_const(m_tabScroll)) {
        auto* page = new QWidget;
        page->setObjectName(QStringLiteral("InspectorTabPage"));
        page->setAttribute(Qt::WA_StyledBackground);
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(kTabMargin, kTabMargin, kTabMargin, kTabMargin);
        layout->setSpacing(kGroupSpacing);
        scroll->setWidget(page);
    }

    const ClipData* c = clip(m_clipId);
    const ClipData* trackFx = !c && m_trackId ? clip(trackFxClipId(m_trackId)) : nullptr;
    if (trackFx) {
        // Track mode: the track's effect slots on the Effects tab, the others as for no clip.
        const QString hint = tr("Select a clip on the timeline to see and animate its properties.");
        for (int tab = 0; tab < kTabCount; ++tab) {
            if (tab != EffectsTab)
                addPlaceholder(Tab(tab), hint);
        }
        buildEffectSection(*trackFx, trackFxClipId(m_trackId), EffectCategory::AudioEffect, {});
    } else if (!c) {
        const QString hint = tr("Select a clip on the timeline to see and animate its properties.");
        for (int tab = 0; tab < kTabCount; ++tab)
            addPlaceholder(Tab(tab), hint);
    } else {
        const EffectRegistry& registry = EffectRegistry::instance();
        m_tabs->setTabText(
            TitleTab, c->kind == ClipKind::Subtitle ? tr("Captions") : tabName(TitleTab));
        if (c->kind == ClipKind::Subtitle) {
            buildCaptionsTab(*c);
        } else if (m_structure.onVideoTrack) {
            if (c->kind == ClipKind::Generator) {
                if (const EffectDescriptor* d = registry.find(c->generator))
                    addDescriptorGroup(VideoTab, *d, ParamScope::Title, m_clipId);
            }
            if (c->kind == ClipKind::Solid) {
                if (const EffectDescriptor* d = registry.find(QStringLiteral("solid_color")))
                    addDescriptorGroup(VideoTab, *d, ParamScope::SolidColor, m_clipId);
            }
            // Resolve's order: Transform, Cropping, Dynamic Zoom, Composite, Speed Change,
            // Retime and Scaling (then our Masks).
            for (const char* id : {groups::Transform, groups::Cropping}) {
                if (const EffectDescriptor* d = registry.find(QLatin1String(id)))
                    addDescriptorGroup(VideoTab, *d, ParamScope::Transform, m_clipId);
            }
            buildDynamicZoomSection(m_clipId);
            if (const EffectDescriptor* d = registry.find(QLatin1String(groups::Composite)))
                addDescriptorGroup(VideoTab, *d, ParamScope::Transform, m_clipId);
            if (c->kind == ClipKind::Media || c->kind == ClipKind::Nested)
                buildSpeedSections(*c);
            buildMasksSection(*c);
        } else {
            addPlaceholder(VideoTab, tr("Audio clips have no video properties."));
        }
        // Audio tab
        if (m_audioClipId) {
            for (const char* id : {groups::Audio, groups::AudioEq}) {
                if (const EffectDescriptor* d = registry.find(QLatin1String(id)))
                    addDescriptorGroup(AudioTab, *d, ParamScope::Audio, m_audioClipId);
            }
            if (const ClipData* sound = clip(m_audioClipId); sound
                && (sound->kind == ClipKind::Media || sound->kind == ClipKind::Nested))
                buildSpeedChange(*sound, AudioTab);
            buildVoiceIsolationSection(m_audioClipId);
        } else {
            addPlaceholder(AudioTab, tr("This clip has no audio."));
        }
        if (c->kind != ClipKind::Subtitle)
            buildEffectsTab(*c);
        // Title tab
        if (c->kind == ClipKind::Subtitle) {
            // built by buildCaptionsTab()
        } else if (c->kind == ClipKind::Title) {
            // The layer list, then the controls of the selected layer: the clip's preset
            // (Left Lower Third, Scroll, ...) or Text for the first layer and Text layers,
            // Shape for a shape layer.
            buildTitleLayersSection(*c);
            const quint64 layer = m_structure.titleLayer;
            if (titlelayers::kind(*c, layer) == TitleLayerKind::Shape) {
                if (const EffectDescriptor* d
                    = registry.find(QLatin1String(titlelayers::kShapeDescriptorId))) {
                    EffectDescriptor shape = *d;
                    shape.name = titlelayers::displayName(*c, layer);
                    addDescriptorGroup(TitleTab, shape, ParamScope::TitleLayer, m_clipId, layer);
                }
            } else if (const EffectDescriptor* d = titles::descriptorOf(*c)) {
                if (layer == titlelayers::kBaseId) {
                    addDescriptorGroup(TitleTab, *d, ParamScope::Title, m_clipId);
                } else {
                    EffectDescriptor text = *d;
                    text.name = titlelayers::displayName(*c, layer);
                    addDescriptorGroup(TitleTab, text, ParamScope::TitleLayer, m_clipId, layer);
                }
            }
        } else {
            addPlaceholder(TitleTab,
                tr("Not a title clip. Double-click a title in the Effects library to add one."));
        }
        if (c->kind == ClipKind::Subtitle)
            addPlaceholder(TransitionTab, tr("Subtitle clips have no transitions."));
        else if (const ClipData* tc = clip(m_structure.transitionClipId ? m_structure.transitionClipId
                                                                         : m_clipId)) {
            const quint64 mainId = tc == c ? m_clipId : m_structure.transitionClipId;
            const ClipData* pc = clip(m_structure.partnerClipId);
            if (!pc) {
                buildTransitionTab(*tc, mainId);
            } else {
                // Video Transitions section first, then Audio Transitions.
                const bool mainIsVideo = trackTypeOfClip(mainId) == TrackType::Video;
                buildTransitionTab(mainIsVideo ? *tc : *pc, mainIsVideo ? mainId : m_structure.partnerClipId, true);
                buildTransitionTab(mainIsVideo ? *pc : *tc, mainIsVideo ? m_structure.partnerClipId : mainId, true);
            }
        }
    }
    for (int tab = 0; tab < kTabCount; ++tab)
        tabLayout(Tab(tab))->addStretch(1);
    addTabPresetButtons();

    refreshValues();
    // Restore the scroll positions once the new pages have a size.
    for (int i = 0; i < m_tabScroll.size(); ++i)
        m_tabScroll[i]->verticalScrollBar()->setValue(scrollPositions[i]);
    if (!typingIn.isEmpty()) {
        QWidget* again = findChild<QWidget*>(typingIn);
        if (auto* text = qobject_cast<QPlainTextEdit*>(again)) {
            text->setFocus(Qt::OtherFocusReason);
            QTextCursor cursor = text->textCursor();
            cursor.setPosition(std::min(anchorAt, int(text->toPlainText().size())));
            cursor.setPosition(
                std::min(cursorAt, int(text->toPlainText().size())), QTextCursor::KeepAnchor);
            text->setTextCursor(cursor);
        } else if (auto* line = qobject_cast<QLineEdit*>(again)) {
            line->setFocus(Qt::OtherFocusReason);
            line->setCursorPosition(cursorAt);
        }
    }
}

void InspectorPanel::buildCaptionsTab(const ClipData& c)
{
    // Like Resolve's subtitle inspector: the caption (text + whether it has its own style),
    // its style when it does, and the default style of its track (every caption without a
    // custom style follows it).
    const EffectRegistry& registry = EffectRegistry::instance();
    addPlaceholder(VideoTab, tr("Subtitle clips are drawn over the picture; see Captions."));
    addPlaceholder(EffectsTab, tr("Subtitle clips have no effects."));
    if (const EffectDescriptor* d = registry.find(subtitles::CaptionGroup))
        addDescriptorGroup(TitleTab, *d, ParamScope::Title, m_clipId);
    const EffectDescriptor* style = registry.find(subtitles::StyleGroup);
    if (!style)
        return;
    if (subtitles::hasOwnStyle(c)) {
        EffectDescriptor own = *style;
        own.name = tr("Caption Style");
        addDescriptorGroup(TitleTab, own, ParamScope::Title, m_clipId);
        if (const EffectDescriptor* anim = registry.find(subtitles::AnimGroup)) {
            EffectDescriptor ownAnim = *anim;
            ownAnim.name = tr("Caption Animation");
            addDescriptorGroup(TitleTab, ownAnim, ParamScope::Title, m_clipId);
        }
    }
    const auto loc = editops::findClip(m_ctx.project->timeline()->data(), m_clipId);
    if (!loc)
        return;
    const TrackData* track = m_ctx.project->timeline()->data().track(loc->track);
    EffectDescriptor trackStyle = *style;
    trackStyle.name = tr("Track Style (%1)").arg(trackDisplayName(*track, loc->track.index));
    addDescriptorGroup(TitleTab, trackStyle, ParamScope::Title, trackStyleClipId(track->id));
    if (const EffectDescriptor* anim = registry.find(subtitles::AnimGroup)) {
        EffectDescriptor trackAnim = *anim;
        trackAnim.name = tr("Track Animation (%1)").arg(trackDisplayName(*track, loc->track.index));
        addDescriptorGroup(TitleTab, trackAnim, ParamScope::Title, trackStyleClipId(track->id));
    }
}

void InspectorPanel::buildEffectsTab(const ClipData& c)
{
    // A linked video + audio pair shows two stacks, as Resolve separates the video effects
    // from the audio effects: the video clip's, then the audio clip's (spec 52.2).
    const bool pair = m_structure.onVideoTrack && m_audioClipId != 0 && m_audioClipId != m_clipId;
    const ClipData* audio = pair ? clip(m_audioClipId) : nullptr;
    if (!audio) {
        buildEffectSection(c, m_clipId,
            m_structure.onVideoTrack ? EffectCategory::VideoEffect : EffectCategory::AudioEffect,
            {});
        return;
    }
    buildEffectSection(c, m_clipId, EffectCategory::VideoEffect, tr("Video Effects"));
    buildEffectSection(*audio, m_audioClipId, EffectCategory::AudioEffect, tr("Audio Effects"));
}

void InspectorPanel::buildEffectSection(
    const ClipData& c, quint64 clipId, EffectCategory category, const QString& heading)
{
    const EffectRegistry& registry = EffectRegistry::instance();

    // Toolbar: "Add Effect" menu with every effect that fits this clip's track.
    auto* bar = new QWidget;
    auto* barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(8, 6, 8, 6);
    if (!heading.isEmpty()) {
        auto* label = new QLabel(heading, bar);
        label->setFont(uifonts::font(uifonts::Role::Emphasis, label->font()));
        barLayout->addWidget(label);
    }
    constexpr int kAddEffectRows = 10; // fewest matches listed while searching
    auto* addEffect = new QToolButton(bar);
    if (!m_addEffect)
        m_addEffect = addEffect; // the first (or only) one
    addEffect->setText(tr("Add Effect"));
    addEffect->setIcon(inspectorGlyph(InspectorGlyph::Add));
    addEffect->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    addEffect->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(addEffect);
    const QVector<const EffectDescriptor*> effects = registry.byCategory(category);
    auto addEntry = [&](QMenu* into, const EffectDescriptor* d) {
        const QString id = d->id;
        return into->addAction(d->name, this,
            [this, id, clipId] {
                if (isTrackFxId(clipId)) {
                    addTrackEffect(clipId & ~kTrackFxBit, id);
                    return;
                }
                // With several clips selected the effect goes onto all of them (1.8.1).
                const QVector<quint64> selected
                    = m_ctx.selection ? m_ctx.selection->clips() : QVector<quint64> {};
                effectactions::applyEffect(
                    *m_ctx.project, effectactions::effectTargets(*m_ctx.project, selected, clipId), id);
            });
    };
    // A search field on top: type part of a name (or of its folder or description) and the
    // folders give way to a flat list of the matches; Enter adds the first one.
    auto* search = new QLineEdit;
    search->setObjectName(QStringLiteral("add-effect-search"));
    search->setPlaceholderText(tr("Search effects"));
    search->setClearButtonEnabled(true);
    auto* searchHolder = new QWidget;
    auto* searchLayout = new QHBoxLayout(searchHolder);
    searchLayout->setContentsMargins(6, 4, 6, 4);
    searchLayout->addWidget(search);
    auto* searchAction = new QWidgetAction(menu);
    searchAction->setDefaultWidget(searchHolder);
    menu->addAction(searchAction);
    menu->addSeparator();
    QList<QAction*> folders;
    // One submenu per library folder (Blur, Color, Key, ...), like the Effects library.
    for (const QString& group : registry.groups(category)) {
        QMenu* sub = menu->addMenu(EffectRegistry::groupName(group));
        folders.append(sub->menuAction());
        for (const EffectDescriptor* d : effects) {
            if (d->group == group)
                addEntry(sub, d);
        }
    }
    struct Match
    {
        QAction* action;
        QString text; ///< name, folder and description, lower case
        QString name; ///< the effect name, lower case
        bool inFolder; ///< a hidden flat copy of an entry in a folder submenu
    };
    QVector<Match> flat;
    // Effects outside a folder are listed once and stay visible while they match; the others get
    // a hidden flat copy named with their folder.
    for (const EffectDescriptor* d : effects) {
        QAction* a = addEntry(menu, d);
        if (!d->group.isEmpty()) {
            a->setText(tr("%1  (%2)").arg(d->name, EffectRegistry::groupName(d->group)));
            a->setVisible(false);
        }
        flat.append({a,
            (d->name + QLatin1Char(' ') + EffectRegistry::groupName(d->group) + QLatin1Char(' ')
                + d->description)
                .toLower(),
            d->name.toLower(), !d->group.isEmpty()});
    }
    auto* noMatch = menu->addAction(tr("No effect matches"));
    noMatch->setEnabled(false);
    noMatch->setVisible(false);
    // Rows the menu has room for while it is open: its size is fixed when it opens, so typing
    // never resizes it (a popup that grows or shrinks is moved by the window system, which made
    // the whole menu jump up while typing). Matches beyond the room are not listed.
    auto rows = std::make_shared<int>(kAddEffectRows);
    auto filter = [=](const QString& text) {
        const QStringList words = text.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (QAction* f : folders)
            f->setVisible(words.isEmpty());
        // Matches by name come first (names starting with the first word before the others),
        // then matches found only in the folder or the description.
        auto rank = [&](const Match& m) {
            if (words.isEmpty())
                return 0;
            bool inName = true;
            for (const QString& w : words)
                inName = inName && m.name.contains(w);
            return inName ? (m.name.startsWith(words.first()) ? 0 : 1) : 2;
        };
        QVector<int> order(flat.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(),
            [&](int a, int b) { return rank(flat[a]) < rank(flat[b]); });
        for (int i : order) {
            menu->removeAction(flat[i].action);
            menu->insertAction(noMatch, flat[i].action);
        }
        int shown = 0;
        for (int i : order) {
            const Match& m = flat[i];
            bool hit = true;
            for (const QString& w : words)
                hit = hit && m.text.contains(w);
            if (words.isEmpty()) {
                m.action->setVisible(!m.inFolder);
                continue;
            }
            hit = hit && shown < *rows;
            m.action->setVisible(hit);
            shown += hit ? 1 : 0;
        }
        noMatch->setVisible(!words.isEmpty() && shown == 0);
    };
    connect(search, &QLineEdit::textChanged, menu, filter);
    connect(search, &QLineEdit::returnPressed, menu, [=] {
        // The first match listed (the list is ranked, best first).
        QAction* best = nullptr;
        for (QAction* a : menu->actions()) {
            if (a->isVisible() && a != noMatch && a != searchAction && !a->isSeparator()
                && !folders.contains(a) && a->isEnabled()) {
                best = a;
                break;
            }
        }
        if (best) {
            menu->close();
            best->trigger();
        }
    });
    connect(menu, &QMenu::aboutToShow, search, [=] {
        search->blockSignals(true);
        search->clear();
        search->blockSignals(false);
        // Measure with the folders listed (the height of one row and of the search field part);
        // the widest search match widens it by its extra text. Never measured with every entry
        // shown: a list taller than the screen makes QMenu lay it out in columns, so the menu
        // came out as wide as the window with the submenu arrows off their column.
        menu->setMinimumSize(0, 0);
        menu->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        filter(QString());
        const QSize base = menu->sizeHint();
        const QFontMetrics fm(menu->font());
        int listedText = 0;
        for (const QAction* a : menu->actions()) {
            if (a->isVisible() && a != searchAction && !a->isSeparator())
                listedText = std::max(listedText, fm.horizontalAdvance(a->text()));
        }
        int matchText = 0;
        for (const Match& m : flat)
            matchText = std::max(matchText, fm.horizontalAdvance(m.action->text()));
        const int width = std::min(base.width() + std::max(0, matchText - listedText),
            std::max(base.width(), 40 * fm.averageCharWidth() + 60));
        int listed = int(folders.size());
        for (const Match& m : flat)
            listed += m.inFolder ? 0 : 1;
        const QAction* first = !folders.isEmpty() ? folders.first() : nullptr;
        for (const Match& m : flat) {
            if (!first && m.action->isVisible())
                first = m.action;
        }
        const int row = first ? menu->actionGeometry(const_cast<QAction*>(first)).height() : 0;
        // Search fills the rows the folders take, so the menu has no empty space below them.
        *rows = std::max(kAddEffectRows, listed);
        if (row > 0)
            menu->setFixedSize(std::max(width, base.width()),
                base.height() + (*rows - listed) * row);
        QTimer::singleShot(0, search, [search] { search->setFocus(Qt::PopupFocusReason); });
    });
    addEffect->setMenu(menu);
    addEffect->setEnabled(!effects.isEmpty());
    barLayout->addWidget(addEffect);
    barLayout->addStretch(1);
    tabLayout(EffectsTab)->addWidget(bar);

    if (c.effects.isEmpty()) {
        addPlaceholder(EffectsTab,
            isTrackFxId(clipId)
                ? tr("No effects on this track.\nDrag one from the Effects library or use "
                     "Add Effect.")
                : tr("No effects on this clip.\nDrag one from the Effects library or use Add "
                     "Effect."));
        return;
    }
    for (int i = 0; i < c.effects.size(); ++i) {
        const EffectInstance& fx = c.effects[i];
        const EffectDescriptor* d = registry.find(fx.type);
        const QString key = QStringLiteral("fx:%1").arg(fx.id);
        ParamGroupBox* group = addGroup(EffectsTab, key, d ? d->name : fx.type, clipId);
        const quint64 effectId = fx.id;
        m_groupMeta.last().scope = ParamScope::Effect;
        m_groupMeta.last().effectId = effectId;
        m_groupMeta.last().descriptorId = fx.type;

        QCheckBox* enable = group->addEnableToggle();
        attachHelp(group, fx.type, d ? d->name : fx.type);
        connect(enable, &QCheckBox::clicked, this, [this, clipId, effectId](bool on) {
            editClip(on ? tr("Enable Effect") : tr("Disable Effect"), clipId,
                [effectId, on](ClipData& cd) {
                    if (EffectInstance* e = paramaccess::effect(cd, effectId))
                        e->enabled = on;
                });
        });
        group->setHeaderRefresh([enable, effectId](const ClipData& cd) {
            const EffectInstance* e = paramaccess::effect(cd, effectId);
            const bool on = e && e->enabled;
            if (enable->isChecked() != on)
                enable->setChecked(on);
        });
        if (!isTrackFxId(clipId))
            addGroupPresetButton(int(m_groups.size()) - 1);
        QToolButton* up = group->addHeaderButton(InspectorGlyph::MoveUp, tr("Move up"));
        QToolButton* down = group->addHeaderButton(InspectorGlyph::MoveDown, tr("Move down"));
        QToolButton* remove = group->addHeaderButton(InspectorGlyph::Remove, tr("Remove effect"));
        up->setEnabled(i > 0);
        down->setEnabled(i + 1 < c.effects.size());
        connect(up, &QToolButton::clicked, this,
            [this, clipId, effectId] { moveEffect(clipId, effectId, -1); });
        connect(down, &QToolButton::clicked, this,
            [this, clipId, effectId] { moveEffect(clipId, effectId, +1); });
        connect(remove, &QToolButton::clicked, this,
            [this, clipId, effectId] { removeEffect(clipId, effectId); });
        if (hasViewerHandles(fx.type) && clipId == m_clipId) {
            // Handles in the viewer, like the Inspector Transform and Cropping sections.
            QToolButton* edit
                = group->addHeaderButton(InspectorGlyph::EditOnScreen, tr("Edit in the viewer"));
            edit->setObjectName(QStringLiteral("effect-edit:%1").arg(effectId));
            edit->setCheckable(true);
            connect(edit, &QToolButton::clicked, this, [this, effectId](bool on) {
                if (m_ctx.selection)
                    m_ctx.selection->setActiveEffect(on ? effectId : 0);
            });
            group->addHeaderRefresh([this, edit, effectId](const ClipData&) {
                const bool active = m_ctx.selection && m_ctx.selection->activeEffect() == effectId;
                if (edit->isChecked() != active)
                    edit->setChecked(active);
            });
        }

        if (!d || d->unavailable) {
            // A plugin effect whose plugin is missing, disabled or broken: its settings stay in
            // the project, the effect is skipped when rendering (bypass).
            const bool plugin = fx.type.startsWith(QLatin1String("plugin:"))
                || fx.type.startsWith(QLatin1String("ofx:"))
                || plugins::AudioPluginRegistry::isPluginType(fx.type);
            group->addWidgetRow({},
                createPlaceholderContent(plugin
                        ? tr("Missing plugin: “%1” is not installed or not enabled. The effect is "
                             "bypassed and its settings are kept.")
                              .arg(fx.type)
                        : tr("Unknown effect type “%1”.").arg(fx.type)));
            continue;
        }
        buildPluginWindowRow(group, fx, clipId);
        buildLensControls(group, fx, clipId); // camera and lens come first
        for (const ParamDescriptor& p : d->params) {
            if (!p.hidden)
                group->addParam(ParamRef {clipId, ParamScope::Effect, effectId, p.key}, p, *this);
        }
        buildTrackingControls(group, fx, clipId);
        buildBackgroundRemovalControls(group, fx, clipId);
        buildDepthControls(group, fx, clipId);
        buildObjectRemovalControls(group, fx, clipId);
        buildNoiseReductionControls(group, fx, clipId);
        buildAudioCurve(group, fx);
        if (fx.mask && clipId == m_clipId)
            buildMaskEffectControls(group, c, fx);
    }
}

void InspectorPanel::buildPluginWindowRow(
    ParamGroupBox* group, const EffectInstance& fx, quint64 clipId)
{
    if (!PluginWindows::hasWindow(fx.type))
        return;
    auto* open = new QPushButton(tr("Open Plugin Window"));
    open->setObjectName(QStringLiteral("plugin-window:%1").arg(fx.id));
    const quint64 effectId = fx.id;
    connect(open, &QPushButton::clicked, this, [this, clipId, effectId] {
        const auto find = [this, clipId, effectId]() -> std::optional<EffectInstance> {
            if (const ClipData* c = clip(clipId)) {
                for (const EffectInstance& e : c->effects) {
                    if (e.id == effectId)
                        return e;
                }
            }
            return std::nullopt;
        };
        const std::optional<EffectInstance> effect = find();
        if (!effect)
            return;
        PluginWindows::Access access;
        access.read = find;
        access.write = [this, clipId, effectId](const std::function<void(EffectInstance&)>& fn) {
            modifyClip(clipId, [&](ClipData& c) {
                for (EffectInstance& e : c.effects) {
                    if (e.id == effectId)
                        fn(e);
                }
            });
        };
        access.beginEdit = [this] { beginParamEdit(tr("Plugin Window")); };
        access.endEdit = [this] { endParamEdit(); };
        m_pluginWindows->open(clipId, *effect, access);
    });
    group->addWidgetRow({}, open);
}

void InspectorPanel::moveEffect(quint64 clipId, quint64 effectId, int delta)
{
    editClip(tr("Reorder Effects"), clipId, [effectId, delta](ClipData& c) {
        for (int i = 0; i < c.effects.size(); ++i) {
            if (c.effects[i].id != effectId)
                continue;
            const int target = i + delta;
            if (target >= 0 && target < c.effects.size())
                c.effects.move(i, target);
            return;
        }
    });
}

bool InspectorPanel::addTrackEffect(quint64 trackId, const QString& descriptorId)
{
    quint64 added = 0;
    m_ctx.project->beginEdit(tr("Add Audio Effect"));
    added = mixerops::addTrackEffect(
        m_ctx.project->timeline()->mutableData(), trackId, descriptorId);
    if (added) {
        m_ctx.project->endEdit();
    } else {
        m_ctx.project->cancelEdit();
    }
    return added != 0;
}

void InspectorPanel::removeEffect(quint64 clipId, quint64 effectId)
{
    editClip(tr("Remove Effect"), clipId, [effectId](ClipData& c) {
        c.effects.removeIf([effectId](const EffectInstance& fx) { return fx.id == effectId; });
    });
}

TrackType InspectorPanel::trackTypeOfClip(quint64 clipId) const
{
    const auto loc = editops::findClip(m_ctx.project->timeline()->data(), clipId);
    return loc ? loc->track.type : TrackType::Video;
}

void InspectorPanel::buildTransitionTab(const ClipData& c, quint64 clipId, bool pair)
{
    // The category's name with its preset button: In and Out as one preset (spec 344).
    const bool audio = trackTypeOfClip(clipId) == TrackType::Audio;
    auto* row = new QWidget;
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(8, 6, 6, 2);
    auto* heading = new QLabel(audio ? tr("Audio Transitions") : tr("Video Transitions"));
    heading->setObjectName(QStringLiteral("TransitionSection"));
    heading->setFont(kk::uifonts::font(kk::uifonts::Role::Emphasis, heading->font()));
    rowLayout->addWidget(heading, 1);
    if ((clipId & (kTrackStyleBit | kTrackFxBit)) == 0) {
        PresetScope scope;
        scope.level = inspectorpresets::Level::Category;
        scope.sectionClip = clipId;
        QToolButton* button = makePresetButton(row, scope,
            tr("Presets for %1: save In and Out together, or apply a saved set").arg(heading->text()));
        button->setObjectName(QStringLiteral("TransitionSectionPreset"));
        rowLayout->addWidget(button);
    }
    tabLayout(TransitionTab)->addWidget(row);
    if (!c.transitionIn && !c.transitionOut && !pair) {
        addPlaceholder(TransitionTab,
            tr("No transitions on this clip.\nDrag one from the Effects library onto the "
               "clip, or add one here."));
    }
    if (c.transitionIn)
        addTransitionGroup(c, clipId, true);
    if (c.transitionOut)
        addTransitionGroup(c, clipId, false);

    // Buttons for the missing ends.
    auto* bar = new QWidget;
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(8, 6, 8, 6);
    const QString defaultId
        = effectactions::defaultTransitionId(*m_ctx.project, trackTypeOfClip(clipId));
    if (!c.transitionIn) {
        auto* addIn = new QPushButton(inspectorGlyph(InspectorGlyph::Add), tr("Transition In"));
        connect(addIn, &QPushButton::clicked, this, [this, clipId, defaultId] {
            effectactions::applyTransition(*m_ctx.project, clipId, defaultId, true);
        });
        layout->addWidget(addIn);
    }
    if (!c.transitionOut) {
        auto* addOut = new QPushButton(inspectorGlyph(InspectorGlyph::Add), tr("Transition Out"));
        connect(addOut, &QPushButton::clicked, this, [this, clipId, defaultId] {
            effectactions::applyTransition(*m_ctx.project, clipId, defaultId, false);
        });
        layout->addWidget(addOut);
    }
    layout->addStretch(1);
    if (!c.transitionIn || !c.transitionOut)
        tabLayout(TransitionTab)->addWidget(bar);
    else
        delete bar;
}

void InspectorPanel::addTransitionGroup(const ClipData& c, quint64 clipId, bool atHead)
{
    const EffectRegistry& registry = EffectRegistry::instance();
    const TransitionData& t = atHead ? *c.transitionIn : *c.transitionOut;
    const ParamScope scope = atHead ? ParamScope::TransitionIn : ParamScope::TransitionOut;
    const bool audioClip = trackTypeOfClip(clipId) == TrackType::Audio;
    ParamGroupBox* group = addGroup(TransitionTab,
        QStringLiteral("transition.%1%2").arg(audioClip ? "audio." : "", atHead ? "in" : "out"),
        atHead ? tr("Transition In") : tr("Transition Out"), clipId);
    m_groupMeta.last().scope = scope;
    m_groupMeta.last().descriptorId = QStringLiteral("transition");
    if (const EffectDescriptor* d = registry.find(t.type))
        attachHelp(group, d->id, d->name);
    addGroupPresetButton(int(m_groups.size()) - 1);
    QToolButton* remove = group->addHeaderButton(InspectorGlyph::Remove, tr("Remove transition"));
    connect(remove, &QToolButton::clicked, this, [this, clipId, atHead] {
        effectactions::removeTransition(*m_ctx.project, clipId, atHead);
    });

    // Type: switching keeps the length (applyTransition with duration < 1).
    auto* type = new QComboBox;
    type->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    type->setMinimumContentsLength(6);
    // The transitions of the clip's track kind: video transitions on video clips, audio
    // transitions on audio clips. An audio clip still holding a video id (older projects)
    // plays the +3 dB crossfade, so that entry is shown.
    const TrackType trackType = trackTypeOfClip(clipId);
    const EffectCategory category = trackType == TrackType::Audio ? EffectCategory::AudioTransition
                                                                  : EffectCategory::Transition;
    for (const EffectDescriptor* d : registry.byCategory(category))
        type->addItem(d->name, d->id);
    int current = type->findData(t.type);
    if (current < 0 && category == EffectCategory::AudioTransition)
        current = type->findData(audiotransitions::defaultId());
    type->setCurrentIndex(current);
    // About sixty names: typing narrows the list to the names that contain the text, like the
    // search of the Add Effect menu (spec 89.15).
    type->setObjectName(QStringLiteral("TransitionType"));
    type->setEditable(true);
    type->setInsertPolicy(QComboBox::NoInsert);
    type->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    if (auto* completer = type->completer()) {
        completer->setFilterMode(Qt::MatchContains);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setCompletionMode(QCompleter::PopupCompletion);
    }
    type->lineEdit()->setPlaceholderText(tr("Search transitions"));
    connect(type->lineEdit(), &QLineEdit::editingFinished, type, [type, current] {
        // Text that names no transition goes back to the current one.
        if (type->findText(type->currentText(), Qt::MatchFixedString) < 0)
            type->setCurrentIndex(current);
    });
    connect(type, &QComboBox::activated, this, [this, type, clipId, atHead](int index) {
        effectactions::applyTransition(
            *m_ctx.project, clipId, type->itemData(index).toString(), atHead);
    });
    group->addWidgetRow(tr("Type"), type);

    // Alignment on the cut: Centre / Start / End (only meaningful between two clips; a fade
    // at a free end keeps its place).
    auto* alignment = new QComboBox;
    alignment->addItem(tr("Center on Edit"), int(TransitionAlignment::Centre));
    alignment->addItem(tr("Start on Edit"), int(TransitionAlignment::StartOnCut));
    alignment->addItem(tr("End on Edit"), int(TransitionAlignment::EndOnCut));
    alignment->setCurrentIndex(alignment->findData(int(t.alignment)));
    const int before = alignment->currentIndex();
    connect(alignment, &QComboBox::activated, this,
        [this, alignment, clipId, atHead, before](int index) {
            const auto value = TransitionAlignment(alignment->itemData(index).toInt());
            Project& project = *m_ctx.project;
            project.beginEdit(tr("Transition Alignment"));
            project.markEditKeepsPlaying();
            if (editops::setTransitionAlignment(
                    project.timeline()->mutableData(), clipId, atHead, value))
                project.endEdit();
            else {
                project.cancelEdit();
                alignment->setCurrentIndex(before); // nothing changed (e.g. a fade at a free end)
            }
        });
    group->addWidgetRow(tr("Alignment"), alignment);

    // Synthetic "Duration" parameter routed to TransitionData::duration.
    ParamDescriptor duration;
    duration.key = paramaccess::kTransitionDuration;
    duration.label = tr("Duration");
    duration.type = ParamType::Int;
    duration.min = 1;
    duration.max = double(std::max<int64_t>(1, c.duration));
    duration.def = double(effectactions::defaultTransitionFrames(*m_ctx.project));
    duration.step = 1;
    duration.unit = tr("fr");
    duration.animatable = false;
    group->addParam(ParamRef {clipId, scope, 0, duration.key}, duration, *this);

    // Overlap Clips (#45): the two clips share the transition's frames, so it and every later
    // clip move with the length. Only at a cut between two clips.
    if (editops::cutNeighbour(m_ctx.project->timeline()->data(), clipId, atHead)) {
        auto* overlap = new QCheckBox(tr("Overlap clips"));
        overlap->setObjectName(QStringLiteral("TransitionOverlapClips"));
        overlap->setChecked(editops::transitionOverlapped(t));
        overlap->setToolTip(tr("On: the second clip and every later clip move left by the "
                               "transition's length and follow when you change it. Off: no clip moves."));
        connect(overlap, &QCheckBox::clicked, this, [this, overlap, clipId, atHead](bool on) {
            Project& project = *m_ctx.project;
            project.beginEdit(tr("Overlap Clips"));
            if (editops::setTransitionOverlap(
                    project.timeline()->mutableData(), clipId, atHead, on, true)) {
                project.timeline()->notifyChanged();
                project.endEdit();
            } else {
                project.cancelEdit();
                overlap->setChecked(!on);
            }
        });
        group->addWidgetRow(QString(), overlap);
    }

    if (const EffectDescriptor* d = registry.find(t.type)) {
        for (const ParamDescriptor& p : d->params)
            group->addParam(ParamRef {clipId, scope, 0, p.key}, p, *this);
    }
}

// ---- Refreshing ----

void InspectorPanel::refreshTitleLayerNames()
{
    auto* list = findChild<QListWidget*>(QStringLiteral("title-layer-list"));
    const ClipData* c = list ? clip(m_clipId) : nullptr;
    if (!c || c->kind != ClipKind::Title)
        return;
    const QSignalBlocker block(list); // a name set here is no rename by the user
    for (int i = 0; i < list->count(); ++i) {
        QListWidgetItem* item = list->item(i);
        const quint64 id = item->data(Qt::UserRole).toULongLong();
        if (!titlelayers::exists(*c, id))
            continue;
        const QString name = titlelayers::displayName(*c, id);
        if (item->text() != name && !list->isPersistentEditorOpen(item))
            item->setText(name);
    }
}

void InspectorPanel::refreshValues()
{
    refreshTitleLayerNames();
    // O(rows): two clip lookups at most (video clip + linked audio clip), then each row reads
    // its value. No widgets are created and rows skip unchanged values.
    const Timeline* timeline = m_ctx.project->timeline();
    const int64_t playhead = timeline->playhead();
    quint64 cachedId = 0;
    const ClipData* cached = nullptr;
    for (int i = 0; i < m_groups.size(); ++i) {
        const quint64 id = m_groupClip[i];
        if (id != cachedId) {
            cachedId = id;
            cached = clip(id);
        }
        if (!cached)
            continue;
        const int64_t local = std::clamp<int64_t>(
            cached->localFrame(playhead), 0, std::max<int64_t>(0, cached->duration - 1));
        m_groups[i]->refresh(*cached, local, cached->contains(playhead));
        // Pitch only works at normal speed (spec 67.4): grey it out on a retimed clip.
        if (!m_groups[i]->rows().isEmpty()
            && m_groups[i]->rows().first()->ref().key == keys::VolumeDb) {
            const bool retimed = retime::isRetimed(*cached);
            for (const QString& key : {keys::PitchSemitones, keys::PitchCents}) {
                if (auto* f = m_groups[i]->findChild<ValueField*>(QStringLiteral("value:") + key);
                    f && f->isEnabled() == retimed) {
                    f->setEnabled(!retimed);
                    f->setToolTip(retimed ? tr("Pitch works on clips at normal speed; this clip "
                                               "has a speed change")
                                          : QString());
                }
            }
        }
    }
}

void InspectorPanel::updateHeader()
{
    const ClipData* c = clip(m_clipId);
    // A selected audio transition shows its audio clip (#79), as Resolve names the audio clip.
    bool audioTransitionShown = false;
    if (c && m_structure.transitionClipId != 0 && m_structure.transitionClipId != m_clipId)
        if (const ClipData* a = clip(m_structure.transitionClipId)) {
            c = a;
            audioTransitionShown = true;
        }
    if (!c && m_trackId) {
        if (const TrackData* t = mixerops::audioTrack(m_ctx.project->timeline()->data(), m_trackId)) {
            m_clipName->parentWidget()->setVisible(true);
            m_clipName->setText(mixerops::targetName(
                m_ctx.project->timeline()->data(), MixTarget::track(m_trackId)));
            m_clipInfo->setText(tr("Track effects: %n effect(s)", nullptr, int(t->mix.effects.size())));
            m_clipInfo->show();
            return;
        }
    }
    // Like Resolve, the inspector shows only its tabs while nothing is selected (the tab
    // pages explain what to do); the header appears with a clip.
    m_clipName->parentWidget()->setVisible(c != nullptr);
    if (!c) {
        m_clipName->setText(tr("No clip selected"));
        m_clipInfo->clear();
        m_clipInfo->hide();
        return;
    }
    m_clipName->setText(c->name.isEmpty() ? tr("Untitled clip") : c->name);
    QString info;
    switch (c->kind) {
    case ClipKind::Media:
        info = m_structure.onVideoTrack && !audioTransitionShown ? tr("Video clip") : tr("Audio clip");
        break;
    case ClipKind::Title:
        info = tr("Title");
        break;
    case ClipKind::Solid:
        info = tr("Solid color");
        break;
    case ClipKind::Adjustment:
        info = tr("Adjustment clip");
        break;
    case ClipKind::Generator: {
        const EffectDescriptor* d = EffectRegistry::instance().find(c->generator);
        info = d ? tr("Generator: %1").arg(d->name) : tr("Generator");
        break;
    }
    case ClipKind::Subtitle:
        info = tr("Subtitle");
        break;
    case ClipKind::Nested: {
        // Compound clip or nested timeline: transform, opacity, effects and volume act on
        // the nested result as a whole.
        const auto nested = m_ctx.project->timelineData(c->nestedUid);
        if (!nested)
            info = tr("Compound clip (offline)");
        else
            info = nested->compound ? tr("Compound clip") : tr("Timeline clip");
        break;
    }
    }
    const int selected = selectedItemCount();
    if (selected > 1) {
        // Multi-clip editing (spec 24.1): say which clips an edit reaches.
        const int reach = int(editPeers(m_clipId).size()) + 1;
        info = reach >= selected ? tr("%1 clips selected, edits apply to all").arg(selected)
            : reach > 1
            ? tr("%1 clips selected, edits apply to %2 of this kind").arg(selected).arg(reach)
            : tr("%1 clips selected, showing the last one").arg(selected);
    }
    if (m_clipInfo->text() != info)
        m_clipInfo->setText(info);
    m_clipInfo->show();
}

// ---- Drag and drop (effects library) ----

void InspectorPanel::changeEvent(QEvent* event)
{
    PanelFrame::changeEvent(event);
    if ((event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange) && m_tabs)
        QMetaObject::invokeMethod(this, &InspectorPanel::fitTabs, Qt::QueuedConnection);
    // The style sheet is generated from the palette: regenerate it after a colour scheme
    // switch. Only when the text differs, because setStyleSheet() re-polishes every child.
    //
    // Built from the APPLICATION palette, never palette(): setStyleSheet() re-polishes this
    // widget, the style sheet style assigns it a derived palette, and that sends another
    // PaletteChange. With palette() as input every round produced a slightly different sheet
    // and the recursion overflowed the stack (the alpha.1 crash on a colour scheme switch).
    // The guard keeps the nested PaletteChange from re-entering even if the input changes.
    if ((event->type() == QEvent::PaletteChange
            || event->type() == QEvent::ApplicationPaletteChange)
        && !m_updatingStyleSheet) {
        const QString sheet = inspectorStyleSheet(QApplication::palette());
        if (sheet != styleSheet()) {
            m_updatingStyleSheet = true;
            setStyleSheet(sheet);
            m_updatingStyleSheet = false;
        }
    }
}

void InspectorPanel::dragEnterEvent(QDragEnterEvent* event)
{
    if ((m_clipId || m_trackId) && event->mimeData()->hasFormat(QLatin1String(mime::Effect)))
        event->acceptProposedAction();
    else
        event->ignore();
}

void InspectorPanel::dragMoveEvent(QDragMoveEvent* event)
{
    // Answer every move explicitly (Wayland: each one becomes wl_data_offer.accept).
    if ((m_clipId || m_trackId) && event->mimeData()->hasFormat(QLatin1String(mime::Effect)))
        event->acceptProposedAction();
    else
        event->ignore();
}

void InspectorPanel::dropEvent(QDropEvent* event)
{
    const QString id = QString::fromUtf8(event->mimeData()->data(QLatin1String(mime::Effect)));
    const EffectDescriptor* desc = EffectRegistry::instance().find(id);
    if (!desc || (!m_clipId && !m_trackId)) {
        event->ignore();
        return;
    }
    if (!m_clipId) { // track mode: only audio effects fit
        if (desc->category == EffectCategory::AudioEffect && addTrackEffect(m_trackId, id)) {
            m_tabs->setCurrentIndex(EffectsTab);
            event->acceptProposedAction();
        } else {
            event->ignore();
        }
        return;
    }
    bool done = false;
    if (desc->category == EffectCategory::Transition
        || desc->category == EffectCategory::AudioTransition) {
        const ClipData* c = clip(m_clipId);
        const int64_t playhead = m_ctx.project->timeline()->playhead();
        const bool atHead = !c || std::abs(playhead - c->start) <= std::abs(c->end() - playhead);
        done = effectactions::applyTransition(*m_ctx.project, m_clipId, id, atHead);
        if (done)
            m_tabs->setCurrentIndex(TransitionTab);
    } else {
        // An audio effect goes onto the audio part of a linked pair.
        const quint64 target = desc->category == EffectCategory::AudioEffect && m_audioClipId
            ? m_audioClipId
            : m_clipId;
        const QVector<quint64> selected
            = m_ctx.selection ? m_ctx.selection->clips() : QVector<quint64> {};
        done = effectactions::applyEffect(
                   *m_ctx.project, effectactions::effectTargets(*m_ctx.project, selected, target), id)
            > 0;
        if (done)
            m_tabs->setCurrentIndex(EffectsTab);
    }
    if (done)
        event->acceptProposedAction();
}

} // namespace kk
