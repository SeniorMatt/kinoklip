// SPDX-License-Identifier: GPL-3.0-or-later
// ViewerPanel — source / timeline viewer wired to a PlaybackEngine.
#include "ui/viewer/ViewerPanel.h"

#include "core/MediaPool.h"
#include "core/Multicam.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "render/Compositor.h"
#include "render/RenderTypes.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/DragAndDrop.h"
#include "ui/common/DragMime.h"
#include "ui/common/Icons.h"
#include "ui/common/MediaManagement.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelInfo.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/viewer/ClipWaveformView.h"
#include "ui/viewer/ColorPickOverlay.h"
#include "ui/viewer/DynamicZoomOverlay.h"
#include "ui/viewer/GuideOverlay.h"
#include "ui/viewer/EffectOverlay.h"
#include "ui/viewer/MaskOverlay.h"
#include "ui/viewer/MatteBrushOverlay.h"
#include "ui/viewer/MulticamOverlay.h"
#include "ui/viewer/PlaybackResolution.h"
#include "ui/viewer/RecordOverlay.h"
#include "ui/viewer/ScrubBar.h"
#include "ui/viewer/SourceDragHandle.h"
#include "ui/viewer/TransformOverlay.h"
#include "ui/viewer/ViewerOverlaySettings.h"
#include "ui/viewer/ViewerRuler.h"
#include "ui/viewer/ViewerSurface.h"
#include "ui/common/UiFonts.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDrag>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QPainter>
#include <QSettings>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

namespace kk {

namespace {

/// Transport glyphs: R21's 22 px with the Resolve look. The bar is 40 px with it (+ the 20 px
/// scrub bar = R21's 60 px under the picture), else 36 px.
int transportIconSize() { return style::resolveLook() ? 22 : metrics::kTransportIconSize; }
int transportBarHeight() { return style::resolveLook() ? 40 : 36; }
constexpr int kDragPixmapWidth = 160; ///< width of the picture shown while dragging a range
/// While the window (or a splitter) is being resized, the engine renders for the new picture
/// size only once the size has been stable this long. Meanwhile the surface draws the last
/// frame scaled into the new picture rect. Re-rendering at every intermediate size (one
/// composite + new output textures per resize step) was what made live resizing stutter.
constexpr int kResizeSettleMs = 120;
constexpr int kNarrowTitleCombo = 60; ///< zoom and quality boxes in a narrow header (Breeze looks)

QList<ViewerPanel*>& registry()
{
    static QList<ViewerPanel*> viewers;
    return viewers;
}
ViewerPanel* s_active = nullptr;

/// @p base mirrored horizontally (play reverse from the play icon), for every icon mode.
QIcon mirrored(const QIcon& base)
{
    QIcon out;
    const QSize size(transportIconSize() * 2, transportIconSize() * 2);
    for (const QIcon::Mode mode : {QIcon::Normal, QIcon::Disabled, QIcon::Active}) {
        out.addPixmap(base.pixmap(size, mode).transformed(QTransform().scale(-1, 1)), mode);
    }
    return out;
}

/// The play icon between in/out brackets ("play in to out").
/// @p base between square brackets ("play in to out"), drawn with paletteIcon() so base and
/// brackets follow colour scheme switches.
QIcon bracketed(const QIcon& base, const QString& cacheKey)
{
    return paletteIcon(cacheKey, [base](QPainter& p, const QSizeF& size, const QColor& color) {
        const qreal s = qMin(size.width(), size.height());
        const QRectF inner(s / 4, s / 4, s / 2, s / 2);
        base.paint(&p, inner.toAlignedRect());
        p.setPen(QPen(color, 2.5 * s / (transportIconSize() * 2)));
        const qreal t = s / 6;
        const qreal b = s - s / 6;
        p.drawPolyline(QPolygonF({{s / 4, t}, {s / 8, t}, {s / 8, b}, {s / 4, b}}));
        p.drawPolyline(QPolygonF({{s - s / 4, t}, {s - s / 8, t}, {s - s / 8, b}, {s - s / 4, b}}));
    });
}

QString rateText(double rate)
{
    if (rate == 0.0 || rate == 1.0) {
        return {};
    }
    return QString::number(rate, 'g', 3) + QLatin1Char('x');
}

} // namespace

QStringList ViewerPanel::sourceKeyActionIds()
{
    // Actions owned by the timeline module that should act on the clip while a source viewer
    // has focus. Their keys come from the ActionRegistry, so remapping keeps working.
    return {QStringLiteral("mark.in"), QStringLiteral("mark.out"), QStringLiteral("mark.clip"),
        QStringLiteral("mark.clear_in"), QStringLiteral("mark.clear_out"),
        QStringLiteral("mark.clear_both"), QStringLiteral("mark.go_to_in"),
        QStringLiteral("mark.go_to_out"), QStringLiteral("transport.go_to_start"),
        QStringLiteral("transport.go_to_end")};
}

ViewerPanel::ViewerPanel(Mode mode, AppContext& ctx, QWidget* parent)
    : PanelFrame(mode == Mode::Source ? tr("Source") : tr("Timeline"), parent)
    , m_ctx(ctx)
    , m_mode(mode)
{
    setPanelInfo(this, mode == Mode::Source ? tr("Source Viewer") : tr("Timeline Viewer"),
        mode == Mode::Source
            ? tr("Shows the clip chosen in the media pool, with in and out points and a scrub bar.")
            : tr("Shows the picture of the timeline at the playhead, with transport controls."));
    setPanelKey(QStringLiteral("viewer")); // in-app help: panel:viewer
    if (mode == Mode::Source && ctx.actions
        && ctx.actions->contains(QStringLiteral("mark.make_subclip"))) {
        connect(ctx.actions->action(QStringLiteral("mark.make_subclip")), &QAction::triggered,
            this, [this] {
                if (isVisible())
                    makeSubclip();
            });
    }
    setProperty("kkVimContext",
        "viewer"); // the vim key layer (ui/common/VimInput.h) works here, with these keys
    registry().append(this);
    m_resizeSettle = new QTimer(this);
    m_resizeSettle->setSingleShot(true);
    // KK_VIEWER_RESIZE_SETTLE_MS overrides the delay (0: every size at once, the old
    // behaviour; used by the resize benchmark, tests/app/test_resizebench.cpp).
    m_resizeSettle->setInterval(qEnvironmentVariableIsSet("KK_VIEWER_RESIZE_SETTLE_MS")
            ? qEnvironmentVariableIntValue("KK_VIEWER_RESIZE_SETTLE_MS")
            : kResizeSettleMs);
    connect(m_resizeSettle, &QTimer::timeout, this, &ViewerPanel::updateOutputClient);
    setObjectName(
        mode == Mode::Source ? QStringLiteral("SourceViewer") : QStringLiteral("TimelineViewer"));
    setFocusPolicy(Qt::ClickFocus);

    // ---- Title bar (Resolve's viewer header): zoom on the left, the clip / timeline name
    // centred, preview quality and the timecode on the right ----
    setTitleCentered(true);
    m_zoomBox = new QComboBox;
    m_zoomBox->setObjectName(QStringLiteral("ViewerZoom"));
    m_zoomBox->addItems({tr("Fit"), tr("50%"), tr("100%"), tr("200%")});
    m_zoomBox->setFocusPolicy(Qt::NoFocus);
    m_zoomBox->setToolTip(tr("Viewer zoom"));
    m_zoomBox->setMinimumWidth(metrics::kTitleComboMinWidth);
    connect(m_zoomBox, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (i >= 0 && i < int(Zoom::Custom))
            setZoom(Zoom(i));
    });
    if (style::resolveLook()) {
        m_zoomBox->setFrame(false); // R21: plain text and a chevron in the tool row
        addToolRowWidget(m_zoomBox);
    } else {
        addTitleBarLeadingWidget(m_zoomBox);
    }

