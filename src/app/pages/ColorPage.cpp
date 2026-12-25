// SPDX-License-Identifier: GPL-3.0-or-later
// ColorPage layout and wiring of the color.* commands.
#include "app/pages/ColorPage.h"

#include "core/EditOps.h"
#include "core/GradeGallery.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "ui/common/PopOut.h"
#include "ui/common/UiFonts.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/Icons.h"
#include "ui/color/ReferenceMatchDialog.h"
#include "ui/color/ColorBrowsers.h"
#include "ui/color/ColorFrameSource.h"
#include "ui/color/ColorGlyphs.h"
#include "ui/color/ColorKeyframes.h"
#include "ui/color/ColorSizing.h"
#include "ui/color/ColorLightbox.h"
#include "ui/color/ColorEffectsPanel.h"
#include "ui/color/ColorMagicMask.h"
#include "ui/color/ColorTracker.h"
#include "ui/color/ColorNodeEditor.h"
#include "ui/color/CameraRawPanel.h"
#include "ui/color/ColorMatchPanel.h"
#include "ui/color/ColorPalettes.h"
#include "ui/color/ColorSession.h"
#include "ui/color/ColorViewerOverlay.h"
#include "ui/color/ColorWidgets.h"
#include "ui/color/QualifierPick.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/PanelInfo.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/StyleTokens.h"
#include "ui/inspector/InspectorGlyphs.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/common/TimelineCommandSuspension.h"
#include "ui/help/Guide.h"
#include "ui/scopes/ScopeFeeder.h"
#include "ui/scopes/ScopeView.h"
#include "ui/viewer/ViewerSurface.h"

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QFrame>
#include <QPainter>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QSettings>
#include <QShowEvent>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <string_view>

namespace kk {

namespace {

/// Header height of the Gallery, viewer and Nodes panels (R21 measured: 23 px + line).
constexpr int kColorHeaderHeight = 24;
constexpr int kLowPage = 660; ///< px: below this the page's rows are packed tighter

/// Layout version of the saved splitter states (bump when the structure changes).
constexpr int kLayoutVersion = 3;
/// Node editor thumbnails.
constexpr QSize kNodeThumb(88, 50);
/// Quiet time before node thumbnails and the highlight follow an edit.
constexpr int kPictureDelayMs = 40;

QAction* registryAction(const AppContext& ctx, const QString& id)
{
    return ctx.actions && ctx.actions->contains(id) ? ctx.actions->action(id) : nullptr;
}

QToolButton* headerButton(const QString& text, const QString& name, QWidget* parent)
{
    auto* b = new QToolButton(parent);
    b->setObjectName(name);
    b->setText(text);
    b->setCheckable(true);
    b->setAutoRaise(true);
    b->setToolButtonStyle(Qt::ToolButtonTextOnly);
    b->setProperty("kkTab", true); // Kinoklip style: flat, red underline when checked (other styles ignore it)
    return b;
}

/// Icon-only variant of headerButton(): the glyph shows, @p name is the tooltip (and the text
/// assistive technology and tests read).
QToolButton* iconButton(ColorGlyph glyph, const QString& name, const QString& objectName,
    QWidget* parent)
{
    QToolButton* b = headerButton(name, objectName, parent);
    b->setIcon(colorGlyph(glyph));
    b->setToolButtonStyle(Qt::ToolButtonIconOnly);
    b->setIconSize(QSize(18, 18));
    b->setFixedSize(30, 26);
    b->setToolTip(name);
    return b;
}

/// A palette's header line: 24 px, darker than the panel, a hairline above and below
/// (Resolve: #212126 between two #090909 lines).
class PanelHeaderBar : public QWidget
{
public:
    explicit PanelHeaderBar(QWidget* parent)
        : QWidget(parent)
    {
        setFixedHeight(24);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        const QColor window = palette().color(QPalette::Window);
        p.fillRect(rect(), style::mix(window, Qt::black, 0.175));
        p.setPen(style::mix(window, Qt::black, 0.78));
        p.drawLine(0, 0, width(), 0);
        p.drawLine(0, height() - 1, width(), height() - 1);
    }
};

/// The palette's header line: a PanelHeaderBar in the Resolve look, a plain widget otherwise.
QWidget* makeHeaderLine(QWidget* parent)
{
    if (style::resolveLook())
        return new PanelHeaderBar(parent);
    return new QWidget(parent);
}

/// A 1 x 30 px divider between two icon cells of the palette bar (Resolve: a lighter grey line).
QFrame* paletteDivider(QWidget* parent)
{
    auto* sep = new QFrame(parent);
    sep->setObjectName(QStringLiteral("ColorPaletteSeparator"));
    sep->setFixedSize(1, 30);
    sep->setAutoFillBackground(true);
    QPalette pal = sep->palette();
    pal.setColor(QPalette::Window,
        style::mix(pal.color(QPalette::Window), pal.color(QPalette::WindowText), 0.15));
    sep->setPalette(pal);
    return sep;
}

/// The palette bar of one column. Its cells are 59 px wide as in Resolve while there is room; a
/// narrow column makes them narrower and drops the dividers, so the icons never overlap.
class PaletteRow final : public QWidget
{
public:
    using QWidget::QWidget;
    QSize minimumSizeHint() const override
    {
        return {int(cells().size()) * kMinCell, QWidget::minimumSizeHint().height()};
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        fit();
    }
    void showEvent(QShowEvent* event) override
    {
        QWidget::showEvent(event);
        fit();
    }

private:
    static constexpr int kCell = 59, kMinCell = 24, kDividerFrom = 40;
    QList<QToolButton*> cells() const { return findChildren<QToolButton*>(Qt::FindDirectChildrenOnly); }
    void fit()
    {
        const QList<QToolButton*> buttons = cells();
        if (buttons.isEmpty() || !layout())
            return;
        int lead = 0; // the space before the first icon of the centre palette
        QSpacerItem* spacer = layout()->count() > 0 ? layout()->itemAt(0)->spacerItem() : nullptr;
        if (spacer && spacer->expandingDirections() == Qt::Orientations {}) {
            const int want = property("kkLead").isValid() ? property("kkLead").toInt() : spacer->sizeHint().width();
            setProperty("kkLead", want);
            const int spare = width() - int(buttons.size()) * (kCell + 1);
            lead = std::clamp(spare, 0, want);
            spacer->changeSize(lead, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
        }
        const int cell = std::clamp((width() - lead) / int(buttons.size()) - 1, kMinCell, kCell);
        for (QToolButton* b : buttons)
            b->setFixedWidth(cell);
        for (QFrame* line : findChildren<QFrame*>(QStringLiteral("ColorPaletteSeparator"), Qt::FindDirectChildrenOnly))
            line->setVisible(cell >= kDividerFrom);
        layout()->invalidate();
    }
};

/// A row of checkable icon buttons that picks a page of a stack (the palette selectors). The
/// buttons keep the ids 0..n-1 of @p names; @p groups lists the ids in the order they are laid
/// out, with a thin separator between the groups.
QWidget* iconTabRow(QButtonGroup* group, const QStringList& names, const QList<ColorGlyph>& glyphs,
    const QList<QList<int>>& groups, const QString& objectPrefix, QWidget* parent)
{
    QWidget* row = style::resolveLook() ? new PaletteRow(parent) : new QWidget(parent);
    row->setObjectName(QStringLiteral("ColorPaletteBar"));
    auto* l = new QHBoxLayout(row);
    if (style::resolveLook()) {
        // Resolve's icon bar: every icon in its own 60 px cell, a 1 px divider between the cells.
        l->setContentsMargins(0, 3, 0, 3);
        l->setSpacing(0);
        bool first = true;
        for (qsizetype g = 0; g < groups.size(); ++g) {
            for (const int i : groups[g]) {
                if (!first)
                    l->addWidget(paletteDivider(row));
                first = false;
                QToolButton* b
                    = iconButton(glyphs[i], names[i], objectPrefix + QString::number(i), row);
                b->setIconSize(QSize(26, 26));
                b->setFixedSize(59, 30);
                group->addButton(b, i);
                l->addWidget(b);
            }
        }
    } else {
        l->setContentsMargins(4, 3, 4, 3);
        l->setSpacing(1);
        for (qsizetype g = 0; g < groups.size(); ++g) {
            if (g > 0) {
                auto* sep = new QFrame(row);
                sep->setObjectName(QStringLiteral("ColorPaletteSeparator"));
                sep->setFrameShape(QFrame::VLine);
                sep->setFrameShadow(QFrame::Plain);
                sep->setFixedHeight(16);
                l->addSpacing(4);
                l->addWidget(sep);
                l->addSpacing(4);
            }
            for (const int i : groups[g]) {
                QToolButton* b
                    = iconButton(glyphs[i], names[i], objectPrefix + QString::number(i), row);
                b->setFixedSize(28, 24);
                group->addButton(b, i);
                l->addWidget(b);
            }
        }
    }
    group->setExclusive(true);
    if (!groups.isEmpty() && !groups.first().isEmpty())
        group->button(groups.first().first())->setChecked(true);
    return row;
}

/// Gives @p w the tooltip @p text with the current key of command @p id (it follows Keyboard
/// Customization).
void toolTipWithKey(const AppContext& ctx, QWidget* w, const char* id, const QString& text)
{
    if (ctx.actions && ctx.actions->contains(QLatin1String(id)))
        ctx.actions->bindToolTip(w, QLatin1String(id), text);
    else
        w->setToolTip(text);
}

/// True when @p w takes typed text (the page then leaves the keys to it).
bool isTextInput(const QWidget* w)
{
    return qobject_cast<const QLineEdit*>(w) || qobject_cast<const QAbstractSpinBox*>(w)
        || qobject_cast<const QPlainTextEdit*>(w);
}

} // namespace

ColorPage::ColorPage(AppContext& ctx, QWidget* parent)
    : Page(parent)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("ColorPage"));
    m_session = new ColorSession(ctx, this);
    m_frames = new ColorFrameSource(ctx.playback, ctx.project, m_session, this);
    m_pictureTimer = new QTimer(this);
    m_pictureTimer->setSingleShot(true);
    m_pictureTimer->setInterval(kPictureDelayMs);
    connect(m_pictureTimer, &QTimer::timeout, this, &ColorPage::refreshPictures);

