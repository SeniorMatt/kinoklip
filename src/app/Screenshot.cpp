// SPDX-License-Identifier: GPL-3.0-or-later
// Screenshot mode implementation: pages, dialogs and open menus rendered to PNG.
#include "app/Screenshot.h"

#include "app/BugReportDialog.h"
#include "app/MainWindow.h"
#include "app/ProjectController.h"
#include "app/ScreenshotAudio.h"
#include "app/ScreenshotGeometry.h"
#include "app/WelcomeDialog.h"
#include "app/pages/AudioPage.h"
#include "app/pages/ColorPage.h"
#include "app/pages/CompositingPage.h"
#include "compositing/tracking/TrackStore.h"
#include "compositing/tracking/TrackerRunner.h"
#include "core/CompOps.h"
#include "core/NodeRegistry.h"
#include "render/Model3D.h"
#include "playback/AudioInput.h"
#include "ui/audio/AdrPanel.h"
#include "ui/audio/SoundLibraryPanel.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/audio/VoiceOverPanel.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/FontPicker.h"
#include "ui/comp/NodeEditor.h"
#include "ui/comp/CompSession.h"
#include "app/pages/CutPage.h"
#include "app/pages/EditPage.h"
#include "app/pages/MediaPage.h"
#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/VideoEffectKeys.h"
#include "core/KeyframeOps.h"
#include "core/LevelOps.h"
#include "core/MediaPool.h"
#include "core/Multicam.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/CaptionAnimation.h"
#include "core/Retime.h"
#include "core/RetimeOps.h"
#include "core/SelectionModel.h"
#include "core/Subtitles.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "projects/ProjectLibrary.h"
#include "ui/color/ColorPalettes.h"
#include "ui/color/ColorBrowsers.h"
#include "ui/color/ColorSession.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/comp/CompSession.h"
#include "ui/cut/CutEditor.h"
#include "ui/cut/CutViewer.h"
#include "ui/deliver/RenderSettingsPanel.h"
#include "ui/common/InputLutMenu.h"
#include "ui/dialogs/MediaTransferDialog.h"
#include "ui/dialogs/ClipAttributesDialog.h"
#include "ui/dialogs/KeyboardCustomizationDialog.h"
#include "ui/dialogs/NormalizeAudioDialog.h"
#include "ui/dialogs/RippleDeleteSilenceDialog.h"
#include "ui/dialogs/ScriptTimelineDialog.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/dialogs/ProjectSettingsDialog.h"
#include "ui/dialogs/RelinkDialog.h"
#include "ui/editindex/EditIndexPanel.h"
#include "ui/online/OnlineResourcesPanel.h"
#include "ui/effects/EffectsLibraryPanel.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/keyframes/KeyframesPanel.h"
#include "ui/mediapool/MediaBrowserPanel.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/mediapool/MetadataPanel.h"
#include "ui/mediapool/MulticamSync.h"
#include "ui/projects/NewProjectDialog.h"
#include "ui/projects/ProjectManagerWindow.h"
#include "ui/scopes/ScopeView.h"
#include "ui/timeline/ChangeSpeedDialog.h"
#include "ui/timeline/KeyframeLanes.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineDialogs.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/timeline/TimelineWidget.h"
#include "ui/viewer/GuideOverlay.h"
#include "ui/viewer/ViewerPanel.h"

#include <QMessageBox>
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QTabBar>
#include <QMenuBar>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QCoreApplication>
#include <QTabWidget>
#include <QTimer>
#include <QTranslator>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QUndoStack>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>