    m_qualityBox = new QComboBox;
    m_qualityBox->setObjectName(QStringLiteral("ViewerQuality"));
    m_qualityBox->setFocusPolicy(Qt::NoFocus);
    m_qualityBox->setMinimumWidth(metrics::kTitleComboMinWidth);
    // Long translated names ("Volle Auflösung") must fit: grow to the widest entry.
    m_qualityBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    // One application-wide playback resolution (Playback menu, every viewer, Preferences).
    PlaybackResolution& resolution = PlaybackResolution::instance();
    resolution.bindCombo(m_qualityBox);
    connect(
        &resolution, &PlaybackResolution::changed, this, [this](PlaybackEngine::QualityMode mode) {
            if (engine()) {
                engine()->setQualityMode(mode);
            }
        });
    // "Proxy" when the shown timeline / clip plays proxy or optimized media (Resolve shows
    // the proxy state in the viewer as well); hidden otherwise.
    m_proxyLabel = new QLabel(tr("Proxy"));
    m_proxyLabel->setObjectName(QStringLiteral("ViewerProxyIndicator"));
    m_proxyLabel->setContentsMargins(metrics::kSpaceS, 0, metrics::kSpaceS, 0);
    m_proxyLabel->setToolTip(tr("Playing proxy or optimized media (Playback > Proxy Handling). "
                                "Export uses the camera originals."));
    // The scheme's neutral (warning) colour, refreshed on a scheme switch.
    const auto styleProxyLabel = [label = m_proxyLabel] {
        label->setStyleSheet(QStringLiteral("color: %1; %2")
                .arg(schemeColors().neutral.name(QColor::HexRgb),
                    uifonts::css(uifonts::Role::Emphasis)));
    };
    styleProxyLabel();
    connect(SchemeColorsNotifier::instance(), &SchemeColorsNotifier::changed, m_proxyLabel,
        styleProxyLabel);
    m_proxyLabel->setVisible(false);
    if (style::resolveLook()) {
        m_qualityBox->setFrame(false);
        addToolRowWidget(m_proxyLabel, true);
        addToolRowWidget(m_qualityBox, true);
    } else {
        addTitleBarWidget(m_proxyLabel);
        addTitleBarWidget(m_qualityBox);
    }

    if (style::resolveLook()) {
        // Compact panel headers (Preferences > UI Settings): the zoom and the quality move into the
        // title bar next to the name and the timecode while the viewer is wide enough for them.
        setCompactMerger(
            [this](bool merge) {
                if (m_toolRowMerged)
                    return; // the Cut page look keeps them in the title bar for good
                if (merge) {
                    addTitleBarLeadingWidget(m_zoomBox);
                    titleBarToolsLayout()->insertWidget(1, m_qualityBox);
                    titleBarToolsLayout()->insertWidget(1, m_proxyLabel);
                } else {
                    addToolRowWidget(m_zoomBox);
                    addToolRowWidget(m_proxyLabel, true);
                    addToolRowWidget(m_qualityBox, true);
                }
                m_zoomBox->show();
                m_qualityBox->show();
            },
            [this] {
                const int gap = titleBarToolsLayout()->spacing();
                return m_zoomBox->sizeHint().width() + m_qualityBox->sizeHint().width()
                    + (m_proxyLabel->isVisibleTo(this) ? m_proxyLabel->sizeHint().width() : 0) + 3 * gap;
            });
    }
    m_timecode = new QLabel(timecode::format(0, Rational {}));
    m_timecode->setObjectName(QStringLiteral("TimecodeLabel"));
    uifonts::bindLabel(m_timecode, uifonts::Role::ViewerTimecode);
    m_timecode->setContentsMargins(metrics::kSpaceS, 0, metrics::kSpaceS, 0);
    m_timecode->setToolTip(tr("Current timecode"));
    addTitleBarWidget(m_timecode);

    // ---- Body: picture, scrub bar, transport ----
    m_body = new QWidget;
    auto* layout = new QVBoxLayout(m_body);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    // Picture area: the surface with the optional rulers along its top and left edges
    // (View > Show Rulers; outside the picture, so they never cover it).
    auto* pictureArea = new QWidget(m_body);
    pictureArea->setObjectName(QStringLiteral("ViewerPictureArea"));
    auto* grid = new QGridLayout(pictureArea);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(0);
    m_surface = ViewerSurface::create(pictureArea);
    m_surface->widget()->setFocusPolicy(Qt::ClickFocus);
    m_surface->widget()->installEventFilter(this);
    grid->addWidget(m_surface->widget(), 1, 1);
    grid->setRowStretch(1, 1);
    grid->setColumnStretch(1, 1);
    layout->addWidget(pictureArea, 1);
    if (m_mode == Mode::Timeline) {
        // On-screen mask controls: an additive child layer over the picture surface.
        m_maskOverlay = new MaskOverlay(m_ctx, m_surface);
        connect(m_maskOverlay, &MaskOverlay::pressed, this, [this] { activate(); });
        // On-screen handles of the Transform and Feathered Crop effects (GitHub issue 48).
        m_effectOverlay = new EffectOverlay(m_ctx, m_surface);
        connect(m_effectOverlay, &EffectOverlay::pressed, this, [this] { activate(); });
        // On-screen Transform controls: drag the current clip (titles) in the viewer.
        m_transformOverlay = new TransformOverlay(m_ctx, m_surface);
        connect(m_transformOverlay, &TransformOverlay::pressed, this, [this] { activate(); });
        // On-screen Dynamic Zoom controls: the start and end rectangles (spec 24.20).
        m_dynamicZoomOverlay = new DynamicZoomOverlay(m_ctx, m_surface);
        connect(m_dynamicZoomOverlay, &DynamicZoomOverlay::pressed, this, [this] { activate(); });
        // Eyedropper of colour parameters (Chroma Key): active while the Inspector's picker
        // button is checked; above the other overlays.
        m_colorPickOverlay = new ColorPickOverlay(m_ctx, m_surface);
        connect(m_colorPickOverlay, &ColorPickOverlay::pressed, this, [this] { activate(); });
        // Keep / Remove brush of Background Removal (spec 375).
        m_matteBrushOverlay = new MatteBrushOverlay(m_ctx, m_surface);
        connect(m_matteBrushOverlay, &MatteBrushOverlay::pressed, this, [this] { activate(); });
        setupEditingAids();
        if (m_ctx.voiceOver) {
            // Count-in numbers and the REC mark of the voice-over (spec 75).
            new RecordOverlay(m_ctx.voiceOver, m_surface);
        }
    }
    setupOfflineNotice();
    setupGuides(grid);
    setupNavigation();
    if (m_mode == Mode::Source) {
        // The Clip Monitor's waveform (GitHub issue 58): a child of the picture like the
        // guides, below the other overlays, never taking the mouse.
        m_waveform = new ClipWaveformView(m_surface->widget());
        m_waveform->setGeometry(m_surface->widget()->rect());
        m_waveform->lower();
        m_waveform->hide();
    }

    m_scrub = new ScrubBar(m_body);
    // While playing, scrubbing keeps playing from where the mouse leaves the playhead, like the
    // timeline ruler (PlaybackEngine parks on the frame under the mouse meanwhile).
    connect(m_scrub, &ScrubBar::scrubStarted, this, [this] { activate(); });
    connect(m_scrub, &ScrubBar::scrubbed, this, [this](int64_t frame) {
        if (engine()) {
            engine()->seek(frame);
        } else if (m_boundTimeline) {
            m_boundTimeline->setPlayhead(frame);
        }
    });
    if (m_waveform)
        connect(m_scrub, &ScrubBar::viewChanged, m_waveform, &ClipWaveformView::setViewRange);
    layout->addWidget(m_scrub);