    // ---- Top: gallery | viewer | nodes ----
    m_gallery = new ColorGallery(m_session, ctx.project);
    setPanelInfo(m_gallery, tr("Gallery"),
        tr("The stills grabbed from graded clips, in albums (Stills, PowerGrade for every project, "
           "Memories A to Z); use one to compare in the viewer or copy its grade."));
    m_galleryFrame = new PanelFrame(tr("Gallery"));
    if (style::resolveLook())
        m_galleryFrame->setTitleHeightOverride(kColorHeaderHeight);
    m_galleryFrame->setContentWidget(m_gallery);
    if (QAction* grab = registryAction(ctx, QStringLiteral("color.grab_still")))
        m_galleryFrame->addTitleBarAction(grab);

    QWidget* viewer = buildViewer();

    m_nodes = new ColorNodeEditor(m_session, ctx.actions);
    setPanelInfo(m_nodes, tr("Nodes"), tr("The node graph of the grade of the current clip."));
    m_nodesFrame = new PanelFrame(tr("Nodes"));
    if (style::resolveLook())
        m_nodesFrame->setTitleHeightOverride(kColorHeaderHeight);
    m_nodesFrame->setContentWidget(m_nodes);
    // The nodes header names what the graph grades (Clip or Timeline), at its right like Resolve.
    m_nodesMode = new QLabel(tr("Clip"));
    m_nodesMode->setObjectName(QStringLiteral("ColorNodesMode"));
    m_nodesFrame->addTitleBarWidget(m_nodesMode);
    m_top = new PanelSplitter(Qt::Horizontal);
    m_top->setObjectName(QStringLiteral("ColorTopSplitter"));
    m_top->addWidget(m_galleryFrame);
    m_top->addWidget(viewer);
    m_top->addWidget(m_nodesFrame);
    m_top->setStretchFactor(0, 0);
    m_top->setStretchFactor(1, 1);
    m_top->setStretchFactor(2, 0);
    m_top->setCollapsible(1, false);

    // ---- Middle: clips strip + mini timeline ----
    m_middle = new QWidget;
    m_middle->setObjectName(QStringLiteral("ColorMiddle"));
    auto* ml = new QVBoxLayout(m_middle);
    ml->setContentsMargins(0, 0, 0, 0);
    ml->setSpacing(0);
    m_strip = new ColorClipStrip(m_session, ctx.project, m_frames);
    setPanelInfo(m_strip, tr("Clips"),
        tr("Every clip of the timeline as a thumbnail; click one to grade it."));
    m_mini = new ColorMiniTimeline(m_session, ctx.project);
    setPanelInfo(m_mini, tr("Timeline"),
        tr("The video tracks fitted to the width; click or drag to move the playhead."));
    m_mini->setFixedHeight(style::resolveLook() ? 77 : 46); // Resolve: ruler and three track rows
    ml->addWidget(m_strip);
    ml->addWidget(m_mini);
    m_middle->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    // ---- Bottom: palettes | scopes / key ----
    buildPalettes();
    m_scopes = new ScopesPanel(QStringLiteral("colorPage/scopeType"));
    setPanelInfo(
        m_scopes, tr("Scopes"), tr("A scope of the picture; choose the type from its menu."));
    m_feeder = new ScopeFeeder(ctx.playback, this);
    connect(m_feeder, &ScopeFeeder::imageReady, m_scopes, &ScopesPanel::setImage);
    m_key = new KeyPanel(m_session, m_frames);
    setPanelInfo(m_key, tr("Key"),
        tr("The key output gain of the current node, qualifier invert and a small view of the "
           "key."));
    m_rightStack = new QStackedWidget;
    m_rightStack->addWidget(m_scopes);
    m_rightStack->addWidget(m_key);
    m_rightStack->addWidget(m_keyframes);
    auto* right = new QWidget;
    auto* rl = new QVBoxLayout(right);
    rl->setContentsMargins(0, 0, 0, 0);
    rl->setSpacing(0);
    m_rightButtons = new QButtonGroup(this);
    QWidget* rightBar = iconTabRow(m_rightButtons, {tr("Scopes"), tr("Key")},
        {ColorGlyph::Scopes, ColorGlyph::Key}, {{0, 1}}, QStringLiteral("ColorRightTab_"), nullptr);
    // Keyframes sits in the right group too (page 3 of the right panel).
    auto* rightBarLayout = static_cast<QHBoxLayout*>(rightBar->layout());
    QToolButton* kfTab = iconButton(ColorGlyph::Keyframes, tr("Keyframes"),
        QStringLiteral("ColorPaletteTab_%1").arg(int(Palette::Keyframes)), rightBar);
    m_rightButtons->addButton(kfTab, 2);
    if (style::resolveLook()) {
        kfTab->setFixedSize(59, 30);
        kfTab->setIconSize(QSize(26, 26));
        rightBarLayout->addWidget(paletteDivider(rightBar));
        rightBarLayout->addWidget(kfTab);
        rightBarLayout->insertStretch(0, 1); // Resolve right-aligns this group
    } else {
        kfTab->setFixedSize(28, 24);
        rightBarLayout->addWidget(kfTab);
        rightBarLayout->addStretch(1);
    }
    m_columnBar[2] = rightBar;
    // The Keyframes page has its own header line (name and Reset) above it.
    QWidget* rightHeader = makeHeaderLine(right);
    rightHeader->setObjectName(QStringLiteral("ColorPaletteHeader"));
    auto* rhl = new QHBoxLayout(rightHeader);
    rhl->setContentsMargins(style::resolveLook() ? 10 : 6, 0, 4, 0);
    rhl->setSpacing(2);
    if (style::resolveLook())
        rightHeader->setFixedHeight(24);
    m_columnTitle[2] = new QLabel(tr("Keyframes"), rightHeader);
    if (style::resolveLook())
        uifonts::bindLabel(m_columnTitle[2], uifonts::Role::PanelTitle);
    m_columnTitle[2]->setObjectName(QStringLiteral("ColorPaletteTitle_2"));
    m_columnReset[2] = makeReset(rightHeader, 2);
    rhl->addWidget(m_columnTitle[2]);
    rhl->addStretch(1);
    rhl->addWidget(m_columnReset[2]);
    rightHeader->hide();
    rl->addWidget(rightHeader);
    rl->addWidget(m_rightStack, 1);
    connect(m_rightButtons, &QButtonGroup::idClicked, this, [this](int id) {
        if (id == 2)
            showPalette(Palette::Keyframes);
        else
            showRightPage(id);
    });
    m_scopesFrame = new PanelFrame(tr("Scopes"));
    m_scopesFrame->setContentWidget(right);
    m_scopesFrame->setTitleBarVisible(false); // the Scopes / Key / Keyframes tabs are the header

    // Resolve's bottom row: the left palette, the centre palette and the right one side by side.
    m_bottom = new PanelSplitter(Qt::Horizontal);
    m_bottom->setObjectName(QStringLiteral("ColorBottomSplitter"));
    m_bottom->addWidget(m_leftFrame);
    m_bottom->addWidget(m_centreFrame);
    m_bottom->addWidget(m_scopesFrame);
    m_bottom->setStretchFactor(0, 37);
    m_bottom->setStretchFactor(1, 36);
    m_bottom->setStretchFactor(2, 27);
    m_bottom->setCollapsible(0, false);
    m_bottom->setCollapsible(1, false);