namespace kk {

namespace {

/// The voiceover / adr targets: an input that never delivers anything.
class PretendInput final : public AudioInput
{
public:
    bool start() override { return true; }
    void stop() override { }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 1; }
    qint64 latencyUs() const override { return 0; }
};

/// KK_SCREENSHOT_LONG: every text about 40 % longer, to see that German would fit.
class LongTexts final : public QTranslator
{
public:
    bool isEmpty() const override { return false; }
    QString translate(const char*, const char* text, const char*, int) const override
    {
        const QString t = QString::fromUtf8(text);
        return t + QString((t.size() * 2 + 4) / 5, QLatin1Char('n'));
    }
};
const QSize kScreenshotSize(1920, 1080);
constexpr int kSettleDelayMs = 400; // let layouts, file system model and GL widgets settle
/// Compositing page: the node renders of both viewers (about 1 s on llvmpipe at 1080p).
constexpr int kCompositingSettleDelayMs = 2500;
constexpr int kDialogSettleDelayMs = 1500;
constexpr int kProjectManagerSettleDelayMs = 4000;
constexpr int kImportDialogDelayMs = 6000; // the portal and its dialog process start up //
                                           // Preferences probes the GPU on a worker thread
constexpr int kMenuMargin = 24; // px of window around an open menu in menu shots

QMenu* findMenu(QWidget* root, const QString& category)
{
    return root->findChild<QMenu*>(QStringLiteral("menu:") + category);
}

/// Window grab with the open popup menus painted on top (popups are separate windows, so
/// QWidget::grab() of the main window does not contain them), cropped around the menus.
QRect menuRect(QWidget& window, QMenu* menu)
{
    return QRect(window.mapFromGlobal(menu->mapToGlobal(QPoint(0, 0))), menu->size());
}

/// The part of the window a menu shot keeps: the open menus with a margin, from the window's
/// top left (the menu bar stays in the picture).
QRect menuShotArea(QWidget& window, const QList<QMenu*>& menus)
{
    QRect area;
    for (QMenu* menu : menus)
        area |= menuRect(window, menu);
    area = area.adjusted(-kMenuMargin, -kMenuMargin, kMenuMargin, kMenuMargin);
    area.setTop(0);
    area.setLeft(0);
    return area & window.rect();
}

QPixmap grabWithMenus(QWidget& window, const QList<QMenu*>& menus)
{
    QPixmap shot = window.grab();
    QPainter painter(&shot);
    for (QMenu* menu : menus)
        painter.drawPixmap(menuRect(window, menu).topLeft(), menu->grab());
    painter.end();
    return shot.copy(menuShotArea(window, menus));
}

/// The whole window with one open menu painted on top.
QPixmap grabWithMenuOver(QWidget& window, QMenu* menu)
{
    QPixmap shot = window.grab();
    QPainter painter(&shot);
    painter.drawPixmap(menuRect(window, menu).topLeft(), menu->grab());
    return shot;
}

/// Window grab with open popup widgets (combo box lists, tool button menus) painted on top,
/// cropped to the popups and the widget that opened them (@p anchor, window coordinates).
QPixmap grabWithPopups(QWidget& window, const QList<QWidget*>& popups, const QRect& anchor)
{
    QPixmap shot = window.grab();
    QPainter painter(&shot);
    QRect area = anchor;
    for (QWidget* popup : popups) {
        const QRect r(window.mapFromGlobal(popup->mapToGlobal(QPoint(0, 0))), popup->size());
        painter.drawPixmap(r.topLeft(), popup->grab());
        area |= r;
    }
    painter.end();
    area = area.adjusted(-kMenuMargin, -kMenuMargin, kMenuMargin, kMenuMargin);
    return shot.copy(area & window.rect());
}

/// Geometry sidecar of a menu shot (ScreenshotGeometry.h format): one `menu` entry per open
/// menu and one `menuitem` entry per visible command (`action` = its id, `text` without the
/// mnemonic, `submenu` = the submenu it opens), in the cropped picture's coordinates.
bool writeMenuGeometry(QWidget& window, const QList<QMenu*>& menus, const QString& jsonPath)
{
    const QRect area = menuShotArea(window, menus);
    QJsonArray entries;
    auto rectJson = [](const QRect& r) { return QJsonArray {r.x(), r.y(), r.width(), r.height()}; };
    for (QMenu* menu : menus) {
        const QRect m = menuRect(window, menu).translated(-area.topLeft());
        entries.append(QJsonObject {{QStringLiteral("kind"), QStringLiteral("menu")},
            {QStringLiteral("name"), menu->objectName()}, {QStringLiteral("rect"), rectJson(m)}});
        for (QAction* a : menu->actions()) {
            if (!a->isVisible() || a->isSeparator())
                continue;
            const QRect r = menu->actionGeometry(a).translated(m.topLeft());
            QJsonObject o {{QStringLiteral("kind"), QStringLiteral("menuitem")},
                {QStringLiteral("text"), a->text().remove(QLatin1Char('&'))},
                {QStringLiteral("rect"), rectJson(r)}};
            if (!a->objectName().isEmpty())
                o.insert(QStringLiteral("action"), a->objectName());
            if (a->menu())
                o.insert(QStringLiteral("submenu"), a->menu()->objectName());
            entries.append(o);
        }
    }
    QFile file(jsonPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const QJsonObject doc {{QStringLiteral("width"), area.width()},
        {QStringLiteral("height"), area.height()}, {QStringLiteral("entries"), entries}};
    return file.write(QJsonDocument(doc).toJson()) > 0;
}

constexpr int kFramePollMs = 50; // then wait for the viewers' first rendered frames...
constexpr int kFrameTimeoutMs = 5000; // ...but never longer than this

/// True when every visible viewer with content shows a rendered frame and has nothing in
/// flight (decoders open and seek asynchronously, so a fixed delay is not enough).
bool viewersSettled()
{
    for (ViewerPanel* viewer : ViewerPanel::allViewers()) {
        PlaybackEngine* engine = viewer->engine();
        if (!viewer->isVisible() || !engine || engine->duration() <= 0) {
            continue;
        }
        if (!engine->currentFrame() || engine->scheduler().busy()) {
            return false;
        }
    }
    return true;
}
/// "import-dialog": File > Import Media is opened and the whole screen is grabbed (on X11 that
/// includes the desktop's file dialog, another process' window when it comes from the XDG
/// portal). KK_SCREENSHOT_DIALOG_DELAY: milliseconds to wait for the dialog (default 6000).
int grabImportDialog(MainWindow& window, const QString& pngPath)
{
    int exitCode = 1;
    const int delay = qEnvironmentVariableIsSet("KK_SCREENSHOT_DIALOG_DELAY")
        ? qEnvironmentVariableIntValue("KK_SCREENSHOT_DIALOG_DELAY")
        : kImportDialogDelayMs;
    QTimer::singleShot(kSettleDelayMs, &window, [&] {
        // Runs while the dialog is open (its nested event loop keeps timers going).
        QTimer::singleShot(delay, &window, [&] {
            QScreen* screen = QGuiApplication::primaryScreen();
            const QPixmap pixmap = screen ? screen->grabWindow(0) : QPixmap();
            if (!pixmap.isNull() && pixmap.save(pngPath, "PNG"))
                exitCode = 0;
            else
                std::fprintf(stderr, "cannot grab the screen into %s\n", qPrintable(pngPath));
            QApplication::exit(exitCode); // also ends the dialog's event loop
        });
        window.projectController()->importMedia();
    });
    QApplication::exec();
    return exitCode;
}

/// "multicam[:viewer|timeline]": a four-angle multicam clip (the project's multicam clip, else
/// one made from the first four media items, or from the files in KK_SCREENSHOT_IMPORT,
/// colon-separated, synced by sound when they share it) on the timeline with three cuts, the
/// source viewer in multicam mode following the second segment. Returns the panel to save
/// (nullptr = the window), or sets @p error.
QWidget* setupMulticamShot(MainWindow& window, const QString& section, QString* error)
{
    AppContext& ctx = window.context();
    Project* project = ctx.project;
    const QStringList importPaths
        = qEnvironmentVariable("KK_SCREENSHOT_IMPORT").split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (!importPaths.isEmpty())
        project->importMedia(importPaths);
    quint64 uid = 0;
    for (const quint64 t : project->timelineUids()) {
        if (!uid && project->timelineData(t)->multicam)
            uid = t;
    }
    if (!uid) {
        QVector<SyncInput> inputs;
        for (const MediaItem& item : project->mediaPool()->items()) {
            if (inputs.size() < 4 && !item.isTimeline() && item.info.hasVideo
                && !item.info.isStillImage && item.info.durationUs > 0)
                inputs.append({item.id, item.name, item.path, item.info, 0});
        }
        if (inputs.isEmpty()) {
            *error = QStringLiteral("multicam: needs media (KK_SCREENSHOT_IMPORT=a.mp4:b.mp4)");
            return nullptr;
        }
        SyncReport report = computeSync(inputs, multicam::SyncMethod::Waveform);
        QVector<multicam::AngleSource> sources;
        for (qsizetype k = 0; k < inputs.size(); ++k)
            sources.append({inputs[k].mediaId, multicam::defaultAngleName(inputs[k].name),
                inputs[k].info, report.offsetsUs.value(k).value_or(0)});
        const media::MediaInfo& first = inputs.first().info;
        uid = project->createMulticamClip(sources, QStringLiteral("Concert Multicam"),
            first.frameRate.isValid() ? first.frameRate : project->settings().fps,
            first.displayWidth > 0 ? first.displayWidth : first.width,
            first.displayHeight > 0 ? first.displayHeight : first.height);
    }
    const auto mc = project->timelineData(uid);
    if (!mc) {
        *error = QStringLiteral("multicam: could not create the multicam clip");
        return nullptr;
    }
    // A new timeline with the multicam clip and cuts to angles 2, 3, 4 (or as many as exist).
    const quint64 tl = project->createTimeline(QStringLiteral("Multicam Edit"));
    project->openTab(tl);
    project->beginEdit(QStringLiteral("Place"));
    TimelineData& d = project->timeline()->mutableData();
    const ClipData clip = multicam::makeMulticamClip(*mc, project->timelineItemId(uid), 0);
    editops::linkClips(d,
        editops::overwriteClips(
            d, {{TrackRef {TrackType::Video, 0}, clip}, {TrackRef {TrackType::Audio, 0}, clip}}));
    const int angles = multicam::angleCount(*mc);
    const auto lookup = project->timelineLookup();
    for (int k = 1; k < std::min(angles, 4); ++k)
        multicam::cutToAngle(d, clip.duration * k / 4, k, multicam::AngleTarget::Both, lookup);
    project->endEdit();
    project->undoStack()->setClean(); // demo edits: closing must not ask to save them
    project->timeline()->setPlayhead(clip.duration * 3 / 8);
    window.editPage()->setSingleViewer(false);
    ViewerPanel* source = window.editPage()->sourceViewer();
    source->show();
    source->setMulticamMode(true);
    auto* timelinePanel = window.findChild<TimelinePanel*>();
    if (timelinePanel) {
        TimelineWidget* w = timelinePanel->timelineWidget();
        const int64_t duration = clip.duration;
        QTimer::singleShot(0, w, [w, duration] {
            const double width = std::max(200, w->viewport()->width() - 220);
            w->setPixelsPerFrame(width * 0.9 / double(duration), 0);
            w->scrollToFrame(0);
        });
    }
    if (section == QLatin1String("viewer"))
        return source;
    if (section == QLatin1String("timeline"))
        return timelinePanel;
    return nullptr;
}

/// Selects the Effects library row of descriptor @p id, expanding its folders and scrolling
/// to it. False when there is no such row.
bool selectLibraryItem(EffectsLibraryPanel* library, const QString& id)
{
    QTreeWidget* tree = library->tree();
    QTreeWidgetItemIterator it(tree);
    for (; *it; ++it) {
        QTreeWidgetItem* item = *it;
        if (item->data(0, Qt::UserRole).toString() != id)
            continue;
        for (QTreeWidgetItem* p = item->parent(); p; p = p->parent())
            p->setExpanded(true);
        tree->setCurrentItem(item);
        QTimer::singleShot(0, tree, [tree, item] { tree->scrollToItem(item); });
        return true;
    }
    return false;
}

/// The visible timeline viewer (Edit page), or nullptr.
ViewerPanel* timelineViewer()
{
    for (ViewerPanel* viewer : ViewerPanel::allViewers()) {
        if (viewer->mode() == ViewerPanel::Mode::Timeline && viewer->isVisible())
            return viewer;
    }
    return nullptr;
}

} // namespace

namespace {

/// KK_SCREENSHOT_DEMO=tracker-logo | long-audio with KK_SCREENSHOT_MEDIA=<file> (issues 71 / 72):
/// builds the demo project in the empty one the window has. tracker-logo: a clip (a red square
/// moving right and a little down, 640 x 360, 3 s) with a Tracker whose track follows the
/// square and a "LOGO" text through a Transform on its Foreground (Match Move).
/// long-audio: the audio file alone on the first audio track, the timeline zoomed to fit.
void buildScreenshotDemo(AppContext& ctx)
{
    const QString kind = qEnvironmentVariable("KK_SCREENSHOT_DEMO");
    const QString media = qEnvironmentVariable("KK_SCREENSHOT_MEDIA");
    if (kind.isEmpty() || media.isEmpty())
        return;
    Project& project = *ctx.project;
    const ImportResult imported = project.importMedia({media});
    if (imported.importedIds.isEmpty()) {
        std::fprintf(stderr, "demo: cannot import %s\n", qPrintable(media));
        return;
    }
    const MediaItem* item = project.mediaPool()->item(imported.importedIds.first());
    if (!item)
        return;
    const double fps = 24;
    const int64_t frames = std::max<int64_t>(1, int64_t(item->info.durationUs * fps / 1e6));
    project.beginEdit(QStringLiteral("Demo"));
    TimelineData& d = project.timeline()->mutableData();
    ClipData c;
    c.kind = ClipKind::Media;
    c.mediaId = item->id;
    c.name = item->name;
    c.start = 0;
    c.duration = frames;
    c.sourceDurationUs = item->info.durationUs;
    QVector<editops::PlacedClip> placed;
    if ((kind == QLatin1String("tracker-logo") || kind == QLatin1String("shadertoy")) && item->info.hasVideo)
        placed.append({TrackRef {TrackType::Video, 0}, c});
    else if (item->info.hasAudio)
        placed.append({TrackRef {TrackType::Audio, 0}, c});
    const QVector<quint64> ids = editops::overwriteClips(d, placed);
    if (kind == QLatin1String("tracker-logo") && !ids.isEmpty()) {
        Composition comp = compops::defaultComposition();
        quint64 mediaIn = 0;
        for (const CompNode& n : comp.nodes) {
            if (n.type == nodetypes::MediaIn)
                mediaIn = n.id;
        }
        const compops::AddResult tracker = compops::addNodeAfter(comp, nodetypes::Tracker, mediaIn);
        const quint64 text = compops::addNode(comp, nodetypes::Text, {});
        comp.node(text)->params.setStatic(nodekeys::Text, QStringLiteral("LOGO"));
        comp.node(text)->params.setBase(nodekeys::FontSize, 110);
        comp.node(text)->params.setStatic(nodekeys::Bold, true);
        const quint64 xf = compops::addNode(comp, nodetypes::Transform, {});
        compops::connect(comp, text, 0, xf, nodeports::Input);
        compops::connect(comp, xf, 0, tracker.node, nodeports::Foreground);
        // The square's centre: x = 120 + 100 t, y = 170 + 20 t of 640 x 360 (t in seconds).
        std::vector<tracking::TrackSample> samples;
        for (int f = 0; f <= 72; ++f) {
            const double t = f / fps;
            samples.push_back({f, (120 + 100 * t) / 640.0, 1.0 - (170 + 20 * t) / 360.0, 1.0});
        }
        comp.node(xf)->params.setBase(nodekeys::CenterX, samples.front().u);
        comp.node(xf)->params.setBase(nodekeys::CenterY, samples.front().v);
        CompNode* tn = comp.node(tracker.node);
        tracking::storeTrack(*tn, samples, 0);
        tn->params.setStatic(nodekeys::TrackMode, trackmodes::MatchMove);
        // KK_SCREENSHOT_PP=normalize,bw,invert,show,red,blur,levels (spec 269): Pre-process settings.
        const QStringList pp = qEnvironmentVariable("KK_SCREENSHOT_PP").split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (pp.contains(QLatin1String("normalize")))
            tn->params.setStatic(nodekeys::PpNormalize, true);
        if (pp.contains(QLatin1String("bw"))) {
            tn->params.setStatic(nodekeys::PpThreshold, true);
            tn->params.setBase(nodekeys::PpThresholdLevel, 0.5);
        }
        if (pp.contains(QLatin1String("invert")))
            tn->params.setStatic(nodekeys::PpInvert, true);
        if (pp.contains(QLatin1String("show")))
            tn->params.setStatic(nodekeys::PpShow, true);
        if (pp.contains(QLatin1String("red")))
            tn->params.setStatic(nodekeys::PpChannel, QStringLiteral("red"));
        if (pp.contains(QLatin1String("blur")))
            tn->params.setBase(nodekeys::PpBlur, 1.5);
        if (pp.contains(QLatin1String("levels"))) {
            tn->params.setBase(nodekeys::PpBlack, 0.2);
            tn->params.setBase(nodekeys::PpWhite, 0.8);
            tn->params.setBase(nodekeys::PpGamma, 1.2);
        }
        if (ClipData* clip = editops::clipById(d, ids.first()))
            clip->composition = comp;
    }
    if (kind == QLatin1String("shadertoy") && !ids.isEmpty()) {
        // A trail shader: Buffer A keeps the clip's brightest pixels fading out; the Image shows it.
        EffectInstance e = EffectRegistry::instance().createEffect(
            QLatin1String(fxid::Shadertoy), d.allocateId());
        e.params.setStatic(fxkeys::ShadertoyCode,
            QStringLiteral("void mainImage(out vec4 fragColor, in vec2 fragCoord)\n{\n"
                           "    vec2 uv = fragCoord / iResolution.xy;\n"
                           "    fragColor = texture(iChannel0, uv);\n}\n"));
        e.params.setStatic(fxkeys::shadertoyBuffer(0),
            QStringLiteral("void mainImage(out vec4 fragColor, in vec2 fragCoord)\n{\n"
                           "    vec2 uv = fragCoord / iResolution.xy;\n"
                           "    vec4 now = texture(iChannel1, uv);\n"
                           "    vec4 old = texture(iChannel0, uv) * 0.96;\n"
                           "    fragColor = max(now, old);\n}\n"));
        e.params.setStatic(fxkeys::shadertoyBinding(0, 1), QStringLiteral("clip"));
        if (ClipData* clip = editops::clipById(d, ids.first()))
            clip->effects.append(e);
    }
    project.endEdit();
}

} // namespace

int runScreenshot(MainWindow& window, const QString& target, const QString& pngPath)
{
    buildScreenshotDemo(window.context());
    const bool isPage = window.setCurrentPage(target);
    std::unique_ptr<QWidget> dialog;
    QWidget* panel = nullptr; // panel targets: only this widget is saved
    QWidget* toolWindow = nullptr; // a floating editor composited into the window grab
    std::unique_ptr<QWidget> toolOwner; // owns toolWindow when it is a dialog made here
    QList<QMenu*> menus;
    QMenu* titleMenu = nullptr; // edit-left: a panel's title drop-down, painted over the whole window
    QList<QWidget*> popups; // "popup:" targets: open lists and menus of widgets
    QRect popupAnchor; // the widget a "popup:" target opened
    std::function<void()> openPopup; // "popup:" targets: opens them just before the grab
    std::unique_ptr<QMenu> lutMenu; // "input-lut": the 3D LUT submenu, kept alive for the grab
    if (!isPage)
        window.setCurrentPage(QStringLiteral("edit"));
    // KK_SCREENSHOT_SIZE=1366x768 checks the layout on small screens.
    QSize size = kScreenshotSize;
    const QStringList wh = qEnvironmentVariable("KK_SCREENSHOT_SIZE").split(QLatin1Char('x'));
    if (wh.size() == 2 && wh[0].toInt() > 0 && wh[1].toInt() > 0)
        size = QSize(wh[0].toInt(), wh[1].toInt());
    window.resize(size);
    window.show();
#ifdef Q_OS_WIN
    // Windows keeps a top-level window within the screen: on a smaller (CI) screen the window opens smaller
    // than KK_SCREENSHOT_SIZE. The widget tree is then laid out without a native window of its own.
    QCoreApplication::processEvents();
    if (window.size() != size) {
        std::fprintf(stderr, "screenshot: the window opened at %dx%d, not %dx%d: drawing it off screen\n",
            window.width(), window.height(), size.width(), size.height());
        window.hide();
        window.setAttribute(Qt::WA_DontShowOnScreen, true);
        window.resize(size);
        window.show();
    }
#endif

    AppContext& ctx = window.context();
    int delayMs = kSettleDelayMs;
    // KK_SCREENSHOT_ONLINE=words searches the page's Online Resources panel for them (goes
    // online) and picks the first result; KK_SCREENSHOT_ONLINE_TAB=3 on its SVG tab.
    auto searchOnline = [&delayMs](QWidget* page) {
        const QString words = qEnvironmentVariable("KK_SCREENSHOT_ONLINE");
        auto* online = page->findChild<OnlineResourcesPanel*>();
        if (!online || online->isHidden() || words.isEmpty())
            return;
        online->findChild<QTabBar*>(QStringLiteral("OnlineTabs"))
            ->setCurrentIndex(qEnvironmentVariableIntValue("KK_SCREENSHOT_ONLINE_TAB"));
        online->findChild<QLineEdit*>(QStringLiteral("OnlineSearch"))->setText(words);
        online->search();
        auto* results = online->findChild<QListWidget*>(QStringLiteral("OnlineResults"));
        QTimer::singleShot(7000, results, [results] { results->setCurrentRow(0); });
        delayMs = 12000;
    };
    if (target == QLatin1String("media") && qEnvironmentVariableIsSet("KK_SCREENSHOT_ONLINE")) {
        window.setCurrentPage(QStringLiteral("media"));
        if (Page* media = window.page(QStringLiteral("media"))) {
            media->setPanelVisible(PanelId::OnlineResources, true);
            searchOnline(media);
        }
    }
    // "preferences[:section]" and "project-settings[:section]" open a dialog section.
    const QString section = target.section(QLatin1Char(':'), 1);
    const QString base = target.section(QLatin1Char(':'), 0, 0);
    if (base == QLatin1String("preferences")) {
        auto prefs = std::make_unique<PreferencesDialog>(ctx.settingsPages, &window);
        if (!section.isEmpty() && !prefs->showSection(section)) {
            std::fprintf(stderr, "unknown preferences section '%s'\n", qPrintable(section));
            return 2;
        }
        dialog = std::move(prefs);
        delayMs = kDialogSettleDelayMs;
    } else if (base == QLatin1String("project-settings")) {
        auto settings = std::make_unique<ProjectSettingsDialog>(ctx.project, &window);
        if (!section.isEmpty() && !settings->showSection(section)) {
            std::fprintf(stderr, "unknown project settings section '%s'\n", qPrintable(section));
            return 2;
        }
        dialog = std::move(settings);
    } else if (target == QLatin1String("project-manager")) {
        // The Project Manager over the library of the preferences, or KK_PROJECT_LIBRARY (demo
        // libraries for documentation); a project given on the command line is marked open.
        const QString root = qEnvironmentVariableIsSet("KK_PROJECT_LIBRARY")
            ? qEnvironmentVariable("KK_PROJECT_LIBRARY")
            : prefs::projectLibraryDirectory();
        static std::unique_ptr<ProjectLibrary> library; // outlives the dialog (static: one run)
        library = std::make_unique<ProjectLibrary>(root);
        auto manager = std::make_unique<ProjectManagerWindow>(library.get(), &window);
        manager->setRecentProjects(ProjectController::recentProjects());
        manager->setOpenProjectPath(ctx.project->filePath());
        manager->resize(1180, 720);
        dialog = std::move(manager);
        delayMs = kProjectManagerSettleDelayMs; // posters: metadata, then the media cache
    } else if (target == QLatin1String("new-project")) {
        // The Project Manager's New Project dialog (name and kind).
        dialog = std::make_unique<NewProjectDialog>(QStringLiteral("Untitled Project"), &window);
    } else if (target == QLatin1String("export-archive")) {
        dialog = ProjectController::archiveDialog(&window);
    } else if (target == QLatin1String("pack-project")) {
        dialog = ProjectController::packDialog(&window);
    } else if (base == QLatin1String("media-management")) {
        // File > Media Management; "media-management:move" shows Move with its undo note.
        const QString file = ctx.project->filePath();
        const QString baseDir
            = file.isEmpty() ? QDir::currentPath() : QFileInfo(file).absolutePath();
        auto manage = std::make_unique<MediaTransferDialog>(
            ctx.project->documentJson(
                file.isEmpty() ? baseDir + QStringLiteral("/untitled") : file),
            baseDir, QStringList(), &window);
        if (section == QLatin1String("move")) {
            auto* action = manage->findChild<QComboBox*>(QStringLiteral("manageAction"));
            action->setCurrentIndex(action->findData(int(transfer::Action::Move)));
        }
        dialog = std::move(manage);
        delayMs = kDialogSettleDelayMs;
    } else if (target == QLatin1String("bug-report")) {
        // Help > Report a Bug or Inconsistency (what this machine would share).
        dialog = std::make_unique<BugReportDialog>(bugreport::collect(), &window);
    } else if (base == QLatin1String("welcome")) {
        // The first-start welcome window; "welcome:N" shows page N (1-based).
        auto welcome = std::make_unique<WelcomeDialog>(*ctx.actions, &window);
        for (int page = 1; page < section.toInt(); ++page)
            welcome->next();
        dialog = std::move(welcome);
        delayMs = kDialogSettleDelayMs;
    } else if (target == QLatin1String("keyboard")) {
        dialog = std::make_unique<KeyboardCustomizationDialog>(*ctx.actions, &window);
    } else if (base == QLatin1String("keyboard")) {
        // keyboard:<profile id>: Keyboard Customization with that preset chosen, filtered to
        // the split commands (the guide's "Use the shortcuts of your old editor").
        ctx.actions->setActiveProfile(section);
        auto keyboard = std::make_unique<KeyboardCustomizationDialog>(*ctx.actions, &window);
        keyboard->setFilterText(QStringLiteral("split"));
        dialog = std::move(keyboard);
    } else if (target == QLatin1String("menu-color-theme") || target == QLatin1String("menu-style")
        || target == QLatin1String("menu-playback-resolution")) {
        const bool playback = target == QLatin1String("menu-playback-resolution");
        QMenu* settings
            = findMenu(&window, playback ? QStringLiteral("playback") : QStringLiteral("settings"));
        QMenu* sub = findMenu(&window,
            playback                                    ? QStringLiteral("playback.resolution")
                : target == QLatin1String("menu-style") ? QStringLiteral("settings.style")
                                                        : QStringLiteral("settings.color_scheme"));
        if (!settings || !sub) {
            std::fprintf(stderr, "no such menu\n");
            return 2;
        }
        QMenuBar* bar = window.menuBar();
        const QRect barItem = bar->actionGeometry(settings->menuAction());
        settings->popup(bar->mapToGlobal(barItem.bottomLeft()));
        settings->setActiveAction(sub->menuAction());
        const QRect subItem = settings->actionGeometry(sub->menuAction());
        sub->popup(settings->mapToGlobal(subItem.topRight()));
        menus = {settings, sub};
    } else if (target == QLatin1String("transition-inspector")) {
        // The first transition selected and the Inspector panel alone (its parameter rows).
        std::optional<TransitionRef> ref;
        for (const TrackData& track : ctx.project->timeline()->data().videoTracks) {
            for (const ClipData& c : track.clips) {
                if (!ref && (c.transitionIn || c.transitionOut))
                    ref = TransitionRef {c.id, c.transitionIn.has_value()};
            }
        }
        if (!ref) {
            std::fprintf(stderr, "transition-inspector: needs a project with a video transition\n");
            return 2;
        }
        // The Inspector shows the transitions of the selected clip (it follows only while visible).
        if (EditPage* edit = window.editPage())
            edit->setPanelVisible(PanelId::Inspector, true);
        ctx.selection->selectClip(ref->clipId);
        panel = window.findChild<InspectorPanel*>();
        QTimer::singleShot(300, panel, [panel] {
            for (QTabBar* bar : panel->findChildren<QTabBar*>())
                for (int i = 0; i < bar->count(); ++i)
                    if (bar->tabText(i) == QLatin1String("Transition"))
                        bar->setCurrentIndex(i);
        });
    } else if (target == QLatin1String("inspector")) {
        if (qEnvironmentVariable("KK_SCREENSHOT_DEMO") == QLatin1String("shadertoy"))
            window.editPage()->setPanelVisible(PanelId::Inspector, true); // it follows only while shown
        // Select the first video clip so the inspector shows its parameter rows.
        for (const TrackData& track : ctx.project->timeline()->data().videoTracks) {
            if (!track.clips.empty()) {
                ctx.selection->selectClip(track.clips.front().id);
                break;
            }
        }
        panel = window.findChild<InspectorPanel*>();
        if (qEnvironmentVariable("KK_SCREENSHOT_DEMO") == QLatin1String("shadertoy") && panel) {
            // The demo edit settles first; then the clip is selected again and the Effects tab shown.
            delayMs = 1500;
            QTimer::singleShot(700, panel, [panel = window.findChild<InspectorPanel*>(), c = &ctx] {
                for (const TrackData& track : c->project->timeline()->data().videoTracks)
                    if (!track.clips.empty()) {
                        c->selection->selectClip(track.clips.front().id);
                        panel->inspect(track.clips.front().id, InspectorPanel::EffectsTab);
                        break;
                    }
            });
        }
    } else if (base == QLatin1String("keyframes") || target == QLatin1String("keyframes-window")) {
        // Keyframe editor + curve editor of the first animated video clip, a few keys selected.
        auto* timelinePanel = window.findChild<TimelinePanel*>();
        const ClipData* animated = nullptr;
        for (const TrackData& track : ctx.project->timeline()->data().videoTracks) {
            for (const ClipData& c : track.clips) {
                if (!animated && !keyframeops::allKeyFrames(c).isEmpty())
                    animated = &c;
            }
        }
        if (!timelinePanel || !animated) {
            std::fprintf(stderr, "keyframes: needs a project with an animated video clip\n");
            return 2;
        }
        const quint64 id = animated->id;
        ctx.selection->selectClip(id);
        const QVector<int64_t> frames = keyframeops::allKeyFrames(*animated);
        ctx.selection->setKeyframes(keyframeops::keysAt(*animated, frames.value(1)));
        KeyframeLanes* lanes = timelinePanel->timelineWidget()->keyframeLanes();
        // keyframes:curves shows the curve lane only, keyframes:narrow zooms the timeline out
        // so the clip is too narrow and its lane offers the Keyframes panel.
        lanes->setKeyframeEditorOpen(id, section != QLatin1String("curves"));
        lanes->setCurveEditorOpen(id, true);
        if (section == QLatin1String("narrow")) {
            TimelineWidget* w = timelinePanel->timelineWidget();
            const int64_t start = animated->start;
            QTimer::singleShot(0, w, [w, start] {
                w->setPixelsPerFrame(0.6, 0);
                w->scrollToFrame(double(start) - 300);
            });
        }
        if (base == QLatin1String("keyframes"))
            panel = timelinePanel;
    } else if (base == QLatin1String("keyframes-panel")) {
        // The Keyframes panel on the most animated video clip, a few keys selected, the
        // playhead inside the clip. Sections: dope | curves | absolute | float.
        const ClipData* animated = nullptr;
        qsizetype best = 0;
        for (const TrackData& track : ctx.project->timeline()->data().videoTracks) {
            for (const ClipData& c : track.clips) {
                const qsizetype n = keyframeops::animatedParams(c).size();
                if (n > best) {
                    best = n;
                    animated = &c;
                }
            }
        }
        EditPage* edit = window.editPage();
        if (!animated || !edit) {
            std::fprintf(stderr, "keyframes-panel: needs a project with an animated video clip\n");
            return 2;
        }
        ctx.selection->selectClip(animated->id);
        const QVector<int64_t> frames = keyframeops::allKeyFrames(*animated);
        ctx.selection->setKeyframes(keyframeops::keysAt(*animated, frames.value(2)));
        ctx.project->timeline()->setPlayhead(animated->start + frames.value(3));
        edit->setPanelVisible(PanelId::Keyframes, true);
        KeyframesPanel* kf = edit->keyframes();
        if (section == QLatin1String("dope"))
            kf->setView(KeyframesPanel::View::Keyframes);
        else if (section == QLatin1String("curves"))
            kf->setView(KeyframesPanel::View::Curves);
        else if (section == QLatin1String("absolute")) {
            kf->setView(KeyframesPanel::View::Curves);
            kf->setNormalised(false);
        } else if (section == QLatin1String("float")) {
            edit->setKeyframesFloating(true);
            if (QWidget* w = edit->keyframesWindow()) {
                w->resize(1600, 640);
                panel = w;
            }
        }
    } else if (target == QLatin1String("edit-single") || target == QLatin1String("edit-dual")) {
        // The viewer mode button in the viewer headers (spec 24.4).
        window.editPage()->setSingleViewer(target == QLatin1String("edit-single"));
    } else if (target == QLatin1String("edit-expanded")) {
        // Spec 365: the timeline viewer at the full height of the page, on a 1080x1920 timeline.
        ProjectSettings vertical = ctx.project->settings();
        vertical.width = 1080;
        vertical.height = 1920;
        ctx.project->setSettings(vertical);
        window.editPage()->setViewerExpanded(true);
    } else if (target == QLatin1String("edit-left")) {
        // Spec 262: the left column of the Edit page. KK_SCREENSHOT_LEFT=full|half (the toggle
        // left of the Media Pool button), KK_SCREENSHOT_LEFT_PANELS=a comma list of mediapool,
        // effects, editindex, keyframes, online (the panels that are open; the others are closed).
        EditPage* edit = window.editPage();
        const QStringList open = qEnvironmentVariable("KK_SCREENSHOT_LEFT_PANELS", QStringLiteral("effects"))
                                     .split(QLatin1Char(','), Qt::SkipEmptyParts);
        edit->setPanelVisible(PanelId::MediaPool, open.contains(QLatin1String("mediapool")));
        edit->setPanelVisible(PanelId::Effects, open.contains(QLatin1String("effects")));
        edit->setPanelVisible(PanelId::EditIndex, open.contains(QLatin1String("editindex")));
        edit->setPanelVisible(PanelId::Keyframes, open.contains(QLatin1String("keyframes")));
        edit->setPanelVisible(PanelId::OnlineResources, open.contains(QLatin1String("online")));
        searchOnline(edit);
        edit->setLeftColumnFullHeight(qEnvironmentVariable("KK_SCREENSHOT_LEFT") == QLatin1String("full"));
        // Spec 272: KK_SCREENSHOT_RIGHT=full (the right column at full height), KK_SCREENSHOT_MIXER_RIGHT=1
        // (Inspector opened, then the Mixer switched into the right column), KK_SCREENSHOT_NO_TOOLBAR=1
        // (Workspace > Show Interface Toolbar off).
        if (qEnvironmentVariableIntValue("KK_SCREENSHOT_MIXER_RIGHT") != 0) {
            edit->setPanelVisible(PanelId::Inspector, true);
            edit->switchPanel(PanelId::Inspector, PanelId::Mixer);
        } else if (qEnvironmentVariable("KK_SCREENSHOT_RIGHT") == QLatin1String("full")) {
            edit->setPanelVisible(PanelId::Inspector, true);
        }
        edit->setRightColumnFullHeight(qEnvironmentVariable("KK_SCREENSHOT_RIGHT") == QLatin1String("full"));
        if (qEnvironmentVariableIntValue("KK_SCREENSHOT_NO_TOOLBAR") != 0)
            window.setInterfaceToolbarShown(false);
        // Spec 267: KK_SCREENSHOT_COMPACT=1 shows compact panel headers (not remembered);
        // KK_SCREENSHOT_TITLE_MENU=mediapool|effects|editindex opens that panel's title drop-down.
        const bool compactShot = qEnvironmentVariableIntValue("KK_SCREENSHOT_COMPACT") != 0;
        PanelFrame::setCompactHeaders(compactShot, false);
        // The window settles to its final size after this: arrange the headers again then.
        QTimer::singleShot(250, &window, [compactShot] { PanelFrame::setCompactHeaders(compactShot, false); });
        const QString menuOf = qEnvironmentVariable("KK_SCREENSHOT_TITLE_MENU");
        if (!menuOf.isEmpty()) {
            PanelFrame* owner = menuOf == QLatin1String("inspector") ? static_cast<PanelFrame*>(edit->inspector())
                : menuOf == QLatin1String("effects") ? static_cast<PanelFrame*>(edit->effectsLibrary())
                : menuOf == QLatin1String("editindex")             ? static_cast<PanelFrame*>(edit->editIndex())
                                                                   : static_cast<PanelFrame*>(edit->mediaPool());
            openPopup = [owner, &titleMenu] { titleMenu = owner->openTitleMenu(); };
        }
    } else if (target == QLatin1String("transition")) {
        // The first transition on a video track, selected (spec 13.10), timeline zoomed to it.
        auto* timelinePanel = window.findChild<TimelinePanel*>();
        const TimelineData& data = ctx.project->timeline()->data();
        std::optional<TransitionRef> ref;
        for (const TrackData& track : data.videoTracks) {
            for (const ClipData& c : track.clips) {
                if (!ref && (c.transitionIn || c.transitionOut))
                    ref = TransitionRef {c.id, c.transitionIn.has_value()};
            }
        }
        if (!timelinePanel || !ref) {
            std::fprintf(stderr, "transition: needs a project with a video transition\n");
            return 2;
        }
        // KK_SCREENSHOT_INSPECTOR=1: the Inspector (it follows a selection only while shown)
        // opens on the Transition tab and the playhead sits in the middle of the transition.
        const bool inspectorShot = qEnvironmentVariableIntValue("KK_SCREENSHOT_INSPECTOR") != 0;
        if (inspectorShot)
            window.editPage()->setPanelVisible(PanelId::Inspector, true);
        timelinePanel->controller()->selectTransition(*ref);
        if (const auto range = editops::transitionWindow(data, ref->clipId, ref->head)) {
            if (inspectorShot)
                ctx.project->timeline()->setPlayhead((range->first + range->second) / 2);
            TimelineWidget* w = timelinePanel->timelineWidget();
            QTimer::singleShot(0, w, [w, range] {
                w->setPixelsPerFrame(6.0, 0);
                w->scrollToFrame(double(range->first) - 60);
            });
        }
    } else if (base == QLatin1String("retime")) {
        // Retime controls of the first media video clip, turned into three speed segments
        // (50 %, 100 % with a smooth ramp into it, 200 %) when it has no retime curve yet.
        // "retime:curve" also opens its retime curve in the inline curve editor.
        auto* timelinePanel = window.findChild<TimelinePanel*>();
        const ClipData* clip = nullptr;
        for (const TrackData& track : ctx.project->timeline()->data().videoTracks) {
            for (const ClipData& c : track.clips) {
                if (!clip && c.kind == ClipKind::Media && c.duration >= 30)
                    clip = &c;
            }
        }
        if (!timelinePanel || !clip) {
            std::fprintf(stderr, "retime: needs a project with a video clip of 30+ frames\n");
            return 2;
        }
        const quint64 id = clip->id;
        if (!retime::hasCurve(*clip)) {
            const int64_t start = clip->start;
            const int64_t third = clip->duration / 3;
            ctx.project->beginEdit(QStringLiteral("Retime"));
            TimelineData& data = ctx.project->timeline()->mutableData();
            retimeops::addSpeedPoint(data, id, start + third);
            retimeops::addSpeedPoint(data, id, start + 2 * third);
            retimeops::setSegmentSpeed(data, id, 0, 0.5);
            retimeops::setSegmentSpeed(data, id, 2, 2.0);
            retimeops::setPointRamp(data, id, 2 * third, Interp::Smooth);
            ctx.project->endEdit();
        }
        // Demo edits only: closing must not ask to save them.
        auto markClean = [&ctx] { ctx.project->undoStack()->setClean(); };
        clip = editops::clipById(ctx.project->timeline()->data(), id);
        TimelineController* tc = timelinePanel->controller();
        ctx.selection->selectClip(id);
        tc->setRetimeControlsShown(id, true);
        ctx.project->timeline()->setPlayhead(clip->start + clip->duration / 2);
        if (section == QLatin1String("curve"))
            tc->showRetimeCurve();
        markClean();
        TimelineWidget* w = timelinePanel->timelineWidget();
        const int64_t start = clip->start;
        const int64_t duration = clip->duration;
        QTimer::singleShot(0, w, [w, start, duration] {
            // The clip fills about three quarters of the track area.
            const double width = std::max(200, w->viewport()->width() - 220);
            w->setPixelsPerFrame(width * 0.75 / double(duration), 0);
            w->scrollToFrame(double(start) - double(duration) * 0.12);
        });
        panel = timelinePanel;
    } else if (base == QLatin1String("masks")) {
        // The first video clip with masks, its first mask active (on-screen controls shown)
        // and the Inspector scrolled to the Masks section. "masks:inspector" / "masks:viewer"
        // save only that panel.
        const ClipData* masked = nullptr;
        for (const TrackData& track : ctx.project->timeline()->data().videoTracks) {
            for (const ClipData& c : track.clips) {
                if (!masked && !c.masks.isEmpty())
                    masked = &c;
            }
        }
        if (!masked) {
            std::fprintf(stderr, "masks: needs a project with a masked video clip\n");
            return 2;
        }
        const int64_t playhead = ctx.project->timeline()->playhead();
        if (!masked->contains(playhead))
            ctx.project->timeline()->setPlayhead(masked->start);
        ctx.selection->selectClip(masked->id);
        const int activeIndex = std::clamp(
            qEnvironmentVariableIntValue("KK_SCREENSHOT_MASK"), 0, int(masked->masks.size()) - 1);
        ctx.selection->setActiveMask(masked->masks[activeIndex].id);
        if (ctx.actions->contains(QStringLiteral("view.onscreen_masks")))
            ctx.actions->action(QStringLiteral("view.onscreen_masks"))->setChecked(true);
        auto* inspector = window.findChild<InspectorPanel*>();
        if (inspector) {
            inspector->tabs()->setCurrentIndex(InspectorPanel::VideoTab);
            QTimer::singleShot(0, inspector, [inspector] {
                // Collapse Transform and Cropping so the Masks section is in view.
                for (ParamGroupBox* g : inspector->groups()) {
                    if (!g->objectName().startsWith(QLatin1String("mask")))
                        g->setCollapsed(true);
                }
            });
        }
        if (section == QLatin1String("inspector"))
            panel = inspector;
        else if (section == QLatin1String("viewer")) {
            for (ViewerPanel* viewer : ViewerPanel::allViewers()) {
                if (viewer->mode() == ViewerPanel::Mode::Timeline && viewer->isVisible())
                    panel = viewer;
            }
        }
    } else if (base == QLatin1String("multicam")) {
        QString error;
        panel = setupMulticamShot(window, section, &error);
        if (!error.isEmpty()) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 2;
        }
    } else if (base == QLatin1String("subtitles")) {
        // The caption of ST1 under the playhead (or its first caption) selected, the Inspector
        // on its Captions tab. "subtitles:inspector" saves only the Inspector.
        // KK_SCREENSHOT_CAPTION_STYLE=<style id> (animated caption styles, spec 258): a project
        // without captions gets a subtitle track with that style and a caption of eleven
        // words over a plain picture; KK_SCREENSHOT_CAPTION_FRAME=<n> puts the playhead n
        // frames into the caption (default 20 of its 75).
        if (const QString styleId = qEnvironmentVariable("KK_SCREENSHOT_CAPTION_STYLE");
            !styleId.isEmpty()) {
            Timeline* tl = ctx.project->timeline();
            TimelineData& d = tl->mutableData();
            if (d.subtitleTracks.empty()) {
                TrackData st = subtitles::makeSubtitleTrack();
                st.id = d.allocateId();
                d.subtitleTracks.push_back(st);
                ClipData caption = subtitles::makeCaption(
                    QStringLiteral("Animated captions follow every word you say"), 0, 75);
                caption.id = d.allocateId();
                d.subtitleTracks.front().clips.push_back(caption);
            }
            d.subtitleTracks.front().subtitleStyle.setStatic(subtitles::AnimStyle, styleId);
            if (d.videoTracks.empty() || d.videoTracks.front().clips.empty()) {
                if (d.videoTracks.empty())
                    editops::addTrack(d, TrackType::Video);
                ClipData solid;
                solid.id = d.allocateId();
                solid.kind = ClipKind::Solid;
                solid.solidColor = QColor(0x2b, 0x3a, 0x55);
                solid.duration = 90;
                d.videoTracks.front().clips.push_back(solid);
            }
            tl->setPlayhead(qEnvironmentVariableIsSet("KK_SCREENSHOT_CAPTION_FRAME")
                    ? qEnvironmentVariableIntValue("KK_SCREENSHOT_CAPTION_FRAME")
                    : 20);
            tl->notifyChanged();
        }
        const TimelineData& data = ctx.project->timeline()->data();
        if (data.subtitleTracks.empty() || data.subtitleTracks.front().clips.empty()) {
            std::fprintf(stderr, "subtitles: needs a project with captions on ST1\n");
            return 2;
        }
        const TrackData& st = data.subtitleTracks.front();
        const int64_t playhead = ctx.project->timeline()->playhead();
        const ClipData* caption = st.clipAt(playhead);
        if (!caption) {
            caption = &st.clips.front();
            ctx.project->timeline()->setPlayhead(caption->start);
        }
        // The Inspector follows a selection only while it is shown.
        window.editPage()->setPanelVisible(PanelId::Inspector, true);
        ctx.selection->selectClip(caption->id);
        auto* inspector = window.findChild<InspectorPanel*>();
        if (inspector)
            inspector->tabs()->setCurrentIndex(InspectorPanel::TitleTab);
        if (section == QLatin1String("inspector"))
            panel = inspector;
    } else if (base == QLatin1String("levels") || base == QLatin1String("stacked")
        || base == QLatin1String("clip-attributes")) {
        // Spec section 32. The first media item with video and audio is put on the timeline
        // (when it is empty); "levels": volume keys on its audio clip and fades on both parts;
        // "stacked": a second timeline with the clip, View > Stacked Timelines on;
        // "clip-attributes[:audio|timecode]": the Clip Attributes dialog of the item.
        auto* timelinePanel = window.findChild<TimelinePanel*>();
        const QStringList importPaths = qEnvironmentVariable("KK_SCREENSHOT_IMPORT")
                                            .split(QLatin1Char(':'), Qt::SkipEmptyParts);
        if (!importPaths.isEmpty())
            ctx.project->importMedia(importPaths);
        const MediaItem* item = nullptr;
        for (const MediaItem& m : ctx.project->mediaPool()->items()) {
            if (!item && m.kind == MediaItemKind::File && m.info.hasVideo && m.info.hasAudio)
                item = &m;
        }
        if (!timelinePanel || !item) {
            std::fprintf(
                stderr, "%s: needs a project with a video file with sound\n", qPrintable(base));
            return 2;
        }
        const QString mediaId = item->id;
        const int64_t lengthUs = std::min<int64_t>(item->info.durationUs, 8'000'000);
        TimelineController* tc = timelinePanel->controller();
        auto placeClip = [&] {
            if (ctx.project->timeline()->data().duration() > 0)
                return;
            ctx.project->timeline()->setPlayhead(0);
            tc->insertSource(mediaId, 0, lengthUs, SourceEditMode::Overwrite);
        };
        if (base == QLatin1String("clip-attributes")) {
            auto d = std::make_unique<ClipAttributesDialog>(*item, 1, &window);
            if (section == QLatin1String("audio"))
                d->tabs()->setCurrentIndex(1);
            else if (section == QLatin1String("timecode"))
                d->tabs()->setCurrentIndex(2);
            else if (section == QLatin1String("raw"))
                d->tabs()->setCurrentIndex(d->tabs()->count() - 1);
            d->adjustSize();
            dialog = std::move(d);
            delayMs = kDialogSettleDelayMs;
        } else {
            placeClip();
            ctx.project->beginEdit(QStringLiteral("Demo"));
            TimelineData& d = ctx.project->timeline()->mutableData();
            if (base == QLatin1String("levels") && !d.audioTracks.empty())
                d.audioTracks.front().height = 120; // room for the level line
            const TimelineData& data = d;
            for (const auto* tracks : {&data.videoTracks, &data.audioTracks}) {
                for (const TrackData& t : *tracks) {
                    for (const ClipData& c : t.clips) {
                        levelops::setFade(d, c.id, true, c.duration / 6);
                        levelops::setFade(d, c.id, false, c.duration / 4);
                        if (&t == &data.audioTracks.front() && base == QLatin1String("levels")) {
                            levelops::addVolumeKey(d, c.id, c.duration / 3);
                            levelops::addVolumeKey(d, c.id, c.duration / 2);
                            levelops::addVolumeKey(d, c.id, c.duration * 2 / 3);
                            levelops::offsetVolume(d, c.id, c.duration / 2, -12.0);
                        }
                    }
                }
            }
            ctx.project->endEdit();
            if (base == QLatin1String("stacked")) {
                const quint64 first = ctx.project->activeTimelineUid();
                const quint64 second = ctx.project->createTimeline(QStringLiteral("Timeline B"));
                ctx.project->setActiveTimeline(second);
                ctx.project->timeline()->setPlayhead(0);
                tc->insertSource(mediaId, 0, lengthUs / 2, SourceEditMode::Overwrite);
                ctx.project->timeline()->setPlayhead(25);
                ctx.project->setActiveTimeline(first);
                ctx.project->closeTab(second); // Timeline B lives in the upper pane only
                ctx.project->timeline()->setPlayhead(60);
                timelinePanel->setStackedTimelines(true);
            }
            ctx.project->undoStack()->setClean(); // demo edits: closing must not ask
            TimelineWidget* w = timelinePanel->timelineWidget();
            QTimer::singleShot(0, w, [w] { w->zoomToFit(); });
            panel = timelinePanel;
        }
    } else if (base == QLatin1String("clip")) {
        // "clip:<track>[:video|audio|effects|title]" (user guide): the clip of that track
        // ("V2", "A1", "ST1") under the playhead, else its first clip, selected with the
        // Inspector on that tab. KK_SCREENSHOT_ONSCREEN=transform|crop|masks turns on those
        // on-screen controls of the timeline viewer.
        const QString trackName = section.section(QLatin1Char(':'), 0, 0);
        const QString tab = section.section(QLatin1Char(':'), 1);
        const TimelineData& data = ctx.project->timeline()->data();
        const QHash<QChar, TrackType> types {{QLatin1Char('V'), TrackType::Video},
            {QLatin1Char('A'), TrackType::Audio}, {QLatin1Char('S'), TrackType::Subtitle}};
        const int digits = trackName.startsWith(QLatin1String("ST")) ? 2 : 1;
        const int index = trackName.mid(digits).toInt() - 1;
        const TrackData* track = trackName.isEmpty() || index < 0
            ? nullptr
            : data.track(TrackRef {types.value(trackName.front(), TrackType::Video), index});
        if (!track || track->clips.empty()) {
            std::fprintf(stderr, "clip: no clip on track '%s'\n", qPrintable(trackName));
            return 2;
        }
        const ClipData* clip = track->clipAt(ctx.project->timeline()->playhead());
        if (tab == QLatin1String("transition")) {
            // The first clip of the track with a transition (and the Inspector's Transition tab).
            clip = nullptr;
            for (const ClipData& c : track->clips)
                if (!clip && (c.transitionIn || c.transitionOut))
                    clip = &c;
        }
        if (!clip)
            clip = &track->clips.front();
        if (!tab.isEmpty())
            window.editPage()->setPanelVisible(PanelId::Inspector, true); // it follows only while shown
        ctx.selection->selectClip(clip->id);
        if (auto* inspector = window.editPage()->findChild<InspectorPanel*>()) {
            const QHash<QString, int> tabs {{QStringLiteral("video"), InspectorPanel::VideoTab},
                {QStringLiteral("audio"), InspectorPanel::AudioTab},
                {QStringLiteral("effects"), InspectorPanel::EffectsTab},
                {QStringLiteral("title"), InspectorPanel::TitleTab},
                {QStringLiteral("transition"), InspectorPanel::TransitionTab}};
            if (tabs.contains(tab)) {
                inspector->inspect(clip->id, InspectorPanel::Tab(tabs.value(tab)));
                // The Inspector rebuilds for the selection and shows the Video tab again: ask once more
                // when it has settled.
                for (const int ms : {500, 1200, 2000, 2600})
                    QTimer::singleShot(ms, inspector, [inspector, id = clip->id, index = tabs.value(tab)] {
                        inspector->inspect(id, InspectorPanel::Tab(index));
                    });
            }
        }
        // KK_SCREENSHOT_SOURCE=<media item name> (readme): that item in the source viewer.
        const QString sourceName = qEnvironmentVariable("KK_SCREENSHOT_SOURCE");
        for (const MediaItem& item : ctx.project->mediaPool()->items()) {
            if (!sourceName.isEmpty() && item.name == sourceName)
                window.editPage()->sourceViewer()->setSourceMedia(item.id);
        }
        const QString onscreen = qEnvironmentVariable("KK_SCREENSHOT_ONSCREEN");
        const QString onscreenId = QStringLiteral("view.onscreen_") + onscreen;
        if (!onscreen.isEmpty() && ctx.actions->contains(onscreenId))
            ctx.actions->action(onscreenId)->setChecked(true);
    } else if (base == QLatin1String("popup")) {
        // "popup:<page>:<object name>[:<n>]": the n-th (default 0) tool button with a menu or
        // combo box of that object name on that page, with its popup open.
        // KK_SCREENSHOT_SUBMENU=<n> also opens the n-th submenu of a menu. A development aid
        // for checking popup sizes.
        const QStringList parts = section.split(QLatin1Char(':'));
        window.setCurrentPage(parts.value(0));
        for (int i = 0; i < 20; ++i)
            QCoreApplication::processEvents();
        // Opened right before the grab: the page's panels may still rebuild their widgets.
        openPopup = [&window, &popups, &popupAnchor, parts] {
            const QString name = parts.value(1);
            const int index = parts.value(2).toInt();
            int seen = 0;
            QWidget* found = nullptr;
            // "@combo" is any combo box, in tree order (to step through a page's combos).
            const bool anyCombo = name == QLatin1String("@combo");
            for (QWidget* w : window.findChildren<QWidget*>(anyCombo ? QString() : name)) {
                if (anyCombo && !qobject_cast<QComboBox*>(w))
                    continue;
                if (w->isVisibleTo(&window)
                    && (qobject_cast<QToolButton*>(w) || qobject_cast<QComboBox*>(w))
                    && seen++ == index)
                    found = w;
            }
            if (!found) {
                std::fprintf(stderr, "popup: no widget '%s'\n", qPrintable(name));
                return;
            }
            popupAnchor
                = QRect(window.mapFromGlobal(found->mapToGlobal(QPoint(0, 0))), found->size());
            if (auto* picker = qobject_cast<FontPicker*>(found)) {
                // The font browser (issue 25): its popup is a child window of the picker.
                picker->openPopup();
                popups = {picker->findChild<FontPickerPopup*>()};
            } else if (auto* button = qobject_cast<QToolButton*>(found); button && button->menu()) {
                QMenu* menu = button->menu();
                menu->popup(button->mapToGlobal(button->rect().bottomLeft()));
                popups = {menu};
                const int sub = qEnvironmentVariableIsSet("KK_SCREENSHOT_SUBMENU")
                    ? qEnvironmentVariableIntValue("KK_SCREENSHOT_SUBMENU")
                    : -1;
                int n = 0;
                for (QAction* a : menu->actions()) {
                    if (a->menu() && n++ == sub) {
                        menu->setActiveAction(a);
                        a->menu()->popup(menu->mapToGlobal(menu->actionGeometry(a).topRight()));
                        popups.append(a->menu());
                    }
                }
            } else if (auto* combo = qobject_cast<QComboBox*>(found)) {
                combo->showPopup();
                popups = {combo->view()->window()};
            }
        };
    } else if (base == QLatin1String("comp-fontpicker")) {
        // "comp-fontpicker" (issue 25): the Text node of the open composition selected and the
        // font browser of its Inspector open (KK_SCREENSHOT_SEARCH=<text> typed in its search).
        window.setCurrentPage(QStringLiteral("compositing"));
        CompositingPage* comp = window.compositingPage();
        for (const CompNode& node : comp->session()->composition().nodes) {
            if (node.type == nodetypes::Text)
                comp->session()->setSelection({node.id}, {}, node.id);
        }
        for (int i = 0; i < 40; ++i)
            QCoreApplication::processEvents();
        openPopup = [&window, &popups, &popupAnchor] {
            for (FontPicker* picker : window.findChildren<FontPicker*>()) {
                if (!picker->isVisibleTo(&window))
                    continue;
                popupAnchor = QRect(
                    window.mapFromGlobal(picker->mapToGlobal(QPoint(0, 0))), picker->size());
                picker->openPopup();
                if (auto* popup = picker->findChild<FontPickerPopup*>()) {
                    if (const QString text = qEnvironmentVariable("KK_SCREENSHOT_SEARCH"); !text.isEmpty())
                        popup->search()->setText(text);
                    popups = {popup};
                }
                return;
            }
            std::fprintf(stderr, "comp-fontpicker: no font field\n");
        };
    } else if (base == QLatin1String("comp-model")) {
        // "comp-model" (spec 384): a Model 3D node with the file KK_SCREENSHOT_MODEL added and
        // selected; what the file holds is printed (for checking files from other programs).
        window.setCurrentPage(QStringLiteral("compositing"));
        for (int i = 0; i < 20; ++i)
            QCoreApplication::processEvents();
        CompSession* session = window.compositingPage()->session();
        const QString path = qEnvironmentVariable("KK_SCREENSHOT_MODEL");
        const auto model = render::model3d::load(path);
        qsizetype vertices = 0, deforming = 0;
        for (const render::model3d::Part& part : model->parts) {
            vertices += part.mesh.positions.size();
            deforming += part.deforms();
        }
        std::printf("model: %s | error: %s | warnings: %s | parts %d, vertices %d, deforming %d, "
                    "bones %d, animations %d | size %g x %g x %g\n",
            qPrintable(QFileInfo(path).fileName()), qPrintable(model->error),
            qPrintable(model->warnings.join(QLatin1Char(' '))), int(model->parts.size()),
            int(vertices), int(deforming), model->skins.isEmpty() ? 0 : int(model->skins[0].joints.size()),
            int(model->animations.size()), double(model->max.x() - model->min.x()),
            double(model->max.y() - model->min.y()), double(model->max.z() - model->min.z()));
        std::fflush(stdout);
        const quint64 id = session->addNode(nodetypes::Model3D);
        session->edit(QStringLiteral("Model"), [id, path](Composition& c) {
            CompNode* n = c.node(id);
            if (!n)
                return false;
            n->params.setStatic(nodekeys::ModelPath, path);
            return true;
        });
        session->setSelection({id}, {}, id);
        session->setViewerNode(0, id);
    } else if (base == QLatin1String("comp-addmenu")) {
        // "comp-addmenu[:<folder name>]" (issue 29): the Compositing page's Add Node menu with its
        // Effects folder (or the folder named) open; a development aid for checking the grouping.
        window.setCurrentPage(QStringLiteral("compositing"));
        for (int i = 0; i < 20; ++i)
            QCoreApplication::processEvents();
        CompositingPage* comp = window.compositingPage();
        const QString folderName = section.isEmpty() ? NodeRegistry::categoryName(NodeCategory::Effect) : section;
        openPopup = [&window, &popups, comp, folderName] {
            QMenu* context = comp->nodeEditor()->buildContextMenu(QPointF(60, 60), &window);
            QMenu* add = context->findChild<QMenu*>(QStringLiteral("AddNodeMenu"));
            if (!add)
                return;
            add->popup(window.mapToGlobal(QPoint(window.width() / 2 - 300, window.height() / 2 - 250)));
            popups = {add};
            for (QAction* a : add->actions()) {
                if (a->menu() && a->text() == folderName) {
                    add->setActiveAction(a);
                    a->menu()->popup(add->mapToGlobal(add->actionGeometry(a).topRight()));
                    popups.append(a->menu());
                    // The first sub-folder, open too.
                    for (QAction* b : a->menu()->actions()) {
                        if (b->menu()) {
                            a->menu()->setActiveAction(b);
                            b->menu()->popup(a->menu()->mapToGlobal(a->menu()->actionGeometry(b).topRight()));
                            popups.append(b->menu());
                            break;
                        }
                    }
                }
            }
        };
    } else if (base == QLatin1String("menu")) {
        // "menu:<category>[:<submenu category>]" (user guide): that menu of the menu bar open
        // (and its submenu), KK_SCREENSHOT_MENU_ITEM=<action id> highlighted in the last one.
        const QString category = section.section(QLatin1Char(':'), 0, 0);
        const QString subCategory = section.section(QLatin1Char(':'), 1);
        QMenu* top = findMenu(&window, category);
        QMenu* sub = subCategory.isEmpty() ? nullptr : findMenu(&window, subCategory);
        if (!top || (!subCategory.isEmpty() && !sub)) {
            std::fprintf(stderr, "menu: no menu '%s'\n", qPrintable(section));
            return 2;
        }
        QMenuBar* bar = window.menuBar();
        const QRect barItem = bar->actionGeometry(top->menuAction());
        top->popup(bar->mapToGlobal(barItem.bottomLeft()));
        menus = {top};
        if (sub) {
            top->setActiveAction(sub->menuAction());
            const QRect subItem = top->actionGeometry(sub->menuAction());
            sub->popup(top->mapToGlobal(subItem.topRight()));
            menus.append(sub);
        }
        const QString itemId = qEnvironmentVariable("KK_SCREENSHOT_MENU_ITEM");
        if (!itemId.isEmpty() && ctx.actions->contains(itemId))
            menus.last()->setActiveAction(ctx.actions->action(itemId));
    } else if (target == QLatin1String("normalize-audio")) {
        // Clip > Normalize Audio Levels of every audio clip of the timeline (user guide).
        QVector<quint64> ids;
        for (const TrackData& track : ctx.project->timeline()->data().audioTracks) {
            for (const ClipData& c : track.clips)
                ids.append(c.id);
        }
        if (ids.isEmpty()) {
            std::fprintf(stderr, "normalize-audio: needs a project with audio clips\n");
            return 2;
        }
        ctx.selection->setClips(ids);
        auto d = std::make_unique<NormalizeAudioDialog>(
            ctx.project, normalizeTargets(*ctx.project, *ctx.selection), &window);
        d->adjustSize();
        dialog = std::move(d);
        delayMs = kDialogSettleDelayMs;
    } else if (target == QLatin1String("script-timeline")) {
        // Media Pool > New Timeline from Script of every clip of the pool, with a short script.
        QStringList ids;
        for (const MediaItem& m : ctx.project->mediaPool()->state().items)
            ids.append(m.id);
        auto d = std::make_unique<ScriptTimelineDialog>(ctx.project, ids, &window);
        if (auto* text = d->findChild<QPlainTextEdit*>(QStringLiteral("ScriptText")))
            text->setPlainText(QStringLiteral("Welcome back to the workshop.\n"
                                              "Today we build a small wooden shelf.\n"
                                              "You only need three boards and a saw."));
        dialog = std::move(d);
        delayMs = kDialogSettleDelayMs;
    } else if (target == QLatin1String("voiceover") || target == QLatin1String("adr")) {
        // Spec 377: the Voice-Over window of the Edit page / the cue list of the Audio page,
        // with a pretend microphone and demo cues. KK_SCREENSHOT_LONG=1 lengthens every text
        // as a German translation would.
        static LongTexts longTexts;
        if (qEnvironmentVariableIntValue("KK_SCREENSHOT_LONG") == 1)
            QCoreApplication::installTranslator(&longTexts);
        window.setCurrentPage(
            target == QLatin1String("adr") ? QStringLiteral("audio") : QStringLiteral("edit"));
        if (ctx.voiceOver) {
            ctx.voiceOver->setInputFactory(
                [](const QByteArray&, QString*) -> std::unique_ptr<AudioInput> {
                    return std::make_unique<PretendInput>();
                });
            ctx.voiceOver->setDeviceSource(
                [] {
                    return QList<AudioInputDevice> {
                        {"mic", "Built-in Audio Analog Stereo", true}};
                },
                [] { return QString(); });
        }
        if (target == QLatin1String("voiceover")) {
            auto d = std::make_unique<VoiceOverPanel>(ctx, &window);
            d->show();
            d->adjustSize();
            dialog = std::move(d);
        } else {
            const double fps = ctx.project->timeline()->data().fps.toDouble();
            ctx.project->beginEdit(QStringLiteral("Cues"));
            TimelineData& data = ctx.project->timeline()->mutableData();
            const char* lines[][2] = {{"Anna", "I never said the train was late."},
                {"Ben", "Then who took the key from the kitchen table?"},
                {"Anna", "Ask him yourself."}};
            int at = 2;
            for (const auto& line : lines) {
                AdrCue cue;
                cue.id = data.allocateId();
                cue.in = int64_t(at * fps);
                cue.out = int64_t((at + 3) * fps);
                cue.character = QString::fromLatin1(line[0]);
                cue.text = QString::fromLatin1(line[1]);
                data.adrCues.push_back(cue);
                at += 5;
            }
            ctx.project->endEdit();
            ctx.project->undoStack()->setClean();
            dialog = std::make_unique<AdrPanel>(ctx, &window);
        }
        delayMs = kDialogSettleDelayMs;
    } else if (target == QLatin1String("sound-library")) {
        // Spec 378: the Audio page with the Sound Library over KK_SCREENSHOT_SOUNDS=<folder>.
        window.setCurrentPage(QStringLiteral("audio"));
        window.audioPage()->setSoundLibraryVisible(true);
        SoundLibraryPanel* library = window.audioPage()->soundLibrary();
        library->addFolder(qEnvironmentVariable("KK_SCREENSHOT_SOUNDS"));
        QElapsedTimer wait;
        wait.start();
        while (library->listed().isEmpty() && wait.elapsed() < 5000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        if (!library->listed().isEmpty())
            library->select(library->listed().first());
        delayMs = kDialogSettleDelayMs;
    } else if (target == QLatin1String("ripple-silence")) {
        // Edit > Ripple Delete Silence of every audio clip of the timeline (user guide).
        QVector<quint64> ids;
        for (const TrackData& track : ctx.project->timeline()->data().audioTracks) {
            for (const ClipData& c : track.clips)
                ids.append(c.id);
        }
        if (ids.isEmpty()) {
            std::fprintf(stderr, "ripple-silence: needs a project with audio clips\n");
            return 2;
        }
        ctx.selection->setClips(ids);
        auto d = std::make_unique<RippleDeleteSilenceDialog>(
            ctx.project, silenceTargets(*ctx.project, *ctx.selection), &window);
        d->adjustSize();
        dialog = std::move(d);
        delayMs = kDialogSettleDelayMs * 2; // the audio is analysed on a worker first
    } else if (target == QLatin1String("ripple-silence-timeline")) {
        // Spec 266: the Edit page with the dialog beside the timeline and the silent areas in
        // red on the clips (KK_SCREENSHOT_DEMO=long-audio KK_SCREENSHOT_MEDIA=<a recording with
        // pauses>; the dialog's settings stay as they are, so the red follows its threshold).
        window.setCurrentPage(QStringLiteral("edit"));
        QVector<quint64> ids;
        for (const TrackData& track : ctx.project->timeline()->data().audioTracks) {
            for (const ClipData& c : track.clips)
                ids.append(c.id);
        }
        if (ids.isEmpty()) {
            std::fprintf(stderr, "ripple-silence-timeline: needs a project with audio clips\n");
            return 2;
        }
        ctx.selection->setClips(ids);
        // KK_SCREENSHOT_ZOOM=<pixels per frame> and KK_SCREENSHOT_SCROLL=<frame>: the timeline
        // zoomed and scrolled under the dialog (it does not block the timeline).
        for (TimelineWidget* view : window.findChildren<TimelineWidget*>()) {
            if (qEnvironmentVariableIsSet("KK_SCREENSHOT_ZOOM"))
                view->setPixelsPerFrame(qEnvironmentVariable("KK_SCREENSHOT_ZOOM").toDouble(), 0);
            if (qEnvironmentVariableIsSet("KK_SCREENSHOT_SCROLL"))
                view->scrollToFrame(qEnvironmentVariable("KK_SCREENSHOT_SCROLL").toLongLong());
        }
        auto silenceDialog = std::make_unique<RippleDeleteSilenceDialog>(
            ctx.project, silenceTargets(*ctx.project, *ctx.selection), &window);
        silenceDialog->setWindowFlag(Qt::Tool, true);
        silenceDialog->adjustSize();
        silenceDialog->move(window.mapToGlobal(QPoint(window.width() - silenceDialog->width() - 24, 70)));
        silenceDialog->show();
        silenceDialog->waitForAnalysis();
        toolWindow = silenceDialog.get();
        toolOwner = std::move(silenceDialog);
        delayMs = kDialogSettleDelayMs;
    } else if (base == QLatin1String("media") && !section.isEmpty()) {
        // "media:<item name>" (readme): the Media page with that media item selected, so the
        // viewer shows it and the Metadata panel lists its properties; Media Storage shows
        // the item's folder.
        window.setCurrentPage(QStringLiteral("media"));
        QString id;
        QString path;
        for (const MediaItem& item : ctx.project->mediaPool()->items()) {
            if (item.name == section) {
                id = item.id;
                path = item.path;
            }
        }
        if (id.isEmpty() || !window.mediaPage()->mediaPool()->selectMedia(id)) {
            std::fprintf(stderr, "media: no media item '%s'\n", qPrintable(section));
            return 2;
        }
        if (auto* storage = window.mediaPage()->findChild<MediaBrowserPanel*>()) {
            const QDir folder = QFileInfo(path).absoluteDir();
            QDir parent = folder;
            parent.cdUp();
            storage->setRootPath(parent.absolutePath());
            storage->showFolder(folder.absolutePath());
        }
        // Halfway into the clip: a typical frame rather than the first one.
        QTimer::singleShot(0, &window, [&window] {
            ViewerPanel* viewer = window.mediaPage()->viewer();
            if (PlaybackEngine* engine = viewer ? viewer->engine() : nullptr)
                engine->seek(engine->duration() / 2);
        });
    } else if (target == QLatin1String("mediapool")) {
        panel = window.findChild<MediaPoolPanel*>();
    } else if (base == QLatin1String("effects")) {
        // "effects:<descriptor id>" also selects that item (its folders expanded, scrolled to).
        if (Page* edit = window.page(QStringLiteral("edit")))
            edit->setPanelVisible(PanelId::Effects, true);
        auto* library = window.findChild<EffectsLibraryPanel*>();
        if (library && !section.isEmpty() && !selectLibraryItem(library, section)) {
            std::fprintf(stderr, "effects: no library item '%s'\n", qPrintable(section));
            return 2;
        }
        panel = library;
    } else if (base == QLatin1String("fx")) {
        // "fx:<effect id>[:inspector|viewer]" (user guide): the top-most video clip carrying
        // that effect selected, the playhead in its middle, the Inspector on its Effects tab.
        // KK_SCREENSHOT_PICKER=1 also checks the first eyedropper of the Inspector.
        const QString effectId = section.section(QLatin1Char(':'), 0, 0);
        const QString part = section.section(QLatin1Char(':'), 1);
        const ClipData* found = nullptr;
        const auto& tracks = ctx.project->timeline()->data().videoTracks;
        for (auto t = tracks.rbegin(); t != tracks.rend() && !found; ++t) {
            for (const ClipData& c : t->clips) {
                const bool has = std::any_of(c.effects.begin(), c.effects.end(),
                    [&](const EffectInstance& fx) { return fx.type == effectId; });
                if (!found && has)
                    found = &c;
            }
        }
        if (!found) {
            std::fprintf(stderr, "fx: no video clip with effect '%s'\n", qPrintable(effectId));
            return 2;
        }
        ctx.selection->selectClip(found->id);
        if (!found->contains(ctx.project->timeline()->playhead()))
            ctx.project->timeline()->setPlayhead(found->start + found->duration / 2);
        auto* inspector = window.findChild<InspectorPanel*>();
        if (inspector) {
            inspector->tabs()->setCurrentIndex(InspectorPanel::EffectsTab);
            if (qEnvironmentVariableIntValue("KK_SCREENSHOT_PICKER") == 1) {
                QTimer::singleShot(0, inspector, [inspector] {
                    if (auto* picker = inspector->findChild<QAbstractButton*>(
                            QStringLiteral("ColorPickerButton")))
                        picker->click();
                });
            }
        }
        if (part == QLatin1String("inspector"))
            panel = inspector;
        else if (part == QLatin1String("viewer"))
            panel = timelineViewer();
    } else if (target == QLatin1String("change-speed")) {
        // Clip > Change Clip Speed (R) of the first media video clip (user guide).
        const ClipData* clip = nullptr;
        for (const TrackData& track : ctx.project->timeline()->data().videoTracks) {
            for (const ClipData& c : track.clips) {
                if (!clip && c.kind == ClipKind::Media)
                    clip = &c;
            }
        }
        if (!clip) {
            std::fprintf(stderr, "change-speed: needs a project with a video clip\n");
            return 2;
        }
        ctx.selection->selectClip(clip->id);
        Rational sourceFps;
        if (const MediaItem* item = ctx.project->mediaPool()->item(clip->mediaId))
            sourceFps = item->info.frameRate;
        auto d = std::make_unique<ChangeSpeedDialog>(
            *clip, ctx.project->timeline()->data().fps, sourceFps, &window);
        d->adjustSize();
        dialog = std::move(d);
        delayMs = kDialogSettleDelayMs;
    } else if (target == QLatin1String("handles-dialog")) {
        // Resolve's "Insufficient handles" question for a transition (#45).
        auto* box = timelinedialogs::makeHandlesBox(&window);
        box->adjustSize();
        dialog.reset(box);
        delayMs = kDialogSettleDelayMs;
    } else if (base == QLatin1String("transition-trim") || base == QLatin1String("overlap-transition")) {
        // "overlap-transition:before|after" (#45, spec 273): the same clips with a transition at
        // both cuts; after, each is made 16 frames longer in overlap mode and the track closes up.
        // "transition-trim:before|after" (#45): three clips without media beyond their cuts,
        // then (after) a default transition added at both cuts with Trim Clips.
        auto* timelinePanel = window.findChild<TimelinePanel*>();
        Project* project = ctx.project;
        project->beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project->timeline()->mutableData();
        for (auto& track : d.videoTracks)
            track.clips.clear();
        for (auto& track : d.audioTracks)
            track.clips.clear();
        const int64_t length = int64_t(d.fps.num) * 4 / std::max<int64_t>(1, d.fps.den);
        const QStringList names {QStringLiteral("Beach"), QStringLiteral("Street"),
            QStringLiteral("Harbour")};
        QVector<quint64> ids;
        for (int i = 0; i < names.size(); ++i) {
            ClipData c;
            c.kind = ClipKind::Media;
            c.name = names[i];
            c.start = i * length;
            c.duration = length;
            c.sourceDurationUs = length * 1'000'000 * d.fps.den / std::max<int64_t>(1, d.fps.num);
            ids.append(editops::overwriteClip(d, {TrackType::Video, 0}, c));
        }
        if (base == QLatin1String("overlap-transition")) {
            for (int i = 1; i < ids.size(); ++i) {
                TransitionData t = EffectRegistry::instance().createTransition(
                    QStringLiteral("cross_dissolve"), 8);
                editops::placeTransition(d, ids[i], true, t, false);
            }
            if (section == QLatin1String("after"))
                for (int i = 1; i < ids.size(); ++i)
                {
                    editops::setTransitionOverlap(d, ids[i], true, true, true);
                    editops::setTransitionDurationOverlap(d, ids[i], true, 24, true);
                }
        } else if (section == QLatin1String("after")) {
            for (int i = 1; i < ids.size(); ++i) {
                TransitionData t = EffectRegistry::instance().createTransition(
                    QStringLiteral("cross_dissolve"), project->standardTransitionFrames());
                editops::placeTransition(d, ids[i], true, t);
                editops::trimForTransition(d, ids[i], true);
            }
        }
        project->endEdit();
        project->undoStack()->setClean();
        if (timelinePanel) {
            TimelineWidget* w = timelinePanel->timelineWidget();
            QTimer::singleShot(0, w, [w] { w->zoomToFit(); });
        }
        panel = timelinePanel;
    } else if (target == QLatin1String("timeline")) {
        // The timeline panel alone, zoomed to fit (user guide).
        auto* timelinePanel = window.findChild<TimelinePanel*>();
        if (timelinePanel) {
            TimelineWidget* w = timelinePanel->timelineWidget();
            QTimer::singleShot(0, w, [w] { w->zoomToFit(); });
        }
        panel = timelinePanel;
    } else if (base == QLatin1String("deliver")) {
        // "deliver:inout": the Deliver page with the YouTube 1080p preset (KK_SCREENSHOT_PRESET
        // = another preset id) and Render: In/Out Range; "deliver:queue" also adds the job to
        // the render queue (not rendered).
        window.setCurrentPage(QStringLiteral("deliver"));
        const QString preset = qEnvironmentVariableIsSet("KK_SCREENSHOT_PRESET")
            ? qEnvironmentVariable("KK_SCREENSHOT_PRESET")
            : QStringLiteral("youtube_1080p");
        auto* tile = window.findChild<QAbstractButton*>(QStringLiteral("PresetTile_") + preset);
        auto* range = window.findChild<QComboBox*>(QStringLiteral("RenderRange"));
        if (!tile || !range) {
            std::fprintf(stderr, "deliver: no preset '%s'\n", qPrintable(preset));
            return 2;
        }
        // KK_SCREENSHOT_QUEUE=<preset id,...> (readme): "deliver:queue" first queues a job of
        // each of these presets (Entire Timeline), then the one shown.
        const bool queue = section == QLatin1String("queue");
        QList<QAbstractButton*> extraTiles;
        const QStringList extraIds = queue ? qEnvironmentVariable("KK_SCREENSHOT_QUEUE")
                                                 .split(QLatin1Char(','), Qt::SkipEmptyParts)
                                           : QStringList();
        for (const QString& id : extraIds) {
            auto* other = window.findChild<QAbstractButton*>(QStringLiteral("PresetTile_") + id);
            if (!other) {
                std::fprintf(stderr, "deliver: no preset '%s'\n", qPrintable(id));
                return 2;
            }
            extraTiles.append(other);
        }
        tile->click();
        range->setCurrentIndex(1); // In/Out Range
        // KK_SCREENSHOT_LOCATION: the folder shown in Location (after a queued job took the
        // real one), so pictures do not show the temporary folder the shot runs in.
        const QString location = qEnvironmentVariable("KK_SCREENSHOT_LOCATION");
        QTimer::singleShot(0, &window, [&window, location, queue, tile, range, extraTiles] {
            auto addToQueue = [&window] {
                const auto buttons = window.findChildren<QPushButton*>();
                for (QPushButton* b : buttons) {
                    if (b->isVisible()
                        && b->text() == RenderSettingsPanel::tr("Add to Render Queue"))
                        b->click();
                }
            };
            if (!extraTiles.isEmpty()) {
                for (QAbstractButton* other : extraTiles) {
                    other->click();
                    range->setCurrentIndex(0); // Entire Timeline
                    addToQueue();
                }
                tile->click();
                range->setCurrentIndex(1);
            }
            if (queue)
                addToQueue();
            auto* field = window.findChild<QLineEdit*>(QStringLiteral("RenderLocation"));
            if (field && !location.isEmpty())
                field->setText(location);
        });
        // User guide: KK_SCREENSHOT_RENDER_RESOLUTION=<index> picks a Resolution entry,
        // KK_SCREENSHOT_RENDER_TAB=<index> a settings tab (0 Video, 1 Audio, 2 File),
        // KK_SCREENSHOT_RENDER_SUBTITLES=<format index> ticks Export subtitle with that format.
        if (qEnvironmentVariableIsSet("KK_SCREENSHOT_RENDER_RESOLUTION")) {
            if (auto* res = window.findChild<QComboBox*>(QStringLiteral("RenderResolution")))
                res->setCurrentIndex(
                    qEnvironmentVariableIntValue("KK_SCREENSHOT_RENDER_RESOLUTION"));
        }
        if (qEnvironmentVariableIsSet("KK_SCREENSHOT_RENDER_SUBTITLES")) {
            if (auto* box = window.findChild<QCheckBox*>(QStringLiteral("RenderSubtitleExport")))
                box->setChecked(true);
            if (auto* mode = window.findChild<QComboBox*>(QStringLiteral("RenderSubtitleMode")))
                mode->setCurrentIndex(
                    qEnvironmentVariableIntValue("KK_SCREENSHOT_RENDER_SUBTITLES"));
        }
        if (qEnvironmentVariableIsSet("KK_SCREENSHOT_RENDER_TAB")) {
            auto* settings = window.findChild<RenderSettingsPanel*>();
            if (auto* tabs = settings ? settings->findChild<QTabWidget*>() : nullptr)
                tabs->setCurrentIndex(qEnvironmentVariableIntValue("KK_SCREENSHOT_RENDER_TAB"));
        }
    } else if (base == QLatin1String("cut")) {
        // Cut page (spec 35): files in KK_SCREENSHOT_IMPORT are imported; an empty timeline gets
        // every file of the media pool appended
        // (Append, one undo step) and the playhead in its middle. "cut:tape" shows the source
        // tape of the bin, "cut:clip" the first clip in Source Clip mode, "cut:strip" the media
        // pool's strip view.
        window.setCurrentPage(QStringLiteral("cut"));
        CutPage* cut = window.cutPage();
        // KK_SCREENSHOT_IMPORT=a.mp4:b.mp4 imports media first (colon-separated).
        const QStringList importPaths = qEnvironmentVariable("KK_SCREENSHOT_IMPORT")
                                            .split(QLatin1Char(':'), Qt::SkipEmptyParts);
        if (!importPaths.isEmpty())
            ctx.project->importMedia(importPaths);
        QVector<SourceSelection> clips;
        for (const MediaItem& m : ctx.project->mediaPool()->items()) {
            if (m.kind == MediaItemKind::File && (m.info.hasVideo || m.info.hasAudio))
                clips.append(SourceSelection {m.id, 0, 0});
        }
        if (ctx.project->timeline()->data().duration() == 0 && !clips.isEmpty()) {
            cut->editor()->run(CutEdit::Append, clips);
            ctx.selection->clear();
        }
        ctx.project->timeline()->setPlayhead(ctx.project->timeline()->data().duration() / 2);
        // KK_SCREENSHOT_CUT_TRIM=start|end: Trim Start / End to Playhead (Shift+[ / Shift+]).
        if (const QString trim = qEnvironmentVariable("KK_SCREENSHOT_CUT_TRIM"); !trim.isEmpty()) {
            if (ctx.actions) {
                if (QAction* a = ctx.actions->action(trim == QLatin1String("end")
                            ? QStringLiteral("trim.trim_end")
                            : QStringLiteral("trim.trim_start")))
                    a->trigger();
            }
        }
        ctx.project->undoStack()->setClean(); // demo edits: closing must not ask
        if (section == QLatin1String("tape")) {
            cut->viewer()->setMode(CutViewer::Mode::SourceTape);
            if (clips.size() > 1)
                cut->viewer()->showTapeClip(clips[1].mediaId);
        } else if (section == QLatin1String("clip") && !clips.isEmpty()) {
            cut->viewer()->clipViewer()->setSourceMedia(clips.front().mediaId);
            cut->viewer()->setMode(CutViewer::Mode::SourceClip);
        } else if (section == QLatin1String("strip")) {
            cut->mediaPool()->setViewMode(MediaPoolPanel::ViewMode::Strip);
        }
    } else if (base == QLatin1String("audio")) {
        // Audio page (spec 37): demo mix, meters filled offline; "audio:eq" / "audio:dynamics"
        // open A1's editor window, composited into the grab.
        QString why;
        toolWindow = prepareAudioScreenshot(window, section, &why);
        if (!why.isEmpty()) {
            std::fprintf(stderr, "%s\n", qPrintable(why));
            return 2;
        }
    } else if (base == QLatin1String("color")) {
        // Color page (user guide): "color:<palette>" shows primaries | curves | qualifier |
        // windows | luts | blur | tracker | rgbmixer | agx | log | warper | hdr | sizing | keyframes | cameraraw, and "color:key" the Key tab beside it. KK_SCREENSHOT_COLOR_NODE=<n>
        // selects node n (its number in the node editor), KK_SCREENSHOT_COLOR_HIGHLIGHT=1
        // turns Highlight on, KK_SCREENSHOT_COLOR_PICK=1 arms the qualifier's Pick,
        // KK_SCREENSHOT_SCOPE=<waveform|parade|...> picks the scope, KK_SCREENSHOT_COLOR_SELECT
        // =<n,m> selects those clips of the clips strip (1-based) and grades the first,
        // KK_SCREENSHOT_COLOR_GRAB=1 grabs a still into the gallery,
        // KK_SCREENSHOT_COLOR_WINDOW=<circle|linear|polygon|curve|gradient> adds that window to the
        // node (a curve gets an uneven shape with handles), KK_SCREENSHOT_COLOR_SPLIT=<selected|
        // timeline>, KK_SCREENSHOT_COLOR_LIGHTBOX=1 and KK_SCREENSHOT_BLANKING=<aspect, e.g. 2.39>.
        // KK_SCREENSHOT_COLOR_GALLERY=<stills|powergrade|memories> fills the gallery (albums,
        // PowerGrade, memories A to C) and shows that list; set KK_POWERGRADE_FILE to a temp file.
        ColorPage* color = window.colorPage();
        if (!color || !window.setCurrentPage(QStringLiteral("color"))) {
            std::fprintf(stderr, "color: no Color page\n");
            return 2;
        }
        const QStringList palettes {QStringLiteral("primaries"), QStringLiteral("curves"),
            QStringLiteral("qualifier"), QStringLiteral("windows"), QStringLiteral("luts"),
            QStringLiteral("blur"), QStringLiteral("tracker"), QStringLiteral("rgbmixer"),
            QStringLiteral("agx"), QStringLiteral("log"), QStringLiteral("warper"),
            QStringLiteral("hdr"), QStringLiteral("sizing"), QStringLiteral("keyframes"),
            QStringLiteral("magicmask"), QStringLiteral("effects"), QStringLiteral("motioneffects"),
            QStringLiteral("colormatch"), QStringLiteral("cameraraw")};
        if (const int p = int(palettes.indexOf(section)); p >= 0)
            color->showPalette(ColorPage::Palette(p));
        if (section == QLatin1String("key")) {
            if (auto* tab = color->findChild<QAbstractButton*>(QStringLiteral("ColorRightTab_1")))
                tab->click();
        }
        const QString scope = qEnvironmentVariable("KK_SCREENSHOT_SCOPE");
        if (!scope.isEmpty())
            color->scopes()->setType(scopes::scopeTypeFromId(scope));
        QTimer::singleShot(0, color, [color, project = ctx.project] {
            ColorSession* session = color->session();
            const QStringList rows = qEnvironmentVariable("KK_SCREENSHOT_COLOR_SELECT")
                                         .split(QLatin1Char(','), Qt::SkipEmptyParts);
            QVector<quint64> clips;
            const QVector<quint64> strip = session->stripClips();
            for (const QString& r : rows) {
                const int row = r.toInt() - 1;
                if (row >= 0 && row < strip.size())
                    clips.append(strip[row]);
            }
            if (!clips.isEmpty()) {
                session->gradeClip(clips.front());
                session->setSelectedClips(clips);
            }
            // KK_SCREENSHOT_COLOR_EFFECT=<effect id[,id]>: those video effects on the node (the
            // Effects palette).
            for (const QString& fx : qEnvironmentVariable("KK_SCREENSHOT_COLOR_EFFECT")
                                         .split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                if (session->hasGrade())
                    session->addEffect(0, fx);
            }
            // KK_SCREENSHOT_COLOR_NODETYPES=<outside|keymixer|splitter|compound|alpha|all|
            // compound-open>: a demo graph of those node types in the node editor.
            if (const QString types = qEnvironmentVariable("KK_SCREENSHOT_COLOR_NODETYPES");
                !types.isEmpty() && session->hasGrade()) {
                ClipGrade g;
                const quint64 a = gradeops::initialize(g);
                const quint64 win = gradeops::addWindow(g, a, GradeWindowShape::Circle);
                g.window(win)->params.setBase(gradewindowkeys::Width, 0.5);
                g.node(a)->params.setBase(gradekeys::Saturation, 0.0);
                const quint64 o = gradeops::addOutsideNode(g, a);
                g.node(o)->params.setBase(gradekeys::Temperature, 0.4);
                if (types == QLatin1String("keymixer") || types == QLatin1String("all")) {
                    const quint64 km = gradeops::addKeyMixer(g, a);
                    gradeops::connectKey(g, o, km, 1, true);
                    const quint64 d = gradeops::addSerialNode(g, o);
                    gradeops::connectKey(g, km, d);
                    g.node(d)->params.setBase(gradekeys::Contrast, 1.3);
                    if (types == QLatin1String("all")) {
                        gradeops::addSplitterCombiner(g, d);
                        gradeops::addAlphaOutput(g, km);
                    }
                } else if (types == QLatin1String("splitter")) {
                    gradeops::addSplitterCombiner(g, o);
                } else if (types == QLatin1String("alpha")) {
                    gradeops::addAlphaOutput(g, a);
                } else if (types == QLatin1String("compound")
                    || types == QLatin1String("compound-open")) {
                    const quint64 c = gradeops::addSerialNode(g, o);
                    g.node(c)->params.setBase(gradekeys::Contrast, 1.3);
                    gradeops::groupIntoCompound(g, {a, o});
                }
                session->commit(g, QStringLiteral("Demo"));
                if (types == QLatin1String("compound-open")) {
                    for (const GradeNode& n : session->grade().nodes) {
                        if (n.type == GradeNodeType::Compound)
                            session->openCompound(n.id);
                    }
                }
            }
            const int node = qEnvironmentVariableIntValue("KK_SCREENSHOT_COLOR_NODE") - 1;
            if (node >= 0 && node < int(session->grade().nodes.size()))
                session->selectNode(session->grade().nodes[node].id);
            if (const QString shape = qEnvironmentVariable("KK_SCREENSHOT_COLOR_WINDOW");
                !shape.isEmpty()) {
                const GradeWindowShape kind = gradeWindowShapeFromString(shape);
                if (session->addWindow(kind) && kind == GradeWindowShape::Curve) {
                    GradeWindowShapePoints pts = session->window()->points;
                    pts[0].pos = QPointF(-0.05, -0.55);
                    pts[1].outHandle = QPointF(0.0, 0.35);
                    pts[1].inHandle = QPointF(0.0, -0.12);
                    pts[3].pos = QPointF(-0.45, 0.15);
                    session->setWindowShape(0, pts, QStringLiteral("Shape"));
                }
            }
            if (qEnvironmentVariableIntValue("KK_SCREENSHOT_COLOR_PICK") == 1)
                color->qualifier()->setPickMode(qualifierpick::Mode::Pick);
            if (qEnvironmentVariableIntValue("KK_SCREENSHOT_COLOR_HIGHLIGHT") == 1)
                color->setHighlight(true);
            // Split Screen (selected | timeline), Lightbox and Output Blanking (an aspect such
            // as 2.39) of the Color page viewer.
            const QString split = qEnvironmentVariable("KK_SCREENSHOT_COLOR_SPLIT");
            if (split == QLatin1String("selected"))
                color->setSplitMode(ColorSplitScreen::Mode::SelectedClips);
            else if (split == QLatin1String("timeline"))
                color->setSplitMode(ColorSplitScreen::Mode::Timeline);
            if (qEnvironmentVariableIntValue("KK_SCREENSHOT_COLOR_LIGHTBOX") == 1)
                color->setLightbox(true);
            if (const double aspect = qEnvironmentVariable("KK_SCREENSHOT_BLANKING").toDouble();
                aspect > 0.0)
                project->setOutputBlanking(project->activeTimelineUid(), aspect, QString());
        });
        // KK_SCREENSHOT_COLOR_GRAB=1: Grab Still once the picture is there (the gallery shot).
        if (qEnvironmentVariableIntValue("KK_SCREENSHOT_COLOR_GRAB") == 1) {
            // KK_SCREENSHOT_SAVE=1 (readme): then save, so the title shows no unsaved bullet.
            QTimer::singleShot(1500, color, [&ctx] {
                if (QAction* grab = ctx.actions->action(QStringLiteral("color.grab_still")))
                    grab->trigger();
                if (qEnvironmentVariableIntValue("KK_SCREENSHOT_SAVE") == 1) {
                    if (QAction* save = ctx.actions->action(QStringLiteral("file.save")))
                        save->trigger();
                }
            });
        }
        if (const QString gallery = qEnvironmentVariable("KK_SCREENSHOT_COLOR_GALLERY");
            !gallery.isEmpty()) {
            QTimer::singleShot(1500, color, [color, gallery] {
                ColorGallery* g = color->gallery();
                ColorSession* session = color->session();
                auto look = [session](double saturation, double contrast, const QString& name) {
                    ClipGrade grade;
                    const quint64 node = gradeops::initialize(grade);
                    grade.node(node)->params.setBase(gradekeys::Saturation, saturation);
                    grade.node(node)->params.setBase(gradekeys::Contrast, contrast);
                    session->commit(grade, name);
                };
                look(0.3, 1.0, QStringLiteral("Mono"));
                g->grabStill();
                look(1.5, 1.1, QStringLiteral("Vivid"));
                g->grabStill();
                look(1.0, 1.0, QStringLiteral("Plain"));
                g->grabStill();
                g->newAlbum(ColorGallery::Source::Project, QStringLiteral("Night"));
                look(0.7, 1.3, QStringLiteral("Dusk"));
                g->grabStill();
                g->newAlbum(ColorGallery::Source::PowerGrade, QStringLiteral("Film Looks"));
                for (const double sat : {0.5, 1.3, 1.8}) {
                    look(sat, 1.0 + sat / 10, QStringLiteral("PG"));
                    g->grabStill();
                }
                g->selectAlbum(ColorGallery::Source::PowerGrade, 1);
                look(1.2, 1.2, QStringLiteral("PowerGrade"));
                g->grabStill();
                for (int i = 0; i < 3; ++i) {
                    look(0.4 + 0.5 * i, 1.0 + 0.1 * i, QStringLiteral("Memory"));
                    session->saveMemory(i);
                }
                look(1.0, 1.0, QStringLiteral("Reset"));
                if (gallery == QLatin1String("memories")) {
                    g->selectAlbum(ColorGallery::Source::Memories);
                } else if (gallery == QLatin1String("powergrade")) {
                    g->selectAlbum(ColorGallery::Source::PowerGrade, 1);
                } else {
                    g->selectAlbum(ColorGallery::Source::Project, 1);
                }
            });
        }
        delayMs = std::max(delayMs, kCompositingSettleDelayMs);
    } else if (target == QLatin1String("import-dialog")) {
        return grabImportDialog(window, pngPath);
    } else if (base == QLatin1String("metadata-full")) {
        // "metadata-full[:<search>]": the Media page with the Metadata panel's full view of the
        // first file that exists (options menu > Show All Metadata), the search field filled.
        window.setCurrentPage(QStringLiteral("media"));
        MetadataPanel* metadata = window.mediaPage()->metadata();
        const MediaItem* item = nullptr;
        for (const MediaItem& m : ctx.project->mediaPool()->items()) {
            if (!item && m.kind == MediaItemKind::File && QFileInfo::exists(m.path))
                item = &m;
        }
        if (!metadata || !item) {
            std::fprintf(stderr, "metadata-full: needs a project with a media file\n");
            return 2;
        }
        metadata->setFullView(true);
        metadata->showMedia(item->id);
        if (!section.isEmpty())
            metadata->fullFilter()->setText(section);
        panel = metadata;
        delayMs = std::max(delayMs, kDialogSettleDelayMs);
    } else if (base == QLatin1String("input-lut")) {
        // "input-lut": every video file of the project gets a warm look as its input LUT (Media
        // Pool > 3D LUT), the media pool shows it in its thumbnails, and the 3D LUT submenu is
        // open over it. A demo edit: closing does not ask to save it.
        window.setCurrentPage(QStringLiteral("media"));
        const QString lutPath = QDir(QDir::tempPath()).filePath(QStringLiteral("kk_demo_warm.cube"));
        {
            QFile f(lutPath);
            if (f.open(QIODevice::WriteOnly)) {
                constexpr int n = 17;
                f.write("TITLE \"Warm demo\"\nLUT_3D_SIZE 17\n");
                for (int b = 0; b < n; ++b)
                    for (int g = 0; g < n; ++g)
                        for (int r = 0; r < n; ++r) {
                            const double R = double(r) / (n - 1), G = double(g) / (n - 1),
                                         B = double(b) / (n - 1);
                            // A strong sepia: the luma tinted warm, so the thumbnails visibly change.
                            const double y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
                            f.write(QByteArray::number(std::min(1.0, y * 1.15 + 0.04), 'f', 5) + ' '
                                + QByteArray::number(y * 0.95, 'f', 5) + ' '
                                + QByteArray::number(y * 0.7, 'f', 5) + '\n');
                        }
            }
        }
        QStringList ids;
        for (const MediaItem& m : ctx.project->mediaPool()->items()) {
            if (m.kind == MediaItemKind::File && m.info.hasVideo)
                ids.append(m.id);
        }
        if (ids.isEmpty()) {
            std::fprintf(stderr, "input-lut: needs a project with video files\n");
            return 2;
        }
        clipattributes::setInputLut(*ctx.project, ids, lutPath);
        ctx.project->undoStack()->setClean();
        panel = window.mediaPage()->findChild<MediaPoolPanel*>();
        delayMs = std::max(delayMs, kProjectManagerSettleDelayMs);
        lutMenu = std::make_unique<QMenu>(&window);
        inputlut::populate(lutMenu.get(), lutPath, &window, [](const QString&) {});
        openPopup = [&window, &popups, &popupAnchor, &lutMenu, &panel] {
            QWidget* pool = panel ? panel : static_cast<QWidget*>(&window);
            popupAnchor = QRect(window.mapFromGlobal(pool->mapToGlobal(QPoint(0, 0))), pool->size());
            lutMenu->popup(pool->mapToGlobal(QPoint(pool->width() / 3, 60)));
            popups = {lutMenu.get()};
        };
    } else if (base == QLatin1String("relink")) {
        // "relink[:<folder>]": the Relink dialog. The project's online files are pointed at
        // made-up names (a _v1 suffix, upper case, another extension) so that the preview shows
        // what the matching finds in the folder (default: the folder of the first file).
        std::vector<QString> ids;
        QString folder = section;
        for (const MediaItem& m : ctx.project->mediaPool()->items()) {
            if (m.kind == MediaItemKind::File && QFileInfo::exists(m.path)) {
                if (folder.isEmpty())
                    folder = QFileInfo(m.path).absolutePath();
                if (ids.size() < 7)
                    ids.push_back(m.id);
            }
        }
        if (ids.empty()) {
            std::fprintf(stderr, "relink: needs a project with media files\n");
            return 2;
        }
        ctx.project->beginEdit(QStringLiteral("Demo"));
        for (size_t i = 0; i < ids.size(); ++i) {
            const MediaItem* m = ctx.project->mediaPool()->item(ids[i]);
            const QFileInfo fi(m->path);
            const QString gone = QStringLiteral("/old-drive/footage/");
            QString name = fi.fileName();
            switch (i % 4) {
            case 0:
                name = fi.completeBaseName() + QStringLiteral("_v1.") + fi.suffix();
                break;
            case 1:
                name = fi.fileName().toUpper();
                break;
            case 2:
                name = fi.completeBaseName() + QStringLiteral(".mxf");
                break;
            default:
                name = fi.completeBaseName() + QStringLiteral("x.") + fi.suffix();
                break;
            }
            ctx.project->mediaPool()->relinkItem(ids[i], gone + name);
        }
        ctx.project->endEdit();
        ctx.project->undoStack()->setClean();
        auto d = std::make_unique<RelinkDialog>(*ctx.project->mediaPool(), QStringList(), folder, &window);
        d->findEdit()->setText(QStringLiteral("_v1$"));
        d->closestBox()->setChecked(true);
        d->resize(860, 440);
        dialog = std::move(d);
        delayMs = kDialogSettleDelayMs;
    } else if (!isPage) {
        std::fprintf(stderr,
            "unknown screenshot target '%s' (use media[:<item>], cut[:tape|clip|strip], edit, "
            "audio[:eq|dynamics], deliver, ripple-silence, ripple-silence-timeline, "
            "preferences[:section], voiceover, adr, sound-library, "
            "project-settings[:section], keyboard, inspector, keyframes[:curves|narrow], "
            "keyframes-window, masks[:inspector|viewer], subtitles[:inspector], "
            "multicam[:viewer|timeline], "
            "keyframes-panel[:dope|curves|absolute|float], "
            "mediapool, levels, stacked, clip-attributes[:audio|timecode], "
            "metadata-full[:<search>], input-lut, relink[:<folder>], "
            "effects[:<id>], fx:<id>[:inspector|viewer], change-speed, timeline, "
            "deliver:inout|queue, import-dialog, project-manager, new-project, menu-color-theme "
            "or "
            "menu-style, menu-playback-resolution, clip:<track>[:<tab>], "
            "menu:<category>[:<submenu>], normalize-audio)\n",
            qPrintable(target));
        return 2;
    }
    // KK_SCREENSHOT_COMBO=<object name>=<index>,... sets combo boxes of the dialog before the grab
    // (a combo's list is a popup the dialog grab cannot show: the choice shown is the picture).
    if (dialog && qEnvironmentVariableIsSet("KK_SCREENSHOT_COMBO")) {
        for (const QString& item : qEnvironmentVariable("KK_SCREENSHOT_COMBO").split(QLatin1Char(','))) {
            if (auto* combo = dialog->findChild<QComboBox*>(item.section(QLatin1Char('='), 0, 0)))
                combo->setCurrentIndex(item.section(QLatin1Char('='), 1).toInt());
        }
    }
    if (dialog)
        dialog->show();

    int exitCode = 1;
    QElapsedTimer waited;
    auto grab = [&] {
        if (openPopup) {
            openPopup();
            for (int i = 0; i < 10; ++i)
                QCoreApplication::processEvents();
        }
        // Viewer guides, safe areas and grid are working aids, never part of an output
        // picture (spec 41.12): hidden for the grab whatever the user's settings say.
        GuideOverlay::setSuppressed(true);
        // KK_SCREENSHOT_WINDOW=1: panel targets save the whole window (the panel's state stays).
        if (panel && qEnvironmentVariableIntValue("KK_SCREENSHOT_WINDOW") == 1)
            panel = nullptr;
        // KK_SCREENSHOT_GEOMETRY=<file.json>: where the widgets are in the picture (user guide
        // annotations; not written for menu shots, which are cropped).
        const QString geometryPath = qEnvironmentVariable("KK_SCREENSHOT_GEOMETRY");
        QWidget* root = dialog ? dialog.get() : panel ? panel : &window;
        if (!geometryPath.isEmpty() && menus.isEmpty()
            && !writeScreenshotGeometry(root, geometryPath, {}, &ctx.project->timeline()->data(),
                ctx.project->timeline()->playhead()))
            std::fprintf(stderr, "cannot write %s\n", qPrintable(geometryPath));
        if (!geometryPath.isEmpty() && !menus.isEmpty()
            && !writeMenuGeometry(window, menus, geometryPath))
            std::fprintf(stderr, "cannot write %s\n", qPrintable(geometryPath));
        const QPixmap pixmap = dialog ? dialog->grab()
            : titleMenu               ? grabWithMenuOver(window, titleMenu)
            : toolWindow              ? grabWithToolWindow(window, toolWindow)
            : panel                   ? panel->grab()
            : !popups.isEmpty()       ? grabWithPopups(window, popups, popupAnchor)
            : menus.isEmpty()         ? window.grab()
                                      : grabWithMenus(window, menus);
        if (pixmap.save(pngPath, "PNG")) {
            exitCode = 0;
        } else {
            std::fprintf(stderr, "cannot write %s\n", qPrintable(pngPath));
        }
        // exit(), not quit(): quit() first closes the window, which would ask to save a project
        // the shot changed (a grabbed still) and wait for an answer forever.
        QCoreApplication::exit(0);
    };
    QTimer poll;
    poll.setInterval(kFramePollMs);
    // KK_SCREENSHOT_PLAY_MS=n: play the first viewer with content for n ms before the grab
    // (headless check of playback, e.g. that KK_PLAYBACK_STATS lines appear in a bundle).
    const int playMs = qEnvironmentVariableIntValue("KK_SCREENSHOT_PLAY_MS");
    auto playThenGrab = [&] {
        PlaybackEngine* engine = nullptr;
        for (ViewerPanel* viewer : ViewerPanel::allViewers()) {
            if (viewer->isVisible() && viewer->engine() && viewer->engine()->duration() > 0) {
                engine = viewer->engine();
                break;
            }
        }
        if (playMs <= 0 || !engine) {
            if (playMs > 0)
                std::fprintf(stderr, "KK_SCREENSHOT_PLAY_MS: no viewer with content to play\n");
            QTimer::singleShot(kFramePollMs, &window, grab); // one more paint
            return;
        }
        engine->play();
        QTimer::singleShot(playMs, &window, [&, engine] {
            engine->stop();
            QTimer::singleShot(kFramePollMs, &window, grab);
        });
    };
    QObject::connect(&poll, &QTimer::timeout, &window, [&] {
        if (viewersSettled() || waited.elapsed() > kFrameTimeoutMs) {
            poll.stop();
            playThenGrab();
        }
    });
    // The Compositing page viewers render their nodes asynchronously (slow on software GL).
    if (base == QLatin1String("compositing")) {
        delayMs = std::max(delayMs, kCompositingSettleDelayMs);
        // KK_SCREENSHOT_NODE=<node name> (user guide): that node selected (Inspector, handles).
        const QString nodeName = qEnvironmentVariable("KK_SCREENSHOT_NODE");
        CompositingPage* comp = window.compositingPage();
        if (!nodeName.isEmpty() && comp) {
            QTimer::singleShot(0, comp, [comp, nodeName] {
                CompSession* session = comp->session();
                for (const CompNode& node : session->composition().nodes) {
                    if (node.name == nodeName)
                        session->setSelection({node.id}, {}, node.id);
                }
            });
        }
    }
    // KK_SCREENSHOT_MARKERS=N: the first N timeline markers are selected.
    if (const int count = qEnvironmentVariableIntValue("KK_SCREENSHOT_MARKERS"); count > 0) {
        QTimer::singleShot(0, ctx.selection, [&ctx, count] {
            ctx.selection->setMarkers(ctx.project->timeline()->data().markers.mid(0, count));
        });
    }
    // KK_SCREENSHOT_DELAY_MS: a longer settle time (thumbnails and posters are made in the
    // background; the user guide waits for them; slow machines, software GL).
    if (qEnvironmentVariableIsSet("KK_SCREENSHOT_DELAY_MS"))
        delayMs = std::max(delayMs, qEnvironmentVariableIntValue("KK_SCREENSHOT_DELAY_MS"));
    QTimer::singleShot(delayMs, &window, [&] {
        waited.start();
        poll.start();
    });
    QApplication::exec();
    return exitCode;
}

} // namespace kk