    m_transport = new QWidget(m_body);
    m_transport->setObjectName(QStringLiteral("ViewerTransport"));
    m_transport->setFixedHeight(transportBarHeight());
    auto* bar = new QHBoxLayout(m_transport);
    bar->setContentsMargins(metrics::kSpaceM, 0, metrics::kSpaceM, 0);
    bar->setSpacing(style::resolveLook() ? 10 : metrics::kSpaceXs);
    if (m_maskOverlay) {
        // Bottom-left on-screen controls menu (Off / Mask), like Resolve's viewer.
        QAction* masks
            = m_ctx.actions && m_ctx.actions->contains(QStringLiteral("view.onscreen_masks"))
            ? m_ctx.actions->action(QStringLiteral("view.onscreen_masks"))
            : nullptr;
        QAction* transform
            = m_ctx.actions && m_ctx.actions->contains(QStringLiteral("view.onscreen_transform"))
            ? m_ctx.actions->action(QStringLiteral("view.onscreen_transform"))
            : nullptr;
        QAction* crop
            = m_ctx.actions && m_ctx.actions->contains(QStringLiteral("view.onscreen_crop"))
            ? m_ctx.actions->action(QStringLiteral("view.onscreen_crop"))
            : nullptr;
        QAction* dynamicZoom
            = m_ctx.actions && m_ctx.actions->contains(QStringLiteral("view.onscreen_dynamic_zoom"))
            ? m_ctx.actions->action(QStringLiteral("view.onscreen_dynamic_zoom"))
            : nullptr;
        m_onScreenButton
            = MaskOverlay::createModeButton(masks, m_transport, transform, crop, dynamicZoom);
        bar->addWidget(m_onScreenButton);
    }
    m_marksLabel = new QLabel;
    m_marksLabel->setObjectName(QStringLiteral("ViewerMarks"));
    // Secondary text from the palette (readable in light and dark colour schemes).
    m_marksLabel->setForegroundRole(QPalette::PlaceholderText);
    m_marksLabel->setMinimumWidth(1);
    bar->addWidget(m_marksLabel);
    m_transport->installEventFilter(this); // the label gives way when the bar is too narrow
    bar->addStretch(1);

    auto act = [this](const char* id) {
        return m_ctx.actions && m_ctx.actions->contains(QLatin1String(id))
            ? m_ctx.actions->action(QLatin1String(id))
            : nullptr;
    };
    auto onEngine = [this](void (PlaybackEngine::*fn)()) {
        return [this, fn] {
            activate();
            if (PlaybackEngine* e = engine()) {
                (e->*fn)();
            }
        };
    };
    // Marks: the source player's own, or the timeline's (through its actions, owned by the
    // timeline module).
    auto mark = [this, act](const char* id, void (SourcePlayer::*fn)()) {
        return [this, act, id, fn] {
            activate();
            if (m_mode == Mode::Source) {
                if (m_player) {
                    (m_player->*fn)();
                }
            } else if (QAction* a = act(id)) {
                a->trigger();
            }
        };
    };
    // Resolve's transport row: marked duration left, transport centred, in / out marks right.
    addButton(bar, QStringLiteral("transport.go_to_start"), icon(QStringLiteral("go_start")),
        tr("Go to Start"), onEngine(&PlaybackEngine::goToStart));
    addButton(bar, QStringLiteral("transport.prev_frame"), icon(QStringLiteral("prev_frame")),
        tr("Previous Frame"), [this] {
            activate();
            if (engine()) {
                engine()->step(-1);
            }
            Q_EMIT stepRequested(-1);
        });
    m_reverseButton = addButton(bar, QStringLiteral("transport.shuttle_reverse"),
        mirrored(icon(QStringLiteral("play"))), tr("Play Reverse"), [this] {
            activate();
            if (engine()) {
                engine()->pressPlayReverse();
            }
        });
    addButton(bar, QStringLiteral("transport.shuttle_stop"), icon(QStringLiteral("stop")),
        tr("Stop"), [this] {
            activate();
            if (m_ctx.voiceOver) {
                m_ctx.voiceOver->cancelCountIn(); // the count-in is cancelled, nothing plays yet
            }
            if (engine()) {
                engine()->stop();
            }
            Q_EMIT stopRequested();
        });
    m_playButton = addButton(bar, QStringLiteral("transport.play_pause"),
        icon(QStringLiteral("play")), tr("Play / Pause"), [this] {
            activate();
            if (m_ctx.voiceOver && m_ctx.voiceOver->cancelCountIn()) {
                return;
            }
            if (engine()) {
                engine()->pressPlay();
            }
            Q_EMIT playPauseRequested();
        });
    if (m_mode == Mode::Timeline && m_ctx.voiceOver) {
        // Voice-over record (spec 75): lit while the count-in or the recording runs.
        VoiceOverController* vo = m_ctx.voiceOver;
        QToolButton* record = addButton(bar, QStringLiteral("transport.record"),
            icon(QStringLiteral("record")), tr("Record Voice-Over"), [this, vo] {
                activate();
                vo->toggleRecording();
            });
        record->setCheckable(true);
        connect(vo, &VoiceOverController::stateChanged, record,
            [record, vo] { record->setChecked(vo->state() != VoiceOverController::State::Idle); });
    }
    addButton(bar, QStringLiteral("transport.next_frame"), icon(QStringLiteral("next_frame")),
        tr("Next Frame"), [this] {
            activate();
            if (engine()) {
                engine()->step(1);
            }
            Q_EMIT stepRequested(1);
        });
    addButton(bar, QStringLiteral("transport.go_to_end"), icon(QStringLiteral("go_end")),
        tr("Go to End"), onEngine(&PlaybackEngine::goToEnd));
    bar->addSpacing(metrics::kSpaceL);
    // Loop is one global toggle (like most NLEs): the button shows the shared action.
    if (QAction* loop = act("transport.loop")) {
        auto* button = new QToolButton;
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setIconSize(QSize(transportIconSize(), transportIconSize()));
        button->setDefaultAction(loop);
        bar->addWidget(button);
        connect(loop, &QAction::toggled, this, [this](bool on) {
            if (engine()) {
                engine()->setLoop(on);
            }
        });
    }
    if (QAction* pingPong = act("transport.ping_pong")) {
        connect(pingPong, &QAction::toggled, this, [this](bool on) {
            if (engine()) {
                engine()->setPingPong(on);
            }
        });
    }
    addButton(bar, QStringLiteral("transport.play_in_out"),
        bracketed(icon(QStringLiteral("play")), QStringLiteral("viewer-play-in-out")),
        tr("Play In to Out"), onEngine(&PlaybackEngine::playInToOut));
    bar->addStretch(1);
    addButton(bar, QStringLiteral("mark.in"), icon(QStringLiteral("mark_in")), tr("Mark In"),
        mark("mark.in", &SourcePlayer::markInAtPosition));
    addButton(bar, QStringLiteral("mark.out"), icon(QStringLiteral("mark_out")), tr("Mark Out"),
        mark("mark.out", &SourcePlayer::markOutAtPosition));
    if (m_mode == Mode::Source) {
        // Resolve's two drag grips at the right end of the Clip Monitor's transport row: the
        // film strip drags only the video of the marked range, the waveform only the audio
        // (GitHub issue 57). Shown by updateSourceAids() while the clip has that part.
        bar->addSpacing(metrics::kSpaceM);
        const auto makeHandle = [this, bar](const QString& name, const QString& iconName,
                                    const QString& tip, SourcePart part) {
            auto* handle = new SourceDragHandle;
            handle->setObjectName(name);
            handle->setIconSize(QSize(transportIconSize(), transportIconSize()));
            handle->setIcon(icon(iconName));
            handle->setToolTip(tip);
            handle->hide();
            connect(handle, &SourceDragHandle::dragRequested, this, [this, part] {
                activate();
                startSourceDrag(part);
            });
            bar->addWidget(handle);
            return handle;
        };
        m_dragVideo = makeHandle(QStringLiteral("ViewerDragVideo"), QStringLiteral("film"),
            tr("Drag the video of the marked range to the timeline"), SourcePart::Video);
        m_dragAudio = makeHandle(QStringLiteral("ViewerDragAudio"), QStringLiteral("waveform"),
            tr("Drag the audio of the marked range to the timeline"), SourcePart::Audio);
    }
    // Zoom Out for Handles (spec 284): a toggle at the right end of the transport row (an icon, so it needs little room).
    bar->addSpacing(metrics::kSpaceM);
    m_shrinkButton = new QToolButton;
    m_shrinkButton->setObjectName(QStringLiteral("ViewerShrinkView"));
    m_shrinkButton->setAutoRaise(true);
    m_shrinkButton->setCheckable(true);
    m_shrinkButton->setFocusPolicy(Qt::NoFocus);
    m_shrinkButton->setIconSize(QSize(transportIconSize(), transportIconSize()));
    m_shrinkButton->setIcon(icon(QStringLiteral("shrink_view")));
    m_shrinkButton->setToolTip(tr("Zoom Out for Handles: show the picture smaller, with room "
                                  "around the frame for on-screen controls"));
    m_shrinkButton->setAccessibleName(tr("Zoom Out for Handles"));
    connect(m_shrinkButton, &QToolButton::clicked, this, [this](bool on) { setShrinkView(on); });
    bar->addWidget(m_shrinkButton);
    m_rateLabel = new QLabel;
    m_rateLabel->setObjectName(QStringLiteral("ViewerRate"));
    m_rateLabel->setMinimumWidth(40);
    m_rateLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    bar->addWidget(m_rateLabel);
    layout->addWidget(m_transport);
    setContentWidget(m_body);