    m_rows = new PanelSplitter(Qt::Vertical);
    m_rows->setObjectName(QStringLiteral("ColorRowsSplitter"));
    m_rows->addWidget(m_top);
    m_rows->addWidget(m_middle);
    // One thin icon bar across the whole bottom area: the left palette's icons over the left
    // panel, the centre palette's over the centre panel, the right group over the right panel.
    auto* bottomArea = new QWidget;
    bottomArea->setObjectName(QStringLiteral("ColorBottomArea"));
    auto* bal = new QVBoxLayout(bottomArea);
    bal->setContentsMargins(0, 0, 0, 0);
    bal->setSpacing(0);
    m_paletteBar = new QWidget(bottomArea);
    m_paletteBar->setObjectName(QStringLiteral("ColorPaletteBarRow"));
    m_paletteBar->setFixedHeight(style::resolveLook() ? 36 : 32);
    auto* pbl = new QHBoxLayout(m_paletteBar);
    pbl->setContentsMargins(0, 0, 0, 0);
    pbl->setSpacing(0);
    for (QWidget* section : m_columnBar) {
        section->setParent(m_paletteBar);
        pbl->addWidget(section);
    }
    pbl->setStretch(2, 1);
    bal->addWidget(m_paletteBar);
    bal->addWidget(m_bottom, 1);
    connect(m_primaries, &PrimariesPanel::modeChanged, this, [this] {
        if (paletteOfColumn(0) == Palette::Primaries)
            updateColumnTitle(0);
    });
    connect(m_curves, &ColorCurvesPanel::modeChanged, this, [this] {
        if (paletteOfColumn(1) == Palette::Curves)
            updateColumnTitle(1);
    });
    updateColumnTitle(0);
    updateColumnTitle(1);
    m_leftFrame->installEventFilter(this);
    m_centreFrame->installEventFilter(this);
    m_rows->addWidget(bottomArea);
    m_rows->setStretchFactor(0, 5);
    m_rows->setStretchFactor(1, 0);
    m_rows->setStretchFactor(2, 4);
    m_rows->setCollapsible(0, false);
    m_rows->setCollapsible(2, false);
    // The default proportions hold at every window size until a handle is dragged (the window
    // is often maximised only after the first show).
    for (QSplitter* splitter : {static_cast<QSplitter*>(m_rows), static_cast<QSplitter*>(m_top),
             static_cast<QSplitter*>(m_bottom)})
        connect(splitter, &QSplitter::splitterMoved, this, [this] { m_defaultSizes = false; });
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_rows);

    // ---- Wiring ----
    if (ctx.playback) {
        connect(ctx.playback, &PlaybackEngine::frameReady, this, [this](const RenderedFramePtr& f) {
            if (isVisible() && f)
                m_surface->setRenderedFrame(f);
        });
    }
    connect(ctx.project->timeline(), &Timeline::changed, this, [this] {
        const TimelineData& d = m_ctx.project->timeline()->data();
        m_surface->setAspect(QSize(d.width, d.height));
        updateHeader();
        updateTimecode(); // the starting timecode may have changed
    });
    connect(ctx.project->timeline(), &Timeline::playheadChanged, this, &ColorPage::updateTimecode);
    connect(m_session, &ColorSession::clipChanged, this, &ColorPage::updateHeader);
    connect(m_session, &ColorSession::clipChanged, this, &ColorPage::applyLoopRange);
    connect(m_session, &ColorSession::gradeChanged, this, &ColorPage::updateHeader);
    connect(m_session, &ColorSession::bypassAllChanged, this, &ColorPage::updateHeader);
    connect(m_session, &ColorSession::gradeChanged, m_pictureTimer, qOverload<>(&QTimer::start));
    connect(
        m_session, &ColorSession::selectedNodeChanged, m_pictureTimer, qOverload<>(&QTimer::start));
    connect(m_frames, &ColorFrameSource::inputChanged, m_pictureTimer, qOverload<>(&QTimer::start));
    connect(m_preClipButton, &QToolButton::toggled, this, [this](bool on) {
        if (on)
            m_session->setTarget(ColorSession::Target::GroupPre);
    });
    connect(m_postClipButton, &QToolButton::toggled, this, [this](bool on) {
        if (on)
            m_session->setTarget(ColorSession::Target::GroupPost);
    });
    connect(m_targetButton, &QToolButton::toggled, this, [this](bool timeline) {
        // Unchecked because a group graph was picked: that button sets the target.
        if (!timeline && !m_clipButton->isChecked())
            return;
        m_session->setTarget(
            timeline ? ColorSession::Target::Timeline : ColorSession::Target::Clip);
    });
    connect(m_bypassButton, &QToolButton::toggled, m_session, &ColorSession::setBypassAll);
    connect(m_gallery, &ColorGallery::wipeStillChanged, this, [this](quint64 id) {
        if (id && !m_wipeOn) {
            setWipe(true);
            return;
        }
        if (!id && m_wipeOn) {
            setWipe(false);
            return;
        }
        updateWipe();
    });
    connect(m_ctx.project->gallery(), &GradeGallery::changed, this, &ColorPage::updateWipe);
    connect(m_ctx.project->powerGrades()->gallery(), &GradeGallery::changed, this,
        &ColorPage::updateWipe);
    connect(m_overlay, &ColorViewerOverlay::pickRequested, this, &ColorPage::pickFromViewer);
    auto syncPickMode = [this] { syncViewerPick(); };
    connect(m_qualifier, &QualifierPanel::pickModeChanged, this, syncPickMode);
    connect(m_curves, &ColorCurvesPanel::pickModeChanged, this, syncPickMode);
    connect(m_qualifier, &QualifierPanel::highlightModeChanged, this, &ColorPage::refreshPictures);
    connect(m_qualifier->highlightButton(), &QToolButton::toggled, this, &ColorPage::setHighlight);
    connect(m_highlightButton, &QToolButton::toggled, this, &ColorPage::setHighlight);
    connect(m_wipeButton, &QToolButton::toggled, this, &ColorPage::setWipe);
    connect(m_splitButton, &QToolButton::toggled, this, [this](bool on) {
        setSplitMode(on ? m_lastSplit : ColorSplitScreen::Mode::Off);
    });
    connectActions();
    updateHeader();
    updateTimecode();

    addPopOut(QStringLiteral("gallery"), m_galleryFrame, tr("Gallery"), ctx.actions);
    addPopOut(QStringLiteral("viewer"), m_viewerFrame, tr("Viewer"), ctx.actions);
    addPopOut(QStringLiteral("nodes"), m_nodesFrame, tr("Nodes"), ctx.actions);
    PopOut* scopes = addPopOut(QStringLiteral("scopes"), m_scopesFrame, tr("Scopes"), ctx.actions);
    addPopOut(QStringLiteral("timeline"), m_middle, tr("Timeline"), ctx.actions);
    // The Scopes panel has no title bar: its button sits with the tabs.
    auto* popButton = new QToolButton(rightBar);
    popButton->setObjectName(QStringLiteral("ColorScopesPopOut"));
    popButton->setDefaultAction(scopes->toggleAction());
    popButton->setAutoRaise(true);
    popButton->setFocusPolicy(Qt::NoFocus);
    rightBarLayout->addWidget(popButton);

    // In-app help (F1, the "?" buttons): the guide's Color page articles (docs/guide/index.json).
    m_galleryFrame->setPanelKey(QStringLiteral("color_gallery"));
    m_nodesFrame->setPanelKey(QStringLiteral("color_nodes"));
    m_scopesFrame->setPanelKey(QStringLiteral("color_scopes"));
    const std::pair<QWidget*, const char*> helpContexts[] = {{m_primaries, "color_primaries"},
        {m_curves, "color_curves"}, {m_qualifier, "color_qualifier"}, {m_windows, "color_windows"},
        {m_luts, "color_luts"}, {m_strip, "color_clips"}, {m_magicMask, "color_magic_mask"}};
    for (const auto& [widget, key] : helpContexts)
        guide::setHelpContext(widget, QStringLiteral("panel:") + QLatin1String(key));

    // No Edit page timeline here: its editing commands are off while the page is shown (so
    // Ctrl+D is Enable / Disable Node, Ctrl+C copies the grade); the transport, page keys,
    // undo and the color.* commands stay.
    new TimelineCommandSuspension(this, ctx.actions);
}

ColorPage::~ColorPage()
{
    if (m_filterInstalled)
        qApp->removeEventFilter(this);
    if (m_ctx.playback)
        m_ctx.playback->removeOutputClient(this);
}

QWidget* ColorPage::buildViewer()
{
    m_viewerFrame = new PanelFrame(QString());
    if (style::resolveLook())
        m_viewerFrame->setTitleHeightOverride(kColorHeaderHeight);
    setPanelInfo(m_viewerFrame, tr("Viewer"),
        tr("The graded picture at the playhead, with transport controls."));
    m_viewerFrame->setTitleCentered(true);
    // Leading: Clip / Timeline grade.
    auto* targets = new QWidget;
    auto* tl = new QHBoxLayout(targets);
    tl->setContentsMargins(0, 0, 0, 0);
    tl->setSpacing(0);
    m_clipButton = iconButton(
        ColorGlyph::ClipMode, tr("Clip"), QStringLiteral("ColorClipTargetButton"), targets);
    m_clipButton->setToolTip(tr("Grade the clip under the playhead"));
    m_targetButton = iconButton(
        ColorGlyph::TimelineMode, tr("Timeline"), QStringLiteral("ColorTargetButton"), targets);
    m_targetButton->setToolTip(tr("Grade the whole timeline (applied after the clip grades)"));
    auto* group = new QButtonGroup(targets);
    // The graphs of the clip's group (spec 315), in the render order; shown for grouped clips.
    m_preClipButton
        = headerButton(tr("Pre-Clip"), QStringLiteral("ColorPreClipButton"), targets);
    m_preClipButton->setToolTip(
        tr("Grade every clip of the group before its own grade (Group Pre-Clip)"));
    m_postClipButton
        = headerButton(tr("Post-Clip"), QStringLiteral("ColorPostClipButton"), targets);
    m_postClipButton->setToolTip(
        tr("Grade every clip of the group after its own grade (Group Post-Clip)"));
    m_preClipButton->hide();
    m_postClipButton->hide();
    group->addButton(m_preClipButton);
    group->addButton(m_clipButton);
    group->addButton(m_postClipButton);
    group->addButton(m_targetButton);
    group->setExclusive(true);
    m_clipButton->setChecked(true);
    tl->addWidget(m_preClipButton);
    tl->addWidget(m_clipButton);
    tl->addWidget(m_postClipButton);
    tl->addWidget(m_targetButton);
    m_viewerFrame->addTitleBarLeadingWidget(targets);
    m_highlightButton = iconButton(
        ColorGlyph::Highlight, tr("Highlight"), QStringLiteral("ColorHighlightButton"), nullptr);
    toolTipWithKey(m_ctx, m_highlightButton, "color.highlight", tr("Show the current node's key"));
    m_wipeButton = iconButton(
        ColorGlyph::Wipe, tr("Wipe"), QStringLiteral("ColorWipeButton"), nullptr);
    toolTipWithKey(
        m_ctx, m_wipeButton, "color.wipe", tr("Split the viewer with the selected gallery still"));
    // Split Screen: the button toggles it in the mode last used, the arrow picks the mode
    // (Selected Clips, Timeline) or the gallery wipe.
    auto* splitBox = new QWidget;
    auto* splitLayout = new QHBoxLayout(splitBox);
    splitLayout->setContentsMargins(0, 0, 0, 0);
    splitLayout->setSpacing(0);
    m_splitButton = iconButton(
        ColorGlyph::Split, tr("Split"), QStringLiteral("ColorSplitButton"), splitBox);
    toolTipWithKey(m_ctx, m_splitButton, "color.split_screen",
        tr("Show several clips side by side in the viewer (View > Split Screen)"));
    m_splitMenuButton = new QToolButton(splitBox);
    m_splitMenuButton->setObjectName(QStringLiteral("ColorSplitMenuButton"));
    m_splitMenuButton->setAutoRaise(true);
    m_splitMenuButton->setPopupMode(QToolButton::InstantPopup);
    m_splitMenuButton->setToolTip(tr("Split screen mode"));
    auto* splitMenu = new QMenu(m_splitMenuButton);
    for (const char* id : {"color.split_selected", "color.split_timeline"}) {
        if (QAction* a = registryAction(m_ctx, QLatin1String(id)))
            splitMenu->addAction(a);
    }
    splitMenu->addSeparator();
    if (QAction* a = registryAction(m_ctx, QStringLiteral("color.wipe")))
        splitMenu->addAction(a);
    m_splitMenuButton->setMenu(splitMenu);
    splitLayout->addWidget(m_splitButton);
    splitLayout->addWidget(m_splitMenuButton);
    m_viewerFrame->addTitleBarWidget(splitBox);
    m_bypassButton = iconButton(
        ColorGlyph::Bypass, tr("Bypass"), QStringLiteral("ColorBypassButton"), nullptr);
    toolTipWithKey(
        m_ctx, m_bypassButton, "color.bypass_all", tr("Bypass every grade in the viewers"));
    m_viewerFrame->addTitleBarWidget(m_highlightButton);
    m_viewerFrame->addTitleBarWidget(m_wipeButton);
    m_viewerFrame->addTitleBarWidget(m_bypassButton);

    auto* body = new QWidget;
    auto* bl = new QVBoxLayout(body);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(0);
    m_title = new QLabel; // kept for the header text (tests read the frame title)
    m_title->setObjectName(QStringLiteral("ColorViewerTitle"));
    m_title->hide();
    bl->addWidget(m_title);
    m_surface = ViewerSurface::create(body);
    // The viewer area is a stack: the picture, or the Lightbox grid.
    m_viewerStack = new QStackedWidget(body);
    m_viewerStack->setObjectName(QStringLiteral("ColorViewerStack"));
    m_viewerStack->addWidget(m_surface->widget());
    m_lightbox = new ColorLightbox(m_session, m_ctx.project, m_frames, m_viewerStack);
    m_viewerStack->addWidget(m_lightbox);
    connect(m_lightbox, &ColorLightbox::closeRequested, this, [this] { setLightbox(false); });
    bl->addWidget(m_viewerStack, 1);
    const TimelineData& data = m_ctx.project->timeline()->data();
    m_surface->setAspect(QSize(data.width, data.height));
    m_overlay = new ColorViewerOverlay(m_session, m_ctx.project, m_surface);
    m_split = new ColorSplitScreen(m_session, m_ctx.project, m_frames, m_surface);

    // Transport.
    auto* transport = new QWidget;
    transport->setObjectName(QStringLiteral("ColorTransport"));
    auto* trl = new QHBoxLayout(transport);
    trl->setContentsMargins(6, 1, 6, 1);
    trl->setSpacing(1);
    trl->addStretch(1);
    for (const char* id : {"transport.go_to_start", "transport.prev_edit", "transport.prev_frame",
             "transport.play_reverse", "transport.shuttle_stop", "transport.play_pause",
             "transport.next_frame", "transport.next_edit", "transport.go_to_end",
             "transport.loop"}) {
        if (QAction* a = registryAction(m_ctx, QLatin1String(id))) {
            auto* b = new QToolButton(transport);
            b->setDefaultAction(a);
            b->setAutoRaise(true);
            b->setFocusPolicy(Qt::NoFocus); // keys stay with the page, like the Edit viewer
            b->setToolButtonStyle(Qt::ToolButtonIconOnly);
            b->setIconSize(QSize(metrics::kTransportIconSize, metrics::kTransportIconSize));
            b->setObjectName(QStringLiteral("ColorTransport_") + QLatin1String(id));
            if (id == std::string_view("transport.play_reverse"))
                a->setIcon(colorGlyph(ColorGlyph::PlayReverse)); // the button follows its action
            else if (a->icon().isNull())
                b->setText(a->text().remove(QLatin1Char('&')));
            trl->addWidget(b);
        }
    }
    // Play and Play Reverse: the one whose direction runs shows Pause (#105). Their own buttons, not
    // their actions', because the menu entries and the Space key keep their icon and behaviour.
    if (m_ctx.playback) {
        const auto direction = [this, transport](const char* id, bool forward) {
            auto* b = transport->findChild<QToolButton*>(QStringLiteral("ColorTransport_") + QLatin1String(id));
            if (!b || !b->defaultAction())
                return;
            QAction* action = b->defaultAction();
            const QIcon still = action->icon();
            const QString tip = action->toolTip();
            b->removeAction(action);
            b->setIcon(still);
            b->setText(action->text().remove(QLatin1Char('&')));
            b->setToolTip(tip);
            connect(b, &QToolButton::clicked, this, [this, forward] {
                forward ? m_ctx.playback->pressPlay() : m_ctx.playback->pressPlayReverse();
            });
            connect(m_ctx.playback, &PlaybackEngine::rateChanged, b, [b, still, forward](double rate) {
                b->setIcon((forward ? rate > 0.0 : rate < 0.0) ? icon(QStringLiteral("pause")) : still);
            });
        };
        direction("transport.play_pause", true);
        direction("transport.play_reverse", false);
    }
    trl->addStretch(1);
    m_timecode = new QLabel(transport);
    m_timecode->setObjectName(QStringLiteral("ColorTimecode"));
    m_timecode->setFont(uifonts::choice() == uifonts::Choice::System
            ? uifonts::font(uifonts::Role::Mono)
            : uifonts::font(uifonts::Role::ViewerTimecode, m_timecode->font()));
    trl->addWidget(m_timecode);
    bl->addWidget(transport);
    m_viewerFrame->setContentWidget(body);
    return m_viewerFrame;
}