    // ---- Content ----
    if (m_mode == Mode::Timeline) {
        bindEngine(ctx.playback);
        if (ctx.project) {
            bindTimeline(ctx.project->timeline());
        }
    } else if (ctx.project) {
        // A removed or relinked item must not stay loaded.
        connect(ctx.project->mediaPool(), &MediaPool::changed, this, [this] {
            if (!m_sourceMediaId.isEmpty()) {
                const MediaItem* item = m_ctx.project->mediaPool()->item(m_sourceMediaId);
                if (!item
                    || (m_player
                        && (item->path != m_player->media().path
                            || !(item->attributes == m_player->media().attributes)))) {
                    setSourceMedia(item ? item->id : QString());
                }
            }
        });
    }
    setupMulticam();
    clearFrame();
    updateTitle();
    updateMarksLabel();
}

ViewerPanel::~ViewerPanel()
{
    delete m_navigationFilter; // before anything it reads goes away
    setHandArmed(false);
    registry().removeAll(this);
    if (s_active == this) {
        s_active = nullptr;
    }
    if (m_engine) {
        m_engine->removeOutputClient(this);
        disconnect(m_engine, nullptr, this, nullptr);
    }
    // The player (a child) would otherwise be deleted after the labels it updates.
    delete m_player;
    m_player = nullptr;
}

QToolButton* ViewerPanel::addButton(QHBoxLayout* layout, const QString& actionId,
    const QIcon& buttonIcon, const QString& tip, const std::function<void()>& handler)
{
    auto* button = new QToolButton;
    button->setObjectName(QStringLiteral("ViewerButton_") + actionId);
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus); // keys stay with the viewer / application
    button->setIconSize(QSize(transportIconSize(), transportIconSize()));
    button->setIcon(buttonIcon);
    // Tooltip with the action's current shortcut (looked up, never hard-coded; it follows
    // Keyboard Customization).
    if (m_ctx.actions && m_ctx.actions->contains(actionId))
        m_ctx.actions->bindToolTip(button, actionId, tip);
    else
        button->setToolTip(tip);
    connect(button, &QToolButton::clicked, this, handler);
    layout->addWidget(button);
    return button;
}

// ---- Engine / timeline binding ----

PlaybackEngine* ViewerPanel::engine() const
{
    return m_engine.data();
}

void ViewerPanel::ensurePlayer()
{
    if (m_player || m_mode != Mode::Source) {
        return;
    }
    // Share the program engine's compositor: one render thread and GL context for the app.
    std::shared_ptr<Compositor> compositor
        = m_ctx.playback ? m_ctx.playback->compositor() : nullptr;
    m_player = new SourcePlayer(std::move(compositor), this);
    if (m_ctx.playback) {
        m_player->engine()->setBehaviour(m_ctx.playback->behaviour());
    }
    if (MediaManagement* mm = m_ctx.media) {
        // The source viewer plays proxies too (sound stays with the clip's own file).
        m_player->engine()->setSubstitutes(mm->proxies(), nullptr);
        PlaybackEngine* engine = m_player->engine();
        connect(mm, &MediaManagement::proxiesChanged, engine,
            [engine](std::shared_ptr<const ProxyMap> proxies) {
                engine->setSubstitutes(std::move(proxies), nullptr);
            });
    }
    // Colour managed projects: the source viewer converts like the program does.
    if (Project* project = m_ctx.project) {
        const auto colors = [this, project] {
            m_player->setColorManagement(project->settings().colorManagement);
        };
        connect(project, &Project::editCommitted, m_player, colors);
        connect(project, &Project::projectReset, m_player, colors);
        connect(project, &Project::timelinesChanged, m_player, colors);
        connect(project->timeline(), &Timeline::changed, m_player, colors);
        colors();
    }
    bindEngine(m_player->engine());
    bindTimeline(m_player->timeline());
    connect(m_player, &SourcePlayer::marksChanged, this, &ViewerPanel::updateMarksLabel);
}

void ViewerPanel::bindEngine(PlaybackEngine* e)
{
    if (m_engine == e) {
        return;
    }
    if (m_engine) {
        m_engine->removeOutputClient(this);
        disconnect(m_engine, nullptr, this, nullptr);
    }
    m_engine = e;
    if (!e) {
        return;
    }
    connect(e, &PlaybackEngine::frameReady, this, [this](const RenderedFramePtr& frame) {
        if (frame && !m_temporaryFrame) {
            m_surface->setRenderedFrame(frame);
        }
    });
    connect(e, &PlaybackEngine::positionChanged, this, &ViewerPanel::onPositionChanged);
    connect(e, &PlaybackEngine::rateChanged, this, &ViewerPanel::onRateChanged);
    connect(e, &PlaybackEngine::proxiesInUseChanged, m_proxyLabel, &QWidget::setVisible);
    m_proxyLabel->setVisible(e->proxiesInUse());
    e->setQualityMode(PlaybackResolution::instance().mode());
    if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("transport.loop"))) {
        e->setLoop(m_ctx.actions->action(QStringLiteral("transport.loop"))->isChecked());
    }
    if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("transport.ping_pong"))) {
        e->setPingPong(m_ctx.actions->action(QStringLiteral("transport.ping_pong"))->isChecked());
    }
    if (RenderedFramePtr current = e->currentFrame()) {
        m_surface->setRenderedFrame(current);
    }
    onRateChanged(e->rate());
    updateOutputClient();
}

void ViewerPanel::bindTimeline(Timeline* timeline)
{
    disconnect(m_tlChanged);
    disconnect(m_tlPlayhead);
    m_boundTimeline = timeline;
    if (!timeline) {
        return;
    }
    m_tlChanged = connect(timeline, &Timeline::changed, this, &ViewerPanel::onTimelineChanged);
    if (!m_engine) {
        // No engine (tests, headless tools): at least follow the playhead.
        m_tlPlayhead
            = connect(timeline, &Timeline::playheadChanged, this, &ViewerPanel::onPositionChanged);
    }
    onTimelineChanged();
    onPositionChanged(m_engine ? m_engine->position() : timeline->playhead());
}