void ColorPage::buildPalettes()
{
    m_primaries = new PrimariesPanel(m_session);
    setPanelInfo(
        m_primaries, tr("Primaries"), tr("Primary colour correction of the current node."));
    connect(m_primaries, &PrimariesPanel::autoColorRequested, this, [this] {
        // An ungraded clip's node 01 does not exist yet: the first edit creates it.
        const GradeNode* n = m_session->currentNode();
        if (n && n->isMixer())
            return;
        const quint64 id = n ? n->id : 0;
        m_session->autoColor(id, m_frames->nodeInput(id));
    });
    m_log = new PrimariesPanel(m_session, nullptr, PrimariesPanel::Kind::Log);
    setPanelInfo(m_log, tr("Log"),
        tr("Log wheels of the current node: Shadow, Midtone, Highlight and Offset with the Low "
           "and High Range of the zones."));
    m_curves = new ColorCurvesPanel(m_session);
    setPanelInfo(m_curves, tr("Curves"), tr("Curve adjustments of the current node."));
    m_qualifier = new QualifierPanel(m_session);
    setPanelInfo(m_qualifier, tr("Qualifier"),
        tr("Selects part of the picture by hue, saturation and luminance for the current node."));
    toolTipWithKey(m_ctx, m_qualifier->highlightButton(), "color.highlight",
        QualifierPanel::tr("Show the node's key in the viewer"));
    m_windows = new WindowsPanel(m_session);
    setPanelInfo(m_windows, tr("Windows"),
        tr("Circle, linear, polygon and gradient windows that limit the current node to part of "
           "the picture."));
    m_luts = new LutBrowser(m_session);
    const auto matchReference = [this](quint64 still) {
        ReferenceMatchDialog dialog(m_session, m_ctx.project, m_frames, still, window());
        dialog.exec();
        m_luts->rescan();
    };
    connect(m_luts, &LutBrowser::matchRequested, this, [matchReference] { matchReference(0); });
    connect(m_gallery, &ColorGallery::matchRequested, this, matchReference);
    setPanelInfo(
        m_luts, tr("LUTs"), tr("Browser of .cube look-up tables; apply one to the current node."));
    m_blur = new BlurPanel(m_session);
    setPanelInfo(m_blur, tr("Blur"),
        tr("Blur, Sharpen and Mist the current node's picture; windows and the qualifier limit "
           "it."));
    m_motionEffects = new MotionEffectsPanel(m_session);
    setPanelInfo(m_motionEffects, tr("Motion Effects"),
        tr("Temporal and spatial noise reduction and motion blur of the whole clip."));
    m_tracker = new ColorTrackerPanel(m_session, m_ctx.playback, m_ctx.project);
    setPanelInfo(m_tracker, tr("Tracker"),
        tr("Track a window so it follows the subject, or stabilize the clip."));
    m_magicMask = new ColorMagicMaskPanel(m_session, m_ctx.playback, m_ctx.project);
    setPanelInfo(m_magicMask, tr("Magic Mask"),
        tr("Outline a person or object (Optional AI) and follow it through the clip; the mask "
           "limits the current node."));
    m_effects = new ColorEffectsPanel(m_session);
    setPanelInfo(m_effects, tr("Effects"),
        tr("Video effects and OpenFX plugins for the current node; its windows and qualifier "
           "limit them. Double-click one or drag it onto a node."));
    connect(m_magicMask, &ColorMagicMaskPanel::toolChanged, this, [this] { syncViewerPick(); });
    connect(m_magicMask, &ColorMagicMaskPanel::maskChanged, this, &ColorPage::refreshPictures);
    connect(m_magicMask, &ColorMagicMaskPanel::maskChanged, m_overlay,
        qOverload<>(&QWidget::update));
    m_overlay->setPromptProvider([this] {
        QVector<ColorViewerOverlay::PromptMark> marks;
        if (m_magicMask && currentPalette() == Palette::MagicMask) {
            for (const auto& p : m_magicMask->promptsForViewer())
                marks.push_back({p.pos, p.positive, p.box});
        }
        return marks;
    });
    m_colorMatch = new ColorMatchPanel(m_session, m_frames, m_overlay);
    setPanelInfo(m_colorMatch, tr("Color Match"),
        tr("Correct the picture from a ColorChecker chart in it: put the grid on the chart, "
           "choose the gammas and press Match."));
    m_cameraRaw = new CameraRawPanel(m_ctx, m_session);
    setPanelInfo(m_cameraRaw, tr("Camera Raw"),
        tr("How the camera RAW clip is developed: white balance, exposure, highlights, shadows, "
           "sharpness and decode quality."));
    m_rgbMixer = new RgbMixerPanel(m_session);
    setPanelInfo(m_rgbMixer, tr("RGB Mixer"),
        tr("Mix the red, green and blue channels of the current node, or make it monochrome."));
    m_agx = new AgxPanel(m_session);
    setPanelInfo(m_agx, tr("AgX"),
        tr("Tone map the current node with AgX, Blender's view transform."));
    m_warper = new WarperPanel(m_session);
    setPanelInfo(m_warper, tr("Color Warper"),
        tr("Drag pins on the Hue - Sat and Chroma - Luma grids to move colours smoothly."));
    m_hdr = new HdrPanel(m_session);
    setPanelInfo(m_hdr, tr("HDR"),
        tr("Colour wheels and exposure for the Shadow, Light, Highlight and Specular zones of the "
           "picture, Global and a Black Offset."));
    m_sizing = new SizingPanel(m_session);
    setPanelInfo(m_sizing, tr("Sizing"),
        tr("Zoom, Pan, Tilt, Rotate, Width, Height and Flip of the clip (Input Sizing, the same "
           "values as the Edit page Inspector's Transform) or of the whole timeline (Output "
           "Sizing)."));
    m_keyframes = new ColorKeyframesPanel(m_session);
    setPanelInfo(m_keyframes, tr("Keyframes"),
        tr("The keyframes of the grade's nodes and of the Sizing values; Static keys hold, "
           "Dynamic keys change smoothly to the next one."));
    const QStringList names {tr("Primaries"), tr("Curves"), tr("Qualifier"), tr("Windows"),
        tr("LUTs"), tr("Blur"), tr("Tracker"), tr("RGB Mixer"), tr("AgX"), tr("Log"),
        tr("Color Warper"), tr("HDR"), tr("Sizing"), tr("Keyframes"), tr("Magic Mask"), tr("Effects"), tr("Motion Effects"),
        tr("Color Match"), tr("Camera Raw")};
    const QList<ColorGlyph> glyphs {ColorGlyph::Primaries, ColorGlyph::Curves,
        ColorGlyph::Qualifier, ColorGlyph::Windows, ColorGlyph::Luts, ColorGlyph::Blur,
        ColorGlyph::Tracker, ColorGlyph::RgbMixer, ColorGlyph::Agx, ColorGlyph::Log,
        ColorGlyph::Warper, ColorGlyph::Hdr, ColorGlyph::Sizing, ColorGlyph::Keyframes,
        ColorGlyph::MagicMask, ColorGlyph::Blur, // (the Effects palette has no glyph of its own yet)
        ColorGlyph::MotionEffects, ColorGlyph::ColorMatch,
        ColorGlyph::CameraRaw};
    // Resolve's icon bar in two groups above their own panels: the wheel palettes (left) and the
    // secondary tools (centre); keyframes sit with the scopes (right, built by the constructor).
    const QList<QList<int>> groups {
        {int(Palette::Primaries), int(Palette::RgbMixer), int(Palette::Log), int(Palette::Hdr),
            int(Palette::Agx), int(Palette::CameraRaw)},
        {int(Palette::Curves), int(Palette::Warper), int(Palette::Qualifier),
            int(Palette::Windows), int(Palette::Tracker), int(Palette::Blur),
            int(Palette::Sizing), int(Palette::Luts), int(Palette::MagicMask), int(Palette::Effects),
            int(Palette::MotionEffects), int(Palette::ColorMatch)}};
    const QMap<int, QWidget*> widgets {{int(Palette::Primaries), m_primaries},
        {int(Palette::Curves), m_curves}, {int(Palette::Qualifier), m_qualifier},
        {int(Palette::Windows), m_windows}, {int(Palette::Luts), m_luts},
        {int(Palette::Blur), m_blur}, {int(Palette::Tracker), m_tracker},
        {int(Palette::RgbMixer), m_rgbMixer}, {int(Palette::Agx), m_agx},
        {int(Palette::Log), m_log}, {int(Palette::Warper), m_warper}, {int(Palette::Hdr), m_hdr},
        {int(Palette::Sizing), m_sizing}, {int(Palette::MagicMask), m_magicMask},
        {int(Palette::Effects), m_effects}, {int(Palette::MotionEffects), m_motionEffects},
        {int(Palette::ColorMatch), m_colorMatch},
        {int(Palette::CameraRaw), m_cameraRaw}};
    PanelFrame* frames[2] {};
    for (int col = 0; col < 2; ++col) {
        auto* stack = new QStackedWidget;
        stack->setObjectName(QStringLiteral("ColorPaletteStack_%1").arg(col));
        for (const int id : groups[col])
            stack->addWidget(widgets[id]);
        m_columnStack[col] = stack;
        auto* box = new QWidget;
        box->setObjectName(QStringLiteral("ColorPalettes"));
        auto* l = new QVBoxLayout(box);
        l->setContentsMargins(0, 0, 0, 0);
        l->setSpacing(0);
        auto* group = new QButtonGroup(this);
        // The icons sit in Resolve's order: Log, Primaries, HDR, RGB Mixer, AgX.
        const QList<int> barOrder = col == 0 && style::resolveLook()
            ? QList<int> {int(Palette::CameraRaw), int(Palette::Log), int(Palette::Primaries), int(Palette::Hdr),
                  int(Palette::RgbMixer), int(Palette::Agx)}
            : groups[col];
        QWidget* bar = iconTabRow(group, names, glyphs, {barOrder},
            QStringLiteral("ColorPaletteTab_"), nullptr);
        if (style::resolveLook())
            group->button(groups[col].first())->setChecked(true);
        connect(group, &QButtonGroup::idClicked, this,
            [this](int id) { showPalette(Palette(id)); });
        // Packed at the left; in the Resolve look the centre palette's icons start 30 px in.
        if (style::resolveLook())
            static_cast<QHBoxLayout*>(bar->layout())->insertSpacing(0, col == 1 ? 30 : 0);
        static_cast<QHBoxLayout*>(bar->layout())->addStretch(1);
        m_columnBar[col] = bar; // joins the page's full-width bar (see the constructor)
        // The header line under the icons: the shown palette's name at the left, its reset at
        // the right (like Resolve's panel headers).
        QWidget* header = makeHeaderLine(box);
        header->setObjectName(QStringLiteral("ColorPaletteHeader"));
        auto* hl = new QHBoxLayout(header);
        hl->setContentsMargins(style::resolveLook() ? 10 : 6, 0, 4, 0);
        hl->setSpacing(2);
        if (style::resolveLook())
            header->setFixedHeight(24);
        m_columnTitle[col] = new QLabel(names[groups[col].first()], header);
        if (style::resolveLook())
            uifonts::bindLabel(m_columnTitle[col], uifonts::Role::PanelTitle);
        m_columnTitle[col]->setObjectName(QStringLiteral("ColorPaletteTitle_%1").arg(col));
        m_columnReset[col] = makeReset(header, col);
        hl->addWidget(m_columnTitle[col]);
        hl->addStretch(1);
        if (col == 0 && style::resolveLook()) {
            // Wheels / Bars live in the Primaries header line, like Resolve's mode icons.
            int at = 2;
            for (QToolButton* b : {m_primaries->wheelsButton(), m_primaries->barsButton()}) {
                b->setParent(header);
                hl->insertWidget(at++, b);
                b->show();
            }
        }
        if (col == 1 && style::resolveLook()) {
            // The curve modes and Pick live in the Curves header line.
            QWidget* modes = m_curves->modeBar();
            modes->setParent(header);
            hl->insertWidget(2, modes);
            modes->show();
        }
        hl->addWidget(m_columnReset[col]);
        l->addWidget(header);
        l->addWidget(stack, 1);
        frames[col] = new PanelFrame(QString());
        frames[col]->setContentWidget(box);
        frames[col]->setTitleBarVisible(false); // the palette bar and header line are the title
    }
    m_leftFrame = frames[0];
    m_centreFrame = frames[1];
}