void ViewerPanel::onTimelineChanged()
{
    if (!m_boundTimeline) {
        return;
    }
    const TimelineData& d = m_boundTimeline->data();
    m_fps = d.fps;
    m_surface->setAspect(QSize(d.width, d.height));
    updateGuideFrame();
    if (m_maskOverlay)
        m_maskOverlay->refresh();
    if (m_multicamOverlay && m_multicamOverlay->isVisible())
        m_multicamOverlay->refresh();
    m_scrub->setDuration(d.duration());
    m_scrub->setMarks(d.markIn, d.markOut);
    m_scrub->setMarkers(d.markers);
    if (m_waveform) {
        m_waveform->setTimeline(d.duration(), d.fps);
        m_waveform->setMarks(d.markIn, d.markOut);
    }
    updateMarksLabel();
    updateTitle();
    onPositionChanged(m_engine ? m_engine->position() : m_boundTimeline->playhead());
    updateOutputClient();
}

void ViewerPanel::onPositionChanged(int64_t frame)
{
    // Source viewer: Clip Attributes > Timecode can give the media its own start timecode.
    // The source viewer counts from the media's embedded start timecode as well (spec 25.12),
    // the timeline viewer from the timeline's starting timecode.
    int64_t start = 0;
    if (m_mode == Mode::Source && m_ctx.project && !m_sourceMediaId.isEmpty()) {
        const MediaItem* item = m_ctx.project->mediaPool()->item(m_sourceMediaId);
        if (item && item->attributes.overrideTimecode)
            start = item->attributes.startTimecodeFrames;
        else if (item)
            start = usToFrames(
                multicam::timecodeToUs(item->info.startTimecode, m_fps).value_or(0), m_fps);
        if (item)
            start += usToFrames(item->startUs(), m_fps);
    } else if (m_mode == Mode::Timeline) {
        // Unbound program viewers (Deliver, Audio page) show the active timeline.
        const Timeline* shown = m_boundTimeline
            ? m_boundTimeline
            : (m_ctx.project ? m_ctx.project->timeline() : nullptr);
        if (shown)
            start = shown->data().startTimecode;
    }
    if (m_timecodeEntry.isEmpty()) { // a typed timecode stays until it is entered or cancelled
        m_timecode->setText(timecode::format(start + frame, m_fps));
        if (m_bigTimecode)
            m_bigTimecode->setText(m_timecode->text());
    }
    m_scrub->setPosition(frame);
    if (m_waveform)
        m_waveform->setPosition(frame);
    updateOfflineNotice();
}

void ViewerPanel::onRateChanged(double rate)
{
    // The button of the running direction is the one that pauses.
    m_playButton->setIcon(icon(rate > 0.0 ? QStringLiteral("pause") : QStringLiteral("play")));
    m_reverseButton->setIcon(
        rate < 0.0 ? icon(QStringLiteral("pause")) : mirrored(icon(QStringLiteral("play"))));
    m_rateLabel->setText(rateText(rate));
}

void ViewerPanel::updateOutputClient()
{
    if (!m_engine) {
        return;
    }
    m_resizeSettle->stop();
    if (!isVisible()) {
        m_engine->removeOutputClient(this);
        m_outputSized = false;
        return;
    }
    m_outputSized = true;
    const qreal dpr = m_surface->widget()->devicePixelRatioF();
    const QSize logical = m_surface->pictureRect().size();
    const QSize pixels(int(logical.width() * dpr), int(logical.height() * dpr));
    m_engine->setOutputClient(this, pixels, m_surface->canDrawTextures());
}

void ViewerPanel::updateTitle()
{
    const QString base = m_mode == Mode::Source ? tr("Source") : tr("Timeline");
    QString name;
    if (m_mode == Mode::Source) {
        name = m_player && m_player->hasMedia() ? m_player->media().name : QString();
    } else if (m_boundTimeline) {
        name = m_boundTimeline->data().name;
    }
    // Resolve's header shows just the name of what is loaded.
    setTitle(name.isEmpty() ? base : name);
}

void ViewerPanel::updateMarksLabel()
{
    if (!m_boundTimeline) {
        m_marksLabel->clear();
        return;
    }
    const TimelineData& d = m_boundTimeline->data();
    const int64_t in = d.markIn >= 0 ? d.markIn : 0;
    const int64_t out = d.markOut > 0 ? d.markOut : d.duration();
    QStringList parts;
    if (d.markIn >= 0) {
        parts << tr("In %1").arg(timecode::formatRecord(d.markIn, d));
    }
    if (d.markOut > 0) {
        parts << tr("Out %1").arg(timecode::formatRecord(d.markOut - 1, d));
    }
    // Duration of the marked range (or of everything), as Resolve shows it next to the marks.
    parts << tr("Dur %1").arg(timecode::format(std::max<int64_t>(0, out - in), d.fps));
    m_marksLabel->setText(parts.join(QStringLiteral("   ")));
    m_marksLabel->setToolTip(m_marksLabel->text());
    fitMarksLabel();
}

void ViewerPanel::fitMarksLabel()
{
    // On a narrow viewer (two viewers side by side on a 1366 px screen) the buttons first move
    // closer together, then whole items give way instead of being squeezed over each other: the
    // marks and duration, then Zoom Out for Handles, then the on-screen controls menu.
    if (!m_marksLabel || !m_transport || !m_transport->layout())
        return;
    QLayout* bar = m_transport->layout();
    const int width = m_transport->width();
    const auto roomOf = [](const QWidget* w) {
        return std::max(w->minimumWidth(), w->minimumSizeHint().width());
    };
    // The minimum width without the items that can give way, at a given spacing.
    const auto baseWidth = [&](int spacing) {
        bar->setSpacing(spacing);
        int base = bar->minimumSize().width();
        for (const QWidget* w : std::initializer_list<const QWidget*> {m_onScreenButton, m_shrinkButton, m_bigTimecode}) {
            if (w && !w->isHidden())
                base -= roomOf(w) + spacing;
        }
        // The label counts for 1 px in the minimum (set where it is made), so that it never
        // changes the viewer's minimum width.
        if (!m_marksLabel->isHidden())
            base -= m_marksLabel->minimumWidth() + spacing;
        return base;
    };
    int spacing = style::resolveLook() ? 10 : metrics::kSpaceXs;
    int used = baseWidth(spacing);
    const int buttons = (m_onScreenButton ? roomOf(m_onScreenButton) + spacing : 0)
        + (m_shrinkButton ? roomOf(m_shrinkButton) + spacing : 0)
        + (m_largeTimecode ? roomOf(m_bigTimecode) + spacing : 0);
    if (used + buttons > width && spacing > metrics::kSpaceXs) {
        spacing = metrics::kSpaceXs;
        used = baseWidth(spacing);
    }
    const auto place = [&](QWidget* w, int room, bool allowed) {
        if (!w)
            return;
        const bool fits = allowed && used + room + spacing <= width;
        if (w->isHidden() == fits)
            w->setVisible(fits);
        if (fits)
            used += room + spacing;
    };
    // The Deliver page's large timecode: the title bar shows the same time.
    if (m_bigTimecode)
        place(m_bigTimecode, roomOf(m_bigTimecode), m_largeTimecode);
    if (m_onScreenButton)
        place(m_onScreenButton, roomOf(m_onScreenButton), true);
    if (m_shrinkButton)
        place(m_shrinkButton, roomOf(m_shrinkButton), true);
    // With the large timecode (setToolRowInTitle) the marks are in the In/Out row instead.
    place(m_marksLabel, m_marksLabel->sizeHint().width(),
        !m_largeTimecode);
}

// ---- Public API ----

QString ViewerPanel::sourcePath() const
{
    const MediaItem* item = m_ctx.project ? m_ctx.project->mediaPool()->item(m_sourceMediaId) : nullptr;
    return item ? item->path : QString();
}

void ViewerPanel::showTemporaryFrame(const RenderedFramePtr& frame)
{
    if (!frame || !frame->ok) {
        return;
    }
    m_temporaryFrame = frame;
    // A picture of another shape than the loaded clip (a logo hovered in the Media Pool while a
    // 16:9 clip is loaded) keeps its own aspect, fitted and letterboxed (issue 66), instead of
    // being stretched to the clip's frame.
    // A smaller copy of the loaded clip has the same shape but for its rounded width: taking that
    // one would move the picture by a pixel.
    const QSizeF shown = m_surface->pictureRect().size();
    const bool sameShape = !shown.isEmpty()
        && std::abs(frame->size.width() - frame->size.height() * shown.width() / shown.height()) <= 2.0;
    if (!frame->size.isEmpty() && !sameShape)
        m_surface->setAspect(frame->size);
    m_surface->setRenderedFrame(frame);
}

void ViewerPanel::clearTemporaryFrame()
{
    if (!m_temporaryFrame) {
        return;
    }
    m_temporaryFrame.reset();
    if (m_boundTimeline) {
        const TimelineData& d = m_boundTimeline->data();
        m_surface->setAspect(QSize(d.width, d.height));
    }
    if (m_engine) {
        if (RenderedFramePtr current = m_engine->currentFrame()) {
            m_surface->setRenderedFrame(current);
        }
    }
}

void ViewerPanel::showFrame(const QImage& frame)
{
    m_surface->setFrame(frame);
}

void ViewerPanel::clearFrame()
{
    m_surface->clear(m_mode == Mode::Source ? tr("No clip loaded") : tr("No picture"));
}

void ViewerPanel::setPosition(int64_t frame, Rational fps)
{
    m_fps = fps;
    onPositionChanged(frame);
}

void ViewerPanel::setSourceMedia(const QString& mediaId)
{
    if (m_mode != Mode::Source) {
        return;
    }
    const MediaItem* item
        = m_ctx.project && !mediaId.isEmpty() ? m_ctx.project->mediaPool()->item(mediaId) : nullptr;
    m_sourceMediaId = item ? item->id : QString();
    m_customContent = false;
    if (item && item->kind == MediaItemKind::MulticamClip && m_multicamOverlay
        && m_multicamAllowed) {
        // A multicam clip opens as its angle grid (it wins over the timeline's clip until
        // the timeline playhead is moved again).
        m_multicamPrefersSource = true;
        m_localVideoAngle = m_localAudioAngle = 0;
        if (m_multicam)
            updateMulticam();
        else
            setMulticamMode(true);
    } else if (item) {
        ensurePlayer();
        m_player->setMedia(item);
        // The Clip Monitor draws the waveform of an audio clip instead of a caption (issue 58).
        m_surface->setOverlayText(item->info.hasVideo || m_waveform ? QString() : tr("Audio only"));
        if (!item->info.hasVideo) {
            m_surface->clear(QString());
        }
    } else {
        if (m_player) {
            m_player->setMedia(nullptr);
        }
        m_surface->setOverlayText(QString());
        clearFrame();
    }
    updateTitle();
    updateMarksLabel();
    updateGuideFrame();
    updateSourceAids();
    Q_EMIT sourceMediaChanged(m_sourceMediaId);
}

void ViewerPanel::setSourceContent(const MediaItem& item, TimelineData content)
{
    if (m_mode != Mode::Source || !m_ctx.project)
        return;
    m_sourceMediaId.clear();
    if (content.duration() <= 0) {
        m_customContent = false;
        if (m_player)
            m_player->setMedia(nullptr);
        clearFrame();
    } else {
        m_customContent = true;
        ensurePlayer();
        Project* project = m_ctx.project;
        m_player->setContent(item, std::move(content),
            makeMediaPathMap(project->mediaPool()->state()),
            [project](const TimelineData& d) { return project->nestedTimelinesFor(d); });
        m_surface->setOverlayText(QString());
    }
    updateTitle();
    updateMarksLabel();
    updateGuideFrame();
    updateSourceAids();
}

void ViewerPanel::setMulticamAllowed(bool allowed)
{
    m_multicamAllowed = allowed;
    if (!allowed && m_multicam)
        setMulticamMode(false);
    if (m_modeBox)
        m_modeBox->setVisible(allowed);
}

QSize ViewerPanel::pictureSize() const
{
    return m_surface->pictureRect().size();
}

ViewerSurface* ViewerPanel::surface() const
{
    return m_surface;
}

QString ViewerPanel::makeSubclip()
{
    // The multicam grid and the source tape are not one media file.
    const std::optional<SourceRange> range = sourceSelection();
    if (!range || m_customContent || m_multicam || !m_ctx.project)
        return {};
    return m_ctx.project->makeSubclip(range->mediaId, range->inUs, range->outUs);
}

std::optional<SourceRange> ViewerPanel::sourceSelection() const
{
    return m_player ? m_player->selection() : std::nullopt;
}

void ViewerPanel::setChromeVisible(bool visible)
{
    setTitleBarVisible(visible);
    m_scrub->setVisible(visible && !m_cutLook);
    m_transport->setVisible(visible);
}

void ViewerPanel::setCutPageLook(bool on)
{
    m_cutLook = on;
    m_scrub->setVisible(!on);
    m_transport->setFixedHeight(on ? 44 : transportBarHeight());
    if (on)
        mergeToolRowIntoTitle(30);
    else {
        setToolRowVisible(true);
        setTitleHeightOverride(m_toolRowMerged ? m_toolRowTitleHeight : 0);
    }
}

void ViewerPanel::resizeEvent(QResizeEvent* event)
{
    PanelFrame::resizeEvent(event);
    fitTitleBar();
}

/// Without the Resolve look everything sits in one header row. In a narrow viewer the parts give
/// way one by one instead of covering each other; the menus keep every command.
void ViewerPanel::fitTitleBar()
{
    if (style::resolveLook() || m_toolRowMerged)
        return;
    auto* popOut = titleBar()->findChild<QToolButton*>(
        QStringLiteral("PanelPopOutButton"), Qt::FindDirectChildrenOnly);
    const auto set = [&](int level) {
        for (QComboBox* box : {m_zoomBox, m_qualityBox})
            box->setMinimumWidth(level > 0 ? kNarrowTitleCombo : metrics::kTitleComboMinWidth);
        if (popOut)
            popOut->setVisible(level < 2);
        m_zoomBox->setVisible(level < 3);
        m_qualityBox->setVisible(level < 4); // Playback > Playback Resolution has it too
        titleBar()->layout()->invalidate();
        return titleBar()->layout()->minimumSize().width() <= width();
    };
    int level = 0;
    while (level <= 4 && !set(level))
        ++level;
    // What the hidden parts left over goes to the quality box first: "Full Res" stays whole.
    const int spare = width() - titleBar()->layout()->minimumSize().width();
    if (level > 0 && level < 4 && spare > 0)
        m_qualityBox->setMinimumWidth(std::max(kNarrowTitleCombo,
            std::min(m_qualityBox->sizeHint().width(), kNarrowTitleCombo + spare)));
}

void ViewerPanel::mergeToolRowIntoTitle(int titleHeight)
{
    if (!m_toolRowMerged) {
        m_toolRowMerged = true;
        addTitleBarLeadingWidget(m_zoomBox);
        titleBarToolsLayout()->insertWidget(1, m_qualityBox);
        titleBarToolsLayout()->insertWidget(1, m_proxyLabel);
    }
    setToolRowVisible(false);
    m_toolRowTitleHeight = titleHeight;
    setTitleHeightOverride(titleHeight);
}