QToolButton* ColorPage::makeReset(QWidget* parent, int column)
{
    auto* reset = new QToolButton(parent);
    reset->setObjectName(QStringLiteral("ColorPaletteReset_%1").arg(column));
    reset->setText(tr("Reset"));
    reset->setIcon(inspectorGlyph(InspectorGlyph::Reset));
    reset->setToolButtonStyle(Qt::ToolButtonIconOnly);
    reset->setAutoRaise(true);
    reset->setToolTip(tr("Reset the shown palette's values of the current node"));
    connect(reset, &QToolButton::clicked, this, [this, column] {
        resetPalette(column == 2 ? Palette::Keyframes : paletteOfColumn(column));
    });
    return reset;
}

ColorPage::Palette ColorPage::paletteOfColumn(int column) const
{
    static const Palette kLeft[] {Palette::Primaries, Palette::RgbMixer, Palette::Log,
        Palette::Hdr, Palette::Agx, Palette::CameraRaw};
    static const Palette kCentre[] {Palette::Curves, Palette::Warper, Palette::Qualifier,
        Palette::Windows, Palette::Tracker, Palette::Blur, Palette::Sizing, Palette::Luts,
        Palette::MagicMask, Palette::Effects, Palette::MotionEffects, Palette::ColorMatch};
    if (column == 2)
        return Palette::Keyframes;
    const int i = m_columnStack[column]->currentIndex();
    return column == 0 ? kLeft[i] : kCentre[i];
}

void ColorPage::resetPalette(Palette p)
{
    switch (p) {
    case Palette::Primaries:
        m_primaries->resetAll();
        break;
    case Palette::Log:
        m_log->resetAll();
        break;
    case Palette::Warper:
        m_warper->resetAll();
        break;
    case Palette::Hdr:
        m_hdr->resetAll();
        break;
    case Palette::Curves:
        m_curves->resetCurve();
        break;
    case Palette::Qualifier:
        if (const GradeNode* n = m_session->currentNode();
            n && n->qualifier != GradeQualifier {})
            m_session->setQualifier(0, GradeQualifier {}, tr("Reset Qualifier"));
        break;
    case Palette::Windows:
        if (const GradeNode* n = m_session->currentNode(); n && !n->windows.isEmpty()) {
            ClipGrade g = m_session->grade();
            g.node(n->id)->windows.clear();
            m_session->commit(g, tr("Reset Windows"));
        }
        break;
    case Palette::Luts:
        m_session->setLut(0, {});
        break;
    case Palette::Blur:
        m_blur->resetAll();
        break;
    case Palette::Tracker:
        m_tracker->resetAll();
        break;
    case Palette::RgbMixer:
        m_rgbMixer->resetAll();
        break;
    case Palette::Agx:
        m_agx->resetAll();
        break;
    case Palette::Sizing:
        m_sizing->resetAll();
        break;
    case Palette::Keyframes:
        m_keyframes->resetAll();
        break;
    case Palette::MagicMask:
        m_magicMask->resetAll();
        break;
    case Palette::Effects:
        if (const GradeNode* n = m_session->currentNode(); n && !n->effects.isEmpty())
            m_session->setEffects(n->id, {}, tr("Remove Effects"));
        break;
    case Palette::MotionEffects:
        m_motionEffects->resetAll();
        break;
    case Palette::ColorMatch:
        m_colorMatch->resetAll();
        break;
    case Palette::CameraRaw:
        m_cameraRaw->resetAll();
        break;
    }
}

void ColorPage::showRightPage(int index)
{
    m_rightStack->setCurrentIndex(index);
    if (QAbstractButton* b = m_rightButtons->button(index); b && !b->isChecked())
        b->setChecked(true);
    m_columnTitle[2]->parentWidget()->setVisible(index == 2);
}

void ColorPage::showPalette(Palette palette)
{
    m_current = palette;
    if (palette == Palette::Keyframes) {
        showRightPage(2);
    } else {
        static const QList<Palette> kLeft {Palette::Primaries, Palette::RgbMixer, Palette::Log,
            Palette::Hdr, Palette::Agx, Palette::CameraRaw};
        static const QList<Palette> kCentre {Palette::Curves, Palette::Warper, Palette::Qualifier,
            Palette::Windows, Palette::Tracker, Palette::Blur, Palette::Sizing, Palette::Luts,
        Palette::MagicMask, Palette::Effects, Palette::MotionEffects, Palette::ColorMatch};
        const qsizetype left = kLeft.indexOf(palette);
        const int col = left >= 0 ? 0 : 1;
        m_columnStack[col]->setCurrentIndex(int(col == 0 ? left : kCentre.indexOf(palette)));
        QAbstractButton* b = paletteTab(palette);
        updateColumnTitle(col);
        if (b && !b->isChecked())
            b->setChecked(true);
    }
    if (style::resolveLook() && m_curves && m_curves->modeBar() && m_columnStack[1])
        m_curves->modeBar()->setVisible(paletteOfColumn(1) == Palette::Curves);
    if (style::resolveLook() && m_primaries && m_primaries->wheelsButton() && m_columnStack[0]) {
        const bool primaries = paletteOfColumn(0) == Palette::Primaries;
        m_primaries->wheelsButton()->setVisible(primaries);
        m_primaries->barsButton()->setVisible(primaries);
    }
    if (m_overlay)
        syncViewerPick();
    // The window handles follow the palette picked last (Windows or Tracker), as before.
    m_overlay->setWindowControls(palette == Palette::Windows || palette == Palette::Tracker);
    m_colorMatch->setShown(palette == Palette::ColorMatch);
}

ColorPage::Palette ColorPage::currentPalette() const
{
    return m_current;
}

QAbstractButton* ColorPage::paletteTab(Palette p) const
{
    // The bar sections may not be in the page's widget tree yet (the constructor), so look in each.
    const QString name = QStringLiteral("ColorPaletteTab_%1").arg(int(p));
    for (QWidget* section : m_columnBar) {
        if (auto* b = section ? section->findChild<QAbstractButton*>(name) : nullptr)
            return b;
    }
    return nullptr;
}

void ColorPage::updateColumnTitle(int col)
{
    const Palette p = paletteOfColumn(col);
    const QAbstractButton* b = paletteTab(p);
    QString text = b ? b->text() : QString();
    // "Palette - mode", like Resolve's headers ("Primaries - Color Wheels", "Curves - Custom").
    QString mode;
    switch (p) {
    case Palette::Primaries:
        mode = m_primaries->barsMode() ? tr("Color Bars") : tr("Color Wheels");
        break;
    case Palette::Log:
        text = tr("Primaries");
        mode = tr("Log Wheels");
        break;
    case Palette::Curves:
        mode = m_curves->modeName();
        break;
    default:
        break;
    }
    QString title = mode.isEmpty() ? text : tr("%1 - %2").arg(text, mode);
    // A long translated curve title leaves no room for the curve mode buttons in the same line
    // (spec 380.3): the title is then the palette name alone, the checked button shows the mode.
    if (p == Palette::Curves && style::resolveLook()) {
        const QLabel* label = m_columnTitle[col];
        const int header = label->parentWidget()->width();
        if (header > 0 && QFontMetrics(label->font()).horizontalAdvance(title) * 3 > header)
            title = text;
    }
    m_columnTitle[col]->setText(title);
}

void ColorPage::syncPaletteBar()
{
    if (!m_paletteBar || !m_leftFrame || !m_centreFrame)
        return;
    // The icon groups sit over their panels: the first two sections are as wide as the panels
    // (and the splitter handle after each); the right section takes the rest.
    const int handle = m_bottom->handleWidth();
    m_columnBar[0]->setFixedWidth(m_leftFrame->width() + handle);
    m_columnBar[1]->setFixedWidth(m_centreFrame->width() + handle);
}

QToolButton* ColorPage::paletteResetButton() const
{
    const Palette p = m_current;
    const int col = p == Palette::Keyframes ? 2 : (paletteOfColumn(0) == p ? 0 : 1);
    return m_columnReset[col];
}

QLabel* ColorPage::paletteTitleLabel() const
{
    const Palette p = m_current;
    const int col = p == Palette::Keyframes ? 2 : (paletteOfColumn(0) == p ? 0 : 1);
    return m_columnTitle[col];
}

QStringList ColorPage::commandIds(const ActionRegistry& registry)
{
    QStringList ids;
    for (const QString& id : registry.menuEntries(QStringLiteral("color"))) {
        if (registry.contains(id))
            ids.append(id);
    }
    return ids;
}

void ColorPage::connectActions()
{
    auto on = [this](const char* id, auto&& fn) {
        if (QAction* a = registryAction(m_ctx, QLatin1String(id)))
            connect(a, &QAction::triggered, this, fn);
    };
    on("color.add_serial", [this] { m_session->addSerialNode(); });
    on("color.add_serial_before", [this] { m_session->addSerialNodeBefore(); });
    on("color.add_parallel", [this] { m_session->addParallelNode(); });
    on("color.add_layer", [this] { m_session->addLayerNode(); });
    on("color.add_outside", [this] { m_session->addOutsideNode(); });
    on("color.add_key_mixer", [this] { m_session->addKeyMixer(); });
    on("color.add_splitter_combiner", [this] { m_session->addSplitterCombiner(); });
    on("color.add_alpha_output", [this] { m_session->addAlphaOutput(); });
    on("color.group_nodes", [this] { m_session->groupNodes(); });
    on("color.ungroup_nodes", [this] { m_session->ungroupNode(); });
    on("color.open_compound", [this] { m_session->openCompound(); });
    on("color.close_compound", [this] { m_session->closeCompound(); });
    on("color.delete_node", [this] { m_session->removeNode(); });
    on("color.bypass_node", [this] { m_session->toggleNodeBypass(); });
    on("color.reset_node", [this] { m_session->resetNode(); });
    on("color.reset_grade", [this] { m_session->resetGrade(); });
    on("color.keyframe", [this] { m_session->toggleKeyframe(); });
    on("view.show_luts", [this] { showPalette(Palette::Luts); });
    // The top bar shows these two with icons (the Color page's own glyphs).
    if (QAction* a = registryAction(m_ctx, QStringLiteral("view.show_luts")))
        a->setIcon(colorGlyph(ColorGlyph::Luts));
    if (QAction* a = registryAction(m_ctx, QStringLiteral("color.lightbox")))
        a->setIcon(colorGlyph(ColorGlyph::Lightbox));
    on("color.grab_still", [this] { m_gallery->grabStill(); });
    on("color.apply_still", [this] {
        if (const quint64 id = m_gallery->currentStill())
            m_gallery->applyStill(id, m_session->selectedClips());
    });
    on("color.append_still", [this] {
        if (const quint64 id = m_gallery->currentStill())
            m_gallery->applyStill(id, m_session->selectedClips(), true);
    });
    on("color.import_still", [this] { m_gallery->importDialog(); });
    on("color.export_still", [this] {
        if (const quint64 id = m_gallery->currentStill())
            m_gallery->exportDialog(id);
    });
    // Memories A to H: Alt+1..8 save the current grade, Ctrl+1..8 apply it (to the selected
    // clips of the strip, else the current clip).
    for (int i = 0; i < kGalleryKeyedMemories; ++i) {
        const QByteArray letter = QByteArray(1, char('a' + i));
        on(("color.memory_save_" + letter).constData(), [this, i] { m_session->saveMemory(i); });
        on(("color.memory_apply_" + letter).constData(),
            [this, i] { m_session->applyMemory(i, m_session->selectedClips()); });
    }
    on("color.copy_grade", [this] { m_session->copyCurrentGrade(); });
    on("color.paste_grade", [this] { m_session->pasteGrade(); });
    on("color.grade_prior_1", [this] { m_session->applyGradeFromPrior(1); });
    on("color.grade_prior_2", [this] { m_session->applyGradeFromPrior(2); });
    auto checkable = [this](const char* id, auto&& setter, auto&& changed) {
        QAction* a = registryAction(m_ctx, QLatin1String(id));
        if (!a)
            return;
        a->setCheckable(true);
        connect(a, &QAction::toggled, this, setter);
        changed(a);
    };
    checkable(
        "color.bypass_all", [this](bool b) { m_session->setBypassAll(b); },
        [this](QAction* a) {
            connect(m_session, &ColorSession::bypassAllChanged, a, [a](bool b) {
                const QSignalBlocker block(a);
                a->setChecked(b);
            });
        });
    checkable(
        "color.timeline_grade",
        [this](bool b) {
            m_session->setTarget(b ? ColorSession::Target::Timeline : ColorSession::Target::Clip);
        },
        [](QAction*) {}); // updateHeader() keeps it in step with the target
    checkable("color.highlight", [this](bool b) { setHighlight(b); }, [](QAction*) {});
    checkable("color.wipe", [this](bool b) { setWipe(b); }, [](QAction*) {});
    checkable(
        "color.split_screen",
        [this](bool b) { setSplitMode(b ? m_lastSplit : ColorSplitScreen::Mode::Off); },
        [](QAction*) {});
    checkable(
        "color.split_selected",
        [this](bool b) {
            if (b)
                setSplitMode(ColorSplitScreen::Mode::SelectedClips);
            else if (splitMode() == ColorSplitScreen::Mode::SelectedClips)
                setSplitMode(ColorSplitScreen::Mode::Off);
        },
        [](QAction*) {});
    checkable(
        "color.split_timeline",
        [this](bool b) {
            if (b)
                setSplitMode(ColorSplitScreen::Mode::Timeline);
            else if (splitMode() == ColorSplitScreen::Mode::Timeline)
                setSplitMode(ColorSplitScreen::Mode::Off);
        },
        [](QAction*) {});
    checkable("color.lightbox", [this](bool b) { setLightbox(b); }, [](QAction*) {});
    // Disabled until the page is shown (the Color menu is in the Edit menu of every page).
    if (m_ctx.actions) {
        for (const QString& id : commandIds(*m_ctx.actions))
            m_ctx.actions->action(id)->setEnabled(false);
    }
}

void ColorPage::setHighlight(bool on)
{
    if (on == m_highlightOn)
        return;
    m_highlightOn = on;
    for (QAbstractButton* b : {static_cast<QAbstractButton*>(m_highlightButton),
             static_cast<QAbstractButton*>(m_qualifier->highlightButton())}) {
        const QSignalBlocker block(b);
        b->setChecked(on);
    }
    if (QAction* a = registryAction(m_ctx, QStringLiteral("color.highlight"))) {
        const QSignalBlocker block(a);
        a->setChecked(on);
    }
    refreshPictures();
}

ColorSplitScreen::Mode ColorPage::splitMode() const
{
    return m_split ? m_split->mode() : ColorSplitScreen::Mode::Off;
}

void ColorPage::setSplitMode(ColorSplitScreen::Mode mode)
{
    if (mode != ColorSplitScreen::Mode::Off) {
        m_lastSplit = mode;
        if (m_wipeOn)
            setWipe(false); // one comparison at a time
        if (m_lightboxOn)
            setLightbox(false);
    }
    m_split->setMode(mode);
    syncSplitControls();
}