void ViewerPanel::setDeliverPageLook(bool on)
{
    setTitleHeightOverride(on ? 24 : 0);
    if (on && m_zoomBox->parentWidget() != titleBar()) {
        // One header row: zoom at the left, the name in the middle, quality and timecode at the
        // right (the second tool row of the other pages is not used here).
        QWidget* toolRow = m_zoomBox->parentWidget();
        addTitleBarLeadingWidget(m_zoomBox);
        addTitleBarWidget(m_proxyLabel);
        addTitleBarWidget(m_qualityBox);
        if (toolRow && toolRow != titleBar())
            toolRow->hide();
    }
    // The zoom and preview quality read as plain text with a chevron, not as boxes.
    m_zoomBox->setFrame(!on);
    m_qualityBox->setFrame(!on);
    m_scrub->setFixedHeight(on ? 26 : 20);
    m_transport->setFixedHeight(on ? 33 : transportBarHeight());
    if (m_marksLabel)
        m_marksLabel->setVisible(!on);
    if (on && !m_bigTimecode) {
        m_bigTimecode = new QLabel(m_timecode->text());
        m_bigTimecode->setObjectName(QStringLiteral("ViewerBigTimecode"));
        m_bigTimecode->setToolTip(tr("Current timecode"));
        m_bigTimecode->setContentsMargins(metrics::kSpaceM, 0, metrics::kSpaceL, 0);
        uifonts::bindLabel(m_bigTimecode, uifonts::Role::Title);
        QPalette pal = m_bigTimecode->palette();
        pal.setColor(QPalette::WindowText, schemeColors().text.lighter(135));
        m_bigTimecode->setPalette(pal);
        // Wide enough for every time: the digits of the interface font differ in width.
        m_bigTimecode->setMinimumWidth(std::max(110,
            m_bigTimecode->fontMetrics().horizontalAdvance(QStringLiteral("00:00:00:00"))
                + metrics::kSpaceM + metrics::kSpaceL));
        static_cast<QHBoxLayout*>(m_transport->layout())->insertWidget(0, m_bigTimecode);
    }
    m_largeTimecode = on;
    if (m_bigTimecode)
        m_bigTimecode->setVisible(on);
    fitMarksLabel();
}

void ViewerPanel::setHeaderRow(QWidget* row)
{
    if (auto* box = qobject_cast<QVBoxLayout*>(m_body->layout()))
        box->insertWidget(0, row);
}

void ViewerPanel::activate()
{
    if (s_active != this) {
        s_active = this;
        Q_EMIT activated();
    }
}

ViewerPanel* ViewerPanel::activeViewer()
{
    return s_active;
}

QList<ViewerPanel*> ViewerPanel::allViewers()
{
    return registry();
}

void ViewerPanel::zoomTargetToFit()
{
    auto owner = [](QWidget* w) -> ViewerPanel* {
        for (; w; w = w->parentWidget()) {
            if (auto* panel = qobject_cast<ViewerPanel*>(w); panel && registry().contains(panel))
                return panel;
        }
        return nullptr;
    };
    ViewerPanel* target = owner(QApplication::widgetAt(QCursor::pos()));
    if (!target)
        target = owner(QApplication::focusWidget());
    for (ViewerPanel* panel : registry()) {
        if (target ? panel == target : panel->isVisible())
            panel->zoomToFit();
    }
}

// ---- Events ----

void ViewerPanel::showEvent(QShowEvent* event)
{
    PanelFrame::showEvent(event);
    updateOutputClient();
    if (m_multicam)
        updateMulticam();
}

void ViewerPanel::hideEvent(QHideEvent* event)
{
    PanelFrame::hideEvent(event);
    if (m_engine) {
        m_engine->removeOutputClient(this);
        // What the viewer no longer shows stops playing (Resolve): the single viewer switching
        // to the other side, another page, a closed panel. The player keeps its position. A
        // minimised window (spontaneous hide) keeps playing, and so does an engine another
        // viewer still shows (closing the full-screen viewer over the timeline viewer).
        if (!event->spontaneous() && m_engine->isPlaying() && !m_engine->hasOutputClients())
            m_engine->pause();
    }
}

QString ViewerPanel::matchSourceKey(const QKeyEvent* key) const
{
    if (!m_ctx.actions || key->isAutoRepeat()) {
        return {};
    }
    const QKeySequence pressed(
        QKeyCombination(key->modifiers() & ~Qt::KeypadModifier, Qt::Key(key->key())));
    for (const QString& id : sourceKeyActionIds()) {
        if (!m_ctx.actions->contains(id)) {
            continue;
        }
        for (const QKeySequence& seq : m_ctx.actions->shortcuts(id)) {
            if (seq == pressed) {
                return id;
            }
        }
    }
    return {};
}

bool ViewerPanel::handleSourceKey(const QString& id)
{
    if (!m_player || !m_player->hasMedia()) {
        return false;
    }
    PlaybackEngine* e = m_player->engine();
    if (id == QLatin1String("mark.in")) {
        m_player->markInAtPosition();
    } else if (id == QLatin1String("mark.out")) {
        m_player->markOutAtPosition();
    } else if (id == QLatin1String("mark.clip")) {
        m_player->setMarks(0, e->duration());
    } else if (id == QLatin1String("mark.clear_in")) {
        m_player->clearIn();
    } else if (id == QLatin1String("mark.clear_out")) {
        m_player->clearOut();
    } else if (id == QLatin1String("mark.clear_both")) {
        m_player->clearBoth();
    } else if (id == QLatin1String("mark.go_to_in")) {
        e->goToIn();
    } else if (id == QLatin1String("mark.go_to_out")) {
        e->goToOut();
    } else if (id == QLatin1String("transport.go_to_start")) {
        e->goToStart();
        Q_EMIT goToStartRequested();
    } else if (id == QLatin1String("transport.go_to_end")) {
        e->goToEnd();
        Q_EMIT goToEndRequested();
    } else {
        return false;
    }
    return true;
}

bool ViewerPanel::event(QEvent* event)
{
    // A floating viewer moved to a screen with another scale: render at its new pixel size.
    if (event->type() == QEvent::DevicePixelRatioChange)
        m_resizeSettle->start();
    if (m_mode == Mode::Source
        && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        auto* key = static_cast<QKeyEvent*>(event);
        const QString id = m_player && m_player->hasMedia() ? matchSourceKey(key) : QString();
        if (!id.isEmpty()) {
            // Accepting the override suppresses the global (timeline) shortcut; the key then
            // arrives here as a KeyPress.
            if (event->type() == QEvent::KeyPress) {
                handleSourceKey(id);
            }
            event->accept();
            return true;
        }
    }
    return PanelFrame::event(event);
}

bool ViewerPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_transport && event->type() == QEvent::Resize)
        fitMarksLabel();
    if (watched != m_surface->widget()) {
        return PanelFrame::eventFilter(watched, event);
    }
    switch (event->type()) {
    case QEvent::Resize:
        if (m_offlineNotice && m_offlineNotice->isVisible())
            m_offlineNotice->resize(m_surface->widget()->size());
        if (m_waveform)
            m_waveform->setGeometry(m_surface->widget()->rect());
        // First size: at once (the first picture must come at the right size). Later sizes:
        // coalesced, see kResizeSettleMs.
        if (m_outputSized && m_resizeSettle->interval() > 0)
            m_resizeSettle->start();
        else
            updateOutputClient();
        break;
    case QEvent::MouseButtonPress: {
        activate();
        auto* mouse = static_cast<QMouseEvent*>(event);
        m_dragArmed = m_mode == Mode::Source && mouse->button() == Qt::LeftButton && m_player
            && m_player->hasMedia();
        m_dragStart = mouse->position().toPoint();
        break;
    }
    case QEvent::MouseMove: {
        auto* mouse = static_cast<QMouseEvent*>(event);
        if (m_dragArmed && (mouse->buttons() & Qt::LeftButton)
            && (mouse->position().toPoint() - m_dragStart).manhattanLength()
                >= QApplication::startDragDistance()) {
            m_dragArmed = false;
            startSourceDrag();
            return true;
        }
        break;
    }
    case QEvent::MouseButtonRelease:
        m_dragArmed = false;
        break;
    case QEvent::ContextMenu:
        activate(); // the marks and transport of the menu act on this viewer
        showContextMenu(static_cast<QContextMenuEvent*>(event)->globalPos());
        return true;
    default:
        break;
    }
    return PanelFrame::eventFilter(watched, event);
}