void ColorPage::syncSplitControls()
{
    const ColorSplitScreen::Mode mode = splitMode();
    const bool on = mode != ColorSplitScreen::Mode::Off;
    {
        const QSignalBlocker block(m_splitButton);
        m_splitButton->setChecked(on);
    }
    const std::pair<const char*, bool> states[] = {{"color.split_screen", on},
        {"color.split_selected", mode == ColorSplitScreen::Mode::SelectedClips},
        {"color.split_timeline", mode == ColorSplitScreen::Mode::Timeline},
        {"color.lightbox", m_lightboxOn}};
    for (const auto& [id, checked] : states) {
        if (QAction* a = registryAction(m_ctx, QLatin1String(id))) {
            const QSignalBlocker block(a);
            a->setChecked(checked);
        }
    }
}

void ColorPage::setLightbox(bool on)
{
    if (on == m_lightboxOn)
        return;
    m_lightboxOn = on;
    if (on && splitMode() != ColorSplitScreen::Mode::Off)
        setSplitMode(ColorSplitScreen::Mode::Off);
    m_viewerStack->setCurrentWidget(on ? static_cast<QWidget*>(m_lightbox)
                                       : static_cast<QWidget*>(m_surface->widget()));
    if (!on)
        m_split->updateWanted();
    syncSplitControls();
}

void ColorPage::setWipe(bool on)
{
    if (on && splitMode() != ColorSplitScreen::Mode::Off)
        setSplitMode(ColorSplitScreen::Mode::Off);
    if (on && !m_gallery->wipeStill()) {
        // Wipe against the selected still, else the newest one.
        quint64 id = m_gallery->currentStill();
        const auto& stills = m_ctx.project->gallery()->stills();
        if (!id && !stills.isEmpty())
            id = stills.last().id;
        if (!id)
            on = false;
        else {
            m_wipeOn = true; // before setWipeStill(): its signal must not toggle again
            m_gallery->setWipeStill(id);
        }
    }
    m_wipeOn = on;
    if (!on && m_gallery->wipeStill())
        m_gallery->setWipeStill(0);
    for (QAbstractButton* b : {static_cast<QAbstractButton*>(m_wipeButton)}) {
        const QSignalBlocker block(b);
        b->setChecked(on);
    }
    if (QAction* a = registryAction(m_ctx, QStringLiteral("color.wipe"))) {
        const QSignalBlocker block(a);
        a->setChecked(on);
    }
    updateWipe();
}

void ColorPage::updateWipe()
{
    const GalleryStill* s = m_wipeOn ? m_gallery->stillFor(m_gallery->wipeStill()) : nullptr;
    m_overlay->setWipeImage(s ? s->image : QImage());
}

void ColorPage::refreshPictures()
{
    m_pictureTimer->stop();
    // Node thumbnails: each node's output on the ungraded frame.
    QHash<quint64, QImage> thumbs;
    if (!m_frames->input().isNull()) {
        for (const GradeNode& n : m_session->grade().nodes)
            thumbs.insert(n.id, m_frames->nodeOutput(n.id, kNodeThumb));
        // The node 01 the editor shows for an ungraded clip: the picture as it is.
        if (m_session->grade().isEmpty() && m_session->hasGrade()) {
            thumbs.insert(1,
                m_frames->input().scaled(
                    kNodeThumb, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
        }
    }
    m_nodes->setThumbnails(thumbs);
    // Highlight.
    QImage highlight;
    if (m_highlightOn) {
        highlight = m_frames->highlight(m_session->selectedNode(),
            m_qualifier->highlightBlackWhite() ? ColorFrameSource::HighlightMode::BlackWhite
                                               : ColorFrameSource::HighlightMode::Grey);
    }
    m_overlay->setHighlightImage(highlight);
}

void ColorPage::syncViewerPick()
{
    // The viewer's eyedropper / rectangle serves the Qualifier and Curves pickers and, while one
    // of its tools is on, the Magic Mask palette.
    m_overlay->setPickMode(m_qualifier->pickMode().has_value() || m_curves->pickActive()
        || (m_magicMask && m_magicMask->toolActive() && m_current == Palette::MagicMask));
}

void ColorPage::pickFromViewer(const QRectF& frameRect)
{
    if (m_magicMask && m_magicMask->toolActive() && currentPalette() == Palette::MagicMask) {
        m_magicMask->addPrompt(frameRect);
        return;
    }
    // The curves eyedropper owns the viewer while the Curves palette is shown with Pick on.
    if (currentPalette() == Palette::Curves && m_curves->pickActive())
        pickCurve(frameRect);
    else
        pickQualifier(frameRect);
}

void ColorPage::pickCurve(const QRectF& frameRect)
{
    if (!m_session->hasGrade())
        return;
    const GradeNode* current = m_session->currentNode();
    if (!m_session->grade().isEmpty() && (!current || current->isMixer()))
        return;
    const quint64 node = current ? current->id : 0;
    float sum[3] = {0, 0, 0};
    int count = 0;
    const int steps = frameRect.isEmpty() ? 1 : 6;
    for (int iy = 0; iy < steps; ++iy) {
        for (int ix = 0; ix < steps; ++ix) {
            const QPointF uv = steps == 1
                ? frameRect.topLeft()
                : QPointF(frameRect.left() + frameRect.width() * (ix + 0.5) / steps,
                      frameRect.top() + frameRect.height() * (iy + 0.5) / steps);
            float rgb[3];
            if (m_frames->sampleNodeInput(node, uv, rgb)) {
                for (int ch = 0; ch < 3; ++ch)
                    sum[ch] += rgb[ch];
                ++count;
            }
        }
    }
    if (count == 0)
        return;
    // The pick shows what the curves stage receives: the node's input graded by the stages
    // before the curves would be exact; the node input is the usual (and Resolve's) sample.
    const float avg[3] = {sum[0] / count, sum[1] / count, sum[2] / count};
    m_curves->pickColor(avg);
}

void ColorPage::pickQualifier(const QRectF& frameRect)
{
    if (!m_session->hasGrade())
        return;
    // The pick needs a corrector: an ungraded clip's node 01 (setQualifier() creates it).
    const GradeNode* current = m_session->currentNode();
    if (!m_session->grade().isEmpty() && (!current || current->isMixer()))
        return;
    const quint64 node = current ? current->id : 0;
    const GradeQualifier base = current ? current->qualifier : GradeQualifier {};
    QVector<qualifierpick::Rgb> samples;
    const int steps = frameRect.isEmpty() ? 1 : 6;
    for (int iy = 0; iy < steps; ++iy) {
        for (int ix = 0; ix < steps; ++ix) {
            const QPointF uv = steps == 1
                ? frameRect.topLeft()
                : QPointF(frameRect.left() + frameRect.width() * (ix + 0.5) / steps,
                      frameRect.top() + frameRect.height() * (iy + 0.5) / steps);
            float rgb[3];
            if (m_frames->sampleNodeInput(node, uv, rgb))
                samples.append({rgb[0], rgb[1], rgb[2]});
        }
    }
    if (samples.isEmpty())
        return;
    const qualifierpick::Mode mode = m_qualifier->pickMode().value_or(qualifierpick::Mode::Pick);
    const GradeQualifier q = qualifierpick::applyForMode(base, samples, mode);
    m_session->setQualifier(0, q,
        mode == qualifierpick::Mode::Pick      ? tr("Qualifier Pick")
            : mode == qualifierpick::Mode::Add ? tr("Qualifier Add")
                                               : tr("Qualifier Remove"));
    if (currentPalette() != Palette::Qualifier)
        showPalette(Palette::Qualifier);
}

void ColorPage::updateHeader()
{
    QString text;
    if (m_session->target() == ColorSession::Target::Timeline) {
        text = tr("Timeline grade");
    } else if (const quint64 id = m_session->clipId()) {
        const ClipData* c = editops::clipById(m_ctx.project->timeline()->data(), id);
        const QVector<quint64> clips = m_session->stripClips();
        const int number = int(clips.indexOf(id)) + 1;
        QString name = c ? c->name : QString();
        if (name.isEmpty() && c && !c->mediaId.isEmpty()) {
            if (const MediaItem* m = m_ctx.project->mediaPool()->item(c->mediaId))
                name = m->name;
        }
        text = QStringLiteral("%1  %2").arg(
            QString::number(number).rightJustified(2, QLatin1Char('0')),
            name.isEmpty() ? tr("Clip") : name);
        if (m_session->grade().isEmpty())
            text += QStringLiteral(" — ") + tr("ungraded");
        for (const GradeGroup& g : m_session->groups()) {
            if (g.id == m_session->currentGroup())
                text += QStringLiteral(" — ") + g.name;
        }
    } else {
        text = tr("No clip under the playhead");
    }
    if (m_session->bypassAll())
        text += QStringLiteral(" — ") + tr("grades bypassed");
    m_title->setText(text);
    const ColorSession::Target target = m_session->target();
    m_nodesMode->setText(target == ColorSession::Target::Timeline ? tr("Timeline")
            : target == ColorSession::Target::GroupPre           ? tr("Pre-Clip")
            : target == ColorSession::Target::GroupPost          ? tr("Post-Clip")
                                                                  : tr("Clip"));
    m_viewerFrame->setTitle(text);
    const QSignalBlocker block(m_bypassButton);
    m_bypassButton->setChecked(m_session->bypassAll());
    {
        const QSignalBlocker b1(m_targetButton);
        const QSignalBlocker b2(m_clipButton);
        const QSignalBlocker b3(m_preClipButton);
        const QSignalBlocker b4(m_postClipButton);
        const bool grouped = m_session->currentGroup() != 0
            && target != ColorSession::Target::Timeline;
        m_preClipButton->setVisible(grouped);
        m_postClipButton->setVisible(grouped);
        QToolButton* shown = target == ColorSession::Target::Timeline ? m_targetButton
            : target == ColorSession::Target::GroupPre              ? m_preClipButton
            : target == ColorSession::Target::GroupPost             ? m_postClipButton
                                                                     : m_clipButton;
        shown->setChecked(true);
    }
    if (QAction* a = registryAction(m_ctx, QStringLiteral("color.timeline_grade"))) {
        const QSignalBlocker block(a);
        a->setChecked(m_session->target() == ColorSession::Target::Timeline);
    }
}

void ColorPage::updateTimecode()
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    m_timecode->setText(timecode::formatRecord(m_ctx.project->timeline()->playhead(), data));
}

QAction* ColorPage::actionForKey(const QKeyEvent* event) const
{
    if (!m_ctx.actions)
        return nullptr;
    const QKeySequence seq(event->keyCombination());
    for (const QString& id : commandIds(*m_ctx.actions)) {
        QAction* a = m_ctx.actions->action(id);
        if (!a->isEnabled())
            continue;
        for (const QKeySequence& k : a->shortcuts()) {
            if (k == seq)
                return a;
        }
    }
    return nullptr;
}

bool ColorPage::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Resize && (watched == m_leftFrame || watched == m_centreFrame))
        syncPaletteBar();
    if (event->type() == QEvent::Resize && watched == m_centreFrame && m_curves)
        QTimer::singleShot(0, m_curves, [this] { // after the layout
            updateColumnTitle(1);
            m_curves->fitModeNames();
        });
    // The page claims the keys of its commands while focus is on it (scope widget:color_page):
    // ShortcutOverride keeps the window shortcuts from taking them, the key press triggers.
    // A text field keeps its own keys (Ctrl+C copies text there, Backspace deletes).
    if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
        auto* w = qobject_cast<QWidget*>(watched);
        if (w && isVisible() && PopOut::within(this, w) && !isTextInput(w)) {
            auto* key = static_cast<QKeyEvent*>(event);
            if (QAction* a = actionForKey(key)) {
                if (event->type() == QEvent::KeyPress && !key->isAutoRepeat())
                    a->trigger();
                event->accept();
                return true;
            }
        }
    }
    return Page::eventFilter(watched, event);
}