namespace {
const char* const kWaveformOnVideoKey = "viewer/waveformOnVideo";
} // namespace

bool ViewerPanel::waveformOnVideo()
{
    return QSettings().value(QLatin1String(kWaveformOnVideoKey), false).toBool();
}

void ViewerPanel::setWaveformOnVideo(bool on)
{
    if (on == waveformOnVideo())
        return;
    QSettings().setValue(QLatin1String(kWaveformOnVideoKey), on);
    for (ViewerPanel* viewer : registry())
        viewer->updateSourceAids();
}

QMimeData* ViewerPanel::sourceMime(SourcePart part) const
{
    const std::optional<SourceRange> range = sourceSelection();
    if (!range || m_customContent || m_multicam || !m_player)
        return nullptr; // a source tape range is not one media item
    const MediaItem& item = m_player->media();
    if (part != SourcePart::Both) {
        // The grips only exist for the parts the clip has (a still has no audio).
        const bool has = part == SourcePart::Video ? item.info.hasVideo
                                                   : item.info.hasAudio && !item.info.isStillImage;
        if (!has || item.kind != MediaItemKind::File)
            return nullptr;
    }
    // Payload contract: ui/common/DragMime.h (mime::SourceRange).
    QJsonObject json;
    json.insert(QStringLiteral("mediaId"), range->mediaId);
    json.insert(QStringLiteral("inUs"), double(range->inUs));
    json.insert(QStringLiteral("outUs"), double(range->outUs));
    if (part != SourcePart::Both)
        json.insert(QStringLiteral("parts"),
            part == SourcePart::Video ? QStringLiteral("video") : QStringLiteral("audio"));
    auto* data = new QMimeData;
    data->setData(
        QLatin1String(mime::SourceRange), QJsonDocument(json).toJson(QJsonDocument::Compact));
    return data;
}

SourceDragHandle* ViewerPanel::dragHandle(SourcePart part) const
{
    return part == SourcePart::Video ? m_dragVideo : part == SourcePart::Audio ? m_dragAudio : nullptr;
}

void ViewerPanel::updateSourceAids()
{
    if (m_mode != Mode::Source)
        return;
    const bool loaded = m_player && m_player->hasMedia() && !m_customContent && !m_multicam;
    const MediaItem* item = loaded ? &m_player->media() : nullptr;
    const bool file = item && item->kind == MediaItemKind::File;
    const bool video = file && item->info.hasVideo;
    const bool audio = file && item->info.hasAudio && !item->info.isStillImage;
    if (m_dragVideo)
        m_dragVideo->setVisible(video);
    if (m_dragAudio)
        m_dragAudio->setVisible(audio);
    if (!m_waveform)
        return;
    // Audio-only clips show their waveform across the viewer; clips with a picture only when
    // the option is on (translucent over the picture).
    const bool show = audio && (!video || waveformOnVideo());
    if (show) {
        QVector<int> channels;
        for (const media::AudioStreamInfo& s : item->info.audioStreams)
            channels.append(s.channels);
        if (channels.isEmpty())
            channels.append(item->info.audioChannels);
        m_waveform->setSource(item->path, channels);
        m_waveform->setStartUs(m_boundTimeline ? 0 : item->startUs());
        m_waveform->setOverlay(video);
        if (m_boundTimeline) {
            m_waveform->setTimeline(m_boundTimeline->data().duration(), m_boundTimeline->data().fps);
            m_waveform->setMarks(m_boundTimeline->data().markIn, m_boundTimeline->data().markOut);
        }
        m_waveform->setViewRange(m_scrub->viewFirst(), m_scrub->viewFrames());
    } else {
        m_waveform->setSource(QString(), {});
    }
    m_waveform->setVisible(show);
}

void ViewerPanel::startSourceDrag(SourcePart part)
{
    QMimeData* data = sourceMime(part);
    if (!data)
        return;
    auto* drag = new QDrag(this);
    drag->setMimeData(data);
    if (part == SourcePart::Audio) {
        // Audio only: the picture would be misleading, show the grip's icon.
        drag->setPixmap(m_dragAudio->icon().pixmap(QSize(32, 32)));
    } else {
        // The drag shows the picture, not the guides drawn over it (spec 41.12).
        const bool suppressed = GuideOverlay::isSuppressed();
        GuideOverlay::setSuppressed(true);
        const QPixmap picture = m_surface->widget()->grab(
            m_surface->pictureRect().intersected(m_surface->widget()->rect()));
        GuideOverlay::setSuppressed(suppressed);
        if (!picture.isNull()) {
            drag->setPixmap(picture.scaledToWidth(kDragPixmapWidth, Qt::SmoothTransformation));
        }
    }
    execCopyDrag(drag, "source viewer");
}

void ViewerPanel::setupGuides(QGridLayout* grid)
{
    // Guides, safe areas and grid over the picture (spec 41), in both viewer modes. Created
    // after the other overlays and lowered below them: the transform and mask controls draw
    // over the guides, while the guide gestures still win near a guide (event filter).
    m_guideOverlay = new GuideOverlay(m_ctx, m_surface, m_mode == Mode::Timeline);
    connect(m_guideOverlay, &GuideOverlay::pressed, this, [this] { activate(); });
    if (m_transformOverlay) {
        m_transformOverlay->setGuideOverlay(m_guideOverlay);
        m_guideOverlay->setControlProbe([this](QPointF pos) {
            return m_transformOverlay->handleAt(m_transformOverlay->mapFromParent(pos));
        });
    }
    m_rulerCorner = new QWidget;
    m_rulerCorner->setObjectName(QStringLiteral("ViewerRulerCorner"));
    m_rulerCorner->setFixedSize(ViewerRuler::kThickness, ViewerRuler::kThickness);
    m_rulerCorner->setAutoFillBackground(true);
    QPalette pal = m_rulerCorner->palette();
    pal.setColor(QPalette::Window, schemeColors().ruler);
    m_rulerCorner->setPalette(pal);
    m_rulerTop = new ViewerRuler(Qt::Horizontal, m_guideOverlay);
    m_rulerLeft = new ViewerRuler(Qt::Vertical, m_guideOverlay);
    grid->addWidget(m_rulerCorner, 0, 0);
    grid->addWidget(m_rulerTop, 0, 1);
    grid->addWidget(m_rulerLeft, 1, 0);
    auto applyRulers = [this] {
        const bool on = ViewerOverlaySettings::instance().options().showRulers;
        for (QWidget* w :
            {m_rulerCorner, static_cast<QWidget*>(m_rulerTop), static_cast<QWidget*>(m_rulerLeft)})
            w->setVisible(on);
    };
    applyRulers();
    connect(&ViewerOverlaySettings::instance(), &ViewerOverlaySettings::changed, this, applyRulers);
}

void ViewerPanel::updateGuideFrame()
{
    // Source viewers: guides, safe areas and grid in px of the clip shown, and none while no
    // clip is loaded (nothing to place). Timeline viewers use the timeline resolution.
    if (!m_guideOverlay || m_mode != Mode::Source)
        return;
    const bool loaded = (!m_sourceMediaId.isEmpty() || m_customContent) && m_boundTimeline;
    m_guideOverlay->setFrameSize(
        loaded ? QSize(m_boundTimeline->data().width, m_boundTimeline->data().height) : QSize());
}

} // namespace kk