void ColorPage::updateOutputClient()
{
    if (!m_ctx.playback)
        return;
    if (!isVisible()) {
        m_ctx.playback->removeOutputClient(this);
        return;
    }
    const qreal dpr = m_surface->widget()->devicePixelRatioF();
    const QSize logical = m_surface->pictureRect().size();
    m_ctx.playback->setOutputClient(this,
        QSize(int(logical.width() * dpr), int(logical.height() * dpr)),
        m_surface->canDrawTextures());
}

void ColorPage::applyLoopRange()
{
    if (!m_ctx.playback)
        return;
    const ClipData* c = isVisible() && m_session && m_session->clipId()
        ? editops::clipById(m_ctx.project->timeline()->data(), m_session->clipId())
        : nullptr;
    if (c)
        m_ctx.playback->setLoopRange(this, c->start, c->start + c->duration);
    else
        m_ctx.playback->clearLoopRange(this);
}

void ColorPage::showEvent(QShowEvent* event)
{
    Page::showEvent(event);
    if (event->spontaneous())
        return;
    applyLoopRange();
    if (m_ctx.actions) {
        for (const QString& id : commandIds(*m_ctx.actions))
            m_ctx.actions->action(id)->setEnabled(true);
    }
    if (!m_filterInstalled) {
        qApp->installEventFilter(this);
        m_filterInstalled = true;
    }
    if (m_defaultSizes) {
        applyDefaultSizes();
        // Again once the window's layouts have settled: a window resized while the page was hidden
        // still has its old height here, and the wheels kept the room of the smaller window.
        QTimer::singleShot(0, this, [this] {
            if (m_defaultSizes && isVisible())
                applyDefaultSizes();
        });
    }
    m_session->openClip(0);
    // The page's keys act while focus is inside it (Alt+S right after Shift+6, as in
    // Resolve): when the page that had the focus went away, the node editor takes it.
    QTimer::singleShot(0, this, [this] {
        const QWidget* focus = QApplication::focusWidget();
        const bool elsewhereInWindow
            = focus && focus->window() == window() && focus != this && !isAncestorOf(focus);
        if (isVisible() && (!focus || !focus->isVisible() || elsewhereInWindow))
            m_nodes->setFocus(Qt::OtherFocusReason);
    });
    updateOutputClient();
    if (m_ctx.playback && m_ctx.playback->currentFrame())
        m_surface->setRenderedFrame(m_ctx.playback->currentFrame());
    m_feeder->setActive(true);
    m_frames->setActive(true);
    updateHeader();
    updateTimecode();
}

void ColorPage::applyDefaultSizes()
{
    // Resolve 21's proportions, measured on its Color page: gallery 31.8 %, viewer 36.2 % and
    // nodes 32 % of the width; the palette bar and panels 35.5 % of the height.
    const int w = std::max(800, width());
    const int side = std::clamp(w * 318 / 1000, 170, 700);
    const int nodes = std::clamp(w * 320 / 1000, 260, 700);
    m_top->setSizes({side, w - side - nodes, nodes});
    m_bottom->setSizes({w * 37 / 100, w * 36 / 100, w - w * 37 / 100 - w * 36 / 100});
    const int h = std::max(500, height());
    // A low window: the small timeline shows fewer tracks and the clips are lower, so that the palettes keep their room.
    if (style::resolveLook()) {
        m_mini->setFixedHeight(h < kLowPage ? 46 : 77);
        m_strip->setCompact(h < kLowPage);
    }
    const int middle = m_middle->sizeHint().height();
    // +2: the 3 px splitter handles above it take two rows more than R21's 1 px lines (bar at y = 690).
    const int bottom = style::resolveLook() ? std::clamp(h * 351 / 1000 + 2, h < kLowPage ? 266 : 250, 430)
                                            : std::clamp(h * 355 / 1000, 250, 430);
    m_rows->setSizes({h - middle - bottom, middle, bottom});
}

void ColorPage::resetLayout()
{
    Page::resetLayout();
    m_defaultSizes = true;
    if (isVisible())
        applyDefaultSizes();
    if (isVisible())
        applyDefaultSizes();
}

void ColorPage::hideEvent(QHideEvent* event)
{
    Page::hideEvent(event);
    if (event->spontaneous())
        return; // minimised: keep the state
    if (m_ctx.playback)
        m_ctx.playback->clearLoopRange(this);
    if (m_ctx.actions) {
        for (const QString& id : commandIds(*m_ctx.actions))
            m_ctx.actions->action(id)->setEnabled(false);
    }
    if (m_filterInstalled) {
        qApp->removeEventFilter(this);
        m_filterInstalled = false;
    }
    m_feeder->setActive(false);
    m_frames->setActive(false);
    if (m_ctx.playback)
        m_ctx.playback->removeOutputClient(this);
}

void ColorPage::resizeEvent(QResizeEvent* event)
{
    Page::resizeEvent(event);
    updateOutputClient();
    // After the splitters have their new size: applyDefaultSizes() shares out this page's size.
    if (m_defaultSizes && isVisible())
        QTimer::singleShot(0, this, [this] {
            if (m_defaultSizes)
                applyDefaultSizes();
        });
}

// ---- Panels ----

QWidget* ColorPage::panelWidget(PanelId id) const
{
    switch (id) {
    case PanelId::Gallery:
        return m_galleryFrame;
    case PanelId::Nodes:
        return m_nodesFrame;
    case PanelId::Clips:
        return m_strip;
    case PanelId::ColorTimeline:
        return m_mini;
    case PanelId::Scopes:
        return m_scopesFrame;
    default:
        return nullptr;
    }
}

bool ColorPage::hasPanel(PanelId id) const
{
    return panelWidget(id) != nullptr;
}

void ColorPage::setPanelVisible(PanelId id, bool visible)
{
    QWidget* w = panelWidget(id);
    if (!w || w->isHidden() == !visible)
        return;
    w->setVisible(visible);
    if (id == PanelId::Clips || id == PanelId::ColorTimeline)
        m_middle->setVisible(!m_strip->isHidden() || !m_mini->isHidden());
    emit panelVisibilityChanged(id, visible);
}

bool ColorPage::isPanelVisible(PanelId id) const
{
    QWidget* w = panelWidget(id);
    return w && !w->isHidden();
}

void ColorPage::saveLayout(QSettings& settings) const
{
    settings.setValue(QStringLiteral("layoutVersion"), kLayoutVersion);
    settings.setValue(QStringLiteral("defaultSizes"), m_defaultSizes);
    settings.setValue(QStringLiteral("rows"), m_rows->saveState());
    settings.setValue(QStringLiteral("top"), m_top->saveState());
    settings.setValue(QStringLiteral("bottom"), m_bottom->saveState());
    settings.setValue(QStringLiteral("palette"), int(currentPalette()));
    settings.setValue(QStringLiteral("paletteLeft"), int(paletteOfColumn(0)));
    settings.setValue(QStringLiteral("paletteCentre"), int(paletteOfColumn(1)));
    settings.setValue(QStringLiteral("bars"), m_primaries->barsMode());
    settings.setValue(QStringLiteral("rightTab"), m_rightStack->currentIndex());
    for (const PanelId id :
        {PanelId::Gallery, PanelId::Nodes, PanelId::Clips, PanelId::ColorTimeline, PanelId::Scopes})
        settings.setValue(QStringLiteral("visible/") + panelIdToString(id), isPanelVisible(id));
}

void ColorPage::restoreLayout(const QSettings& settings)
{
    if (settings.value(QStringLiteral("layoutVersion"), 0).toInt() != kLayoutVersion)
        return;
    // Sizes nobody dragged stay the proportional defaults, also in a window of another size.
    m_defaultSizes = settings.value(QStringLiteral("defaultSizes"), false).toBool();
    m_rows->restoreState(settings.value(QStringLiteral("rows")).toByteArray());
    m_top->restoreState(settings.value(QStringLiteral("top")).toByteArray());
    m_bottom->restoreState(settings.value(QStringLiteral("bottom")).toByteArray());
    showPalette(Palette(std::clamp(settings.value(QStringLiteral("paletteLeft"), 0).toInt(), 0, 15)));
    showPalette(Palette(std::clamp(settings.value(QStringLiteral("paletteCentre"), 1).toInt(), 0, 15)));
    showPalette(Palette(std::clamp(settings.value(QStringLiteral("palette"), 0).toInt(), 0, 15)));
    m_primaries->setBarsMode(settings.value(QStringLiteral("bars"), false).toBool());
    showRightPage(std::clamp(settings.value(QStringLiteral("rightTab"), 0).toInt(), 0, 2));
    for (const PanelId id : {PanelId::Gallery, PanelId::Nodes, PanelId::Clips,
             PanelId::ColorTimeline, PanelId::Scopes}) {
        const QString key = QStringLiteral("visible/") + panelIdToString(id);
        if (settings.contains(key))
            setPanelVisible(id, settings.value(key).toBool());
    }
}

} // namespace kk
