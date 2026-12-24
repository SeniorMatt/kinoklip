// SPDX-License-Identifier: GPL-3.0-or-later
// Application entry point: graphics setup, application objects, command-line modes, main window.
#include "app/SupportReminder.h"
#include "ui/common/SmoothMotion.h"
#include "ui/common/ScrollCopyGuard.h"
#include <QScreen>
#include "app/AppInfo.h"
#include "core/StartupTrace.h"
#include "app/CliRunner.h"
#include "app/FirstPaint.h"
#include "app/IdleRest.h"
#include "app/CommandLine.h"
#include "app/GraphicsCheck.h"
#include "app/GpuCrashGuard.h"
#include "app/MainWindow.h"
#include "app/MenuReference.h"
#include "app/ProjectController.h"
#include "app/Screenshot.h"
#include "app/SettingsTransferDialog.h"
#include "app/Theme.h"
#include "app/WelcomeDialog.h"
#include "core/EditBehaviour.h"
#include "core/MemoryBudget.h"
#include "core/MemoryGuard.h"
#include "core/Translations.h"
#include "core/PowerBins.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/SessionLog.h"
#include "export/RenderCommand.h"
#include "media/HwAccel.h"
#include "magicmask/MagicMaskStore.h"
#include "aiframes/FrameService.h"
#include "matting/MatteService.h"
#include "removal/FillService.h"
#include "media/MediaCache.h"
#include "pack/ProjectPackage.h"
#include "plugins/AudioPluginRegistry.h"
#include "plugins/OfxRegistry.h"
#include "plugins/PluginRegistry.h"
#include "playback/PlaybackEngine.h"
#include "render/GlApi.h"
#include "render/RenderFrameCommand.h"
#include "ui/audio/VoiceOverController.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/UiFonts.h"
#include "ui/common/LiveResize.h"
#include "ui/common/MediaManagement.h"
#include "ui/common/Resources.h"
#include "ui/common/SettingsPages.h"
#include "ui/common/StandardActions.h"
#include "ui/dialogs/AiModelDialog.h"
#include "ui/dialogs/PluginsPage.h"
#include "ui/dialogs/PresetsPage.h"
#include "ui/inspector/InspectorPresets.h"
#include "ui/dialogs/PreferencesDialog.h"

#include <QApplication>
#include <QLibrary>
#include <QFileInfo>
#include <QDir>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QMessageBox>
#include <QProcess>
#include <QStandardPaths>
#include <QSettings>
#include "platform/WindowsStartup.h"
#include <QSslSocket>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QTimer>
#include <QWindow>

#include <cstdio>
#include <functional>
#include <memory>

#ifdef _WIN32
// Ask hybrid-GPU laptops (NVIDIA Optimus, AMD PowerXpress) to run Kinoklip on the discrete GPU.
// Some integrated-GPU OpenGL drivers crash on our pipeline (issue #95).
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace {

/// With KK_STARTUP_TRACE=1: an application that reports every event handler that takes 8 ms or
/// more while the program starts (receiver class, event type, milliseconds), nested ones included
/// (indented by depth). Finds what keeps the first frame waiting.
class TracedApplication final : public QApplication
{
public:
    using QApplication::QApplication;
    bool notify(QObject* receiver, QEvent* event) override
    {
        if (m_depth > 6 || !kk::startuptrace::enabled())
            return QApplication::notify(receiver, event);
        QElapsedTimer timer;
        timer.start();
        ++m_depth;
        const QEvent::Type type = event->type();
        const bool result = QApplication::notify(receiver, event);
        --m_depth;
        const double ms = double(timer.nsecsElapsed()) / 1e6;
        if (ms >= 8.0 && type != QEvent::Timer) {
            std::fprintf(stderr, "[slow] %*s%.1f ms  event %d on %s \"%s\"\n", m_depth * 2, "", ms,
                int(type), receiver ? receiver->metaObject()->className() : "-",
                receiver ? qPrintable(receiver->objectName()) : "");
        }
        return result;
    }

private:
    int m_depth = 0;
};

/// Must run before QApplication exists. The compositor and viewers render with OpenGL 3.3 core;
/// sharing contexts lets the render thread's textures be shown by the viewer widgets without
/// copies (and keeps QOpenGLWidgets in different windows/pages compatible).
void configureOpenGL()
{
    // Desktop OpenGL 3.3 core first; kk::render::chooseGlApi() (after QApplication exists)
    // switches the default to OpenGL ES 3.0 when the driver cannot make a 3.3 core context
    // (Raspberry Pi 5), or when KK_GL_API=gles asks for it.
    QSurfaceFormat format = kk::render::glFormat(kk::render::requestedGlApi());
    format.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    format.setSwapInterval(1); // vsync on X11 (no tearing); 0 on Wayland, see LiveResize.h
    QSurfaceFormat::setDefaultFormat(format);
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    // Issue 66: with OpenGL widgets in the window Qt composes the window from textures, and
    // on Wayland (fractional scale) the pixel-copying shortcuts for scrolling a list and
    // moving a child widget (the playhead line) left stale rows, icon trails and doubled
    // text. Both switch to plain repaints, which cannot leave anything behind.
    if (!qEnvironmentVariableIsSet("QT_NO_FAST_SCROLL"))
        qputenv("QT_NO_FAST_SCROLL", "1");
    if (!qEnvironmentVariableIsSet("QT_NO_FAST_MOVE"))
        qputenv("QT_NO_FAST_MOVE", "1");
    // Zero-copy hardware decoding (VAAPI -> EGL DMA-BUF) needs an EGL context. Wayland always
    // has one; on X11 Qt uses GLX unless asked: KINOKLIP_X11_EGL=1 asks for EGL (tester switch
    // for 4K hardware decoding on X11 sessions; the session log says whether it worked).
    if (qEnvironmentVariableIntValue("KINOKLIP_X11_EGL") > 0
        && !qEnvironmentVariableIsSet("QT_XCB_GL_INTEGRATION")) {
        qputenv("QT_XCB_GL_INTEGRATION", "xcb_egl");
    }
}

/// After QApplication: picks desktop OpenGL 3.3 core or OpenGL ES 3.0 for this session and
/// logs the choice. Platforms without OpenGL (offscreen, minimal) keep the default format;
/// their compositor and viewer fall back to the CPU as before.
void chooseOpenGLApi()
{
    static const QStringList kNoGl {QStringLiteral("offscreen"), QStringLiteral("minimal"),
        QStringLiteral("vnc"), QStringLiteral("linuxfb")};
    if (kNoGl.contains(QGuiApplication::platformName())
        || qEnvironmentVariableIntValue("KK_NO_OPENGL") != 0
        || qEnvironmentVariable("KINOKLIP_RENDER").compare(QLatin1String("cpu"), Qt::CaseInsensitive) == 0)
        return;
    kk::render::chooseGlApi();
}

/// Must run before QApplication exists: applies the "Interface scale" preference
/// (ui/scaleFactor = "auto" or a factor like "1.25", written by the Preferences dialog) through
/// QT_SCALE_FACTOR, unless the user already set that variable.
void applyUiScale()
{
    if (qEnvironmentVariableIsSet("QT_SCALE_FACTOR")) {
        return; // explicit environment wins
    }
    // QSettings needs the organisation/application names, which are static and may be set early.
    QCoreApplication::setOrganizationName(QLatin1String(kk::appinfo::id));
    QCoreApplication::setApplicationName(QLatin1String(kk::appinfo::name));
    const QString value
        = QSettings().value(QStringLiteral("ui/scaleFactor"), QStringLiteral("auto")).toString();
    bool ok = false;
    const double factor = value.toDouble(&ok);
    constexpr double kMinScale = 0.5;
    constexpr double kMaxScale = 4.0;
    if (ok && factor >= kMinScale && factor <= kMaxScale && factor != 1.0) {
        qputenv("QT_SCALE_FACTOR", QByteArray::number(factor));
    }
}

/// True if the arguments ask only for --help/--version (or an option error QCommandLineParser
/// reports and exits on): answered with a QCoreApplication, so it works without a display.
bool wantsTextOnly(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i) {
        const QByteArray arg(argv[i]);
        if (arg == "--") // positional arguments only from here on
            return false;
        if (arg == "-h" || arg == "--help" || arg == "--help-all" || arg == "-?" || arg == "-v"
            || arg == "--version" || arg == "--check-tls")
            return true;
    }
    return false;
}

/// True if --menu-reference was given. Checked before anything reads the settings: that mode
/// must run with default settings and leave the user's alone (docs/menu-reference.md has to
/// come out the same on every machine).
bool wantsMenuReference(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i) {
        const QByteArray arg(argv[i]);
        if (arg == "--")
            return false;
        if (arg == "--menu-reference" || arg.startsWith("--menu-reference="))
            return true;
    }
    return false;
}

/// True if --graphics-check was given: runs on the real platform (that is what is tested); with no
/// display at all it runs on Qt's offscreen platform and the report says that no card was tested.
bool wantsGraphicsCheck(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i) {
        const QByteArray arg(argv[i]);
        if (arg == "--")
            return false;
        if (arg == "--graphics-check")
            return true;
    }
    return false;
}

void setApplicationIdentity()
{
    QCoreApplication::setOrganizationName(QLatin1String(kk::appinfo::id));
    QCoreApplication::setApplicationName(QLatin1String(kk::appinfo::name));
    QCoreApplication::setApplicationVersion(kk::appinfo::displayVersion());
    QGuiApplication::setApplicationDisplayName(kk::appinfo::displayName()); // "Kinoklip Nightly"
}

/// plugin.render_preview and the compile check of plugin.validate need an OpenGL context, which
/// Qt's offscreen platform does not give.
bool commandNeedsOpenGl(const QStringList& arguments)
{
    if (arguments.value(0) != QLatin1String("plugin"))
        return false;
    const QString verb = arguments.value(1);
    return verb == QLatin1String("render_preview")
        || (verb == QLatin1String("validate") && !arguments.contains(QLatin1String("--static")));
}

/// Commands that draw frames (render, frame export / view): with a desktop session they run on the
/// session's platform so the compositor gets the real GPU, as the window's export does; Qt's
/// offscreen platform only offers Mesa's software rasteriser, about 2-4 times slower. Set
/// KK_CLI_OFFSCREEN=1 to force the offscreen platform.
bool commandDrawsFrames(const QStringList& arguments)
{
    const QString first = arguments.value(0);
    return first == QLatin1String("render")
        || (first == QLatin1String("frame")
            && (arguments.value(1) == QLatin1String("export")
                || arguments.value(1) == QLatin1String("view")));
}

/// True if a window system answers: the X server named by DISPLAY accepts a connection (with
/// this user's credentials), or the Wayland socket exists. A stale DISPLAY (ssh, cron, a
/// container) must not abort a command that can render offscreen. libxcb is opened at run time
/// so the program does not depend on it.
bool displayIsUsable()
{
#ifdef Q_OS_MACOS
    return true; // the window server of the session; there is no DISPLAY variable
#endif
    const QString wayland = qEnvironmentVariable("WAYLAND_DISPLAY");
    if (!wayland.isEmpty()) {
        const QString path = QDir::isAbsolutePath(wayland)
            ? wayland
            : qEnvironmentVariable("XDG_RUNTIME_DIR") + QLatin1Char('/') + wayland;
        if (QFileInfo::exists(path))
            return true;
    }
    const QByteArray display = qgetenv("DISPLAY");
    if (display.isEmpty())
        return false;
    QLibrary xcb(QStringLiteral("xcb"), 1);
    if (!xcb.load())
        return false;
    using Connect = void* (*)(const char*, int*);
    using HasError = int (*)(void*);
    using Disconnect = void (*)(void*);
    const auto connect = reinterpret_cast<Connect>(xcb.resolve("xcb_connect"));
    const auto hasError = reinterpret_cast<HasError>(xcb.resolve("xcb_connection_has_error"));
    const auto disconnect = reinterpret_cast<Disconnect>(xcb.resolve("xcb_disconnect"));
    if (!connect || !hasError || !disconnect)
        return false;
    void* connection = connect(display.constData(), nullptr);
    if (!connection)
        return false;
    const bool ok = hasError(connection) == 0;
    disconnect(connection);
    return ok;
}

/// Runs this command again under xvfb-run with the xcb platform (the way the GL tests do) when
/// the session has no display. Returns the exit code, or -1 when that is not possible.
int rerunUnderXvfb(const QStringList& arguments)
{
    if (!qEnvironmentVariableIsEmpty("KK_NO_XVFB"))
        return -1;
    const QString xvfb = QStandardPaths::findExecutable(QStringLiteral("xvfb-run"));
    if (xvfb.isEmpty())
        return -1;
    const QByteArray appImage = qgetenv("APPIMAGE");
    QStringList args {QStringLiteral("-a"), QStringLiteral("env"),
        QStringLiteral("QT_QPA_PLATFORM=xcb"), QStringLiteral("KK_NO_XVFB=1"),
        appImage.isEmpty() ? QCoreApplication::applicationFilePath()
                           : QString::fromLocal8Bit(appImage)};
    args += arguments;
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    child.start(xvfb, args);
    if (child.waitForStarted() && child.waitForFinished(-1)
        && child.exitStatus() == QProcess::NormalExit)
        return child.exitCode();
    return -1;
}

/// `kinoklip <command> ...` (app/CliRunner.h): runs one command of the command layer without a
/// window. A QGuiApplication on Qt's offscreen platform, so no display or desktop session is
/// needed (rendering uses an offscreen OpenGL context, as in the tests).
int runCommandLine(int argc, char** argv, const QStringList& arguments)
{
#ifdef Q_OS_MACOS
    const bool hasDisplay = true; // and Qt's offscreen platform has no OpenGL on a Mac
#else
    const bool hasDisplay = !qEnvironmentVariableIsEmpty("DISPLAY")
        || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
#endif
    const bool needsGl = commandNeedsOpenGl(arguments);
    bool gpuFrames = hasDisplay && commandDrawsFrames(arguments)
        && qEnvironmentVariableIsEmpty("KK_CLI_OFFSCREEN");
    if (gpuFrames && !displayIsUsable()) {
        std::fprintf(stderr, "kinoklip: no usable display, rendering on the offscreen platform\n");
        gpuFrames = false;
    }
    if (!gpuFrames && (!needsGl || !hasDisplay)) {
        qputenv("QT_QPA_PLATFORM", "offscreen"); // headless whatever the session says
        // Without a display the OpenGL commands start again under xvfb-run, where a context
        // exists (the answer, files and exit code are the same).
        if (needsGl) {
            QCoreApplication probe(argc, argv);
            const int code = rerunUnderXvfb(arguments);
            if (code >= 0)
                return code;
        }
    }
    kk::gpuguard::installBeforeApplication(); // issue #95: software renderer after a driver crash
    configureOpenGL();
    QGuiApplication app(argc, argv);
    setApplicationIdentity();
    kk::plugins::PluginRegistry::instance().load();
    kk::plugins::OfxRegistry::instance().load();
    kk::plugins::AudioPluginRegistry::instance().load();
    return kk::cli::run(arguments, stdout, stderr);
}

/// True if the first argument is a command-line command rather than a project to open.
bool wantsCommandLine(int argc, char** argv, QStringList* arguments)
{
    if (argc < 2 || argv[1][0] == '-')
        return false;
    kk::initResources(); // the command list reads the render presets
    for (int i = 1; i < argc; ++i)
        arguments->append(QString::fromLocal8Bit(argv[i]));
    return kk::cli::isCommand(*arguments);
}

} // namespace

int main(int argc, char** argv)
{
    kk::winstartup::attachParentConsole(); // Windows: a GUI program that still prints in a terminal
    kk::winstartup::useIniSettings(); // an ini file on Windows and macOS, as on Linux
    kk::winstartup::setLibheifPluginPath();
    // First of all: keep this session's messages for Help > Export Log File (in memory only;
    // stderr is unchanged because the previous handler still gets every message).
    kk::sessionlog::installMessageHandler();
    kk::startuptrace::mark("main entered");
    kk::membudget::tuneAllocator(); // before the first big allocation (core/MemoryBudget.h)
    QStringList commandArguments;
    if (wantsCommandLine(argc, argv, &commandArguments))
        return runCommandLine(argc, argv, commandArguments);
    if (wantsTextOnly(argc, argv)) {
        // No GUI: QApplication would abort without a display before we could parse.
        QCoreApplication app(argc, argv);
        setApplicationIdentity();
        kk::CommandLineOptions options;
        QString error;
        const bool parsed = kk::parseCommandLine(QCoreApplication::arguments(), options, &error);
        if (parsed && options.checkTls) {
            // Secure downloads (the AI model) need a TLS backend plugin and its library.
            const bool ok = QSslSocket::supportsSsl();
            std::printf("TLS: %s, backend %s, library %s\n", ok ? "ok" : "NOT AVAILABLE",
                qPrintable(QSslSocket::activeBackend()),
                qPrintable(QSslSocket::sslLibraryVersionString()));
            return ok ? 0 : 1;
        }
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 2;
    }
    // A private, empty settings and data folder for --menu-reference (removed on exit).
    std::unique_ptr<QTemporaryDir> isolatedSettings;
    if (wantsMenuReference(argc, argv)) {
        isolatedSettings = std::make_unique<QTemporaryDir>();
        qputenv("QT_QPA_PLATFORM", "offscreen");
        qputenv("XDG_CONFIG_HOME", isolatedSettings->path().toLocal8Bit());
        qputenv("XDG_DATA_HOME", isolatedSettings->path().toLocal8Bit());
        qputenv("XDG_CACHE_HOME", isolatedSettings->path().toLocal8Bit());
    }
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS) // those always have their window system
    if (wantsGraphicsCheck(argc, argv) && qEnvironmentVariableIsEmpty("DISPLAY")
        && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    applyUiScale();
    kk::gpuguard::installBeforeApplication(); // issue #95: software renderer after a driver crash
    configureOpenGL();
    kk::theme::initBeforeApplication(); // bundled Breeze icons; must precede QApplication
    std::unique_ptr<QApplication> appOwner = kk::startuptrace::enabled()
        ? std::make_unique<TracedApplication>(argc, argv)
        : std::make_unique<QApplication>(argc, argv);
    QApplication& app = *appOwner;
    kk::startuptrace::mark("QApplication created");
    {
        // Issue 66: no pixel copies when scrolling on Wayland or with fractional scaling.
        QList<double> ratios;
        for (const QScreen* screen : QGuiApplication::screens())
            ratios.append(screen->devicePixelRatio());
        kk::scrollcopy::apply(QGuiApplication::platformName(), ratios);
        kk::scrollcopy::installFlushFilter(&app);
    }
    chooseOpenGLApi(); // needs a platform: after QApplication, before any viewer or compositor
    kk::liveresize::adjustSwapInterval(); // needs the platform name: after QApplication
    setApplicationIdentity();
    // Matches packaging/linux/org.kinoklip.Kinoklip.desktop: Wayland app_id / X11 WM_CLASS,
    // so the compositor shows the right icon and groups windows with the desktop entry.
    QGuiApplication::setDesktopFileName(QLatin1String(kk::appinfo::desktopId));
    kk::initResources();
    if (wantsGraphicsCheck(argc, argv)) {
        // Before the plugin scans and the settings migration: nothing but the card is tested.
        kk::CommandLineOptions check;
        QString checkError;
        if (!kk::parseCommandLine(QCoreApplication::arguments(), check, &checkError)) {
            std::fprintf(stderr, "%s\n", qPrintable(checkError));
            return 2;
        }
        return kk::graphicscheck::runCommandLine(check.graphicsCheckFile);
    }
    kk::EditBehaviour::migrateSettings();
    kk::startuptrace::mark("settings migrated");
    kk::CommandLineOptions options;
    QString error;
    if (!kk::parseCommandLine(QCoreApplication::arguments(), options, &error)) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 2;
    }
    // Before any widget exists: --lang, KK_LANG, the Preferences choice, the desktop language.
    kk::i18n::install(options.language);
    kk::startuptrace::mark("i18n installed");
    // Scripts and presets, OpenFX, LV2 and CLAP bundles (the OpenFX / audio caches are read now,
    // new or changed bundles are probed in the background and the effects library updates when
    // they are done). Before any project loads. The windows load them after their first paint
    // (the libraries and menus follow the registries' changed signals); the commands that
    // render or draw need them at once.
    const auto loadPlugins = [] {
        kk::plugins::PluginRegistry::instance().load();
        kk::startuptrace::mark("plugin registry (scripts, presets) loaded");
        kk::plugins::OfxRegistry::instance().loadAsync();
        kk::plugins::AudioPluginRegistry::instance().loadAsync();
        kk::startuptrace::mark("plugin registries loaded");
    };
    if (!options.isInteractive())
        loadPlugins();
    if (options.isRender())
        return kk::runRender(options.renderProject, options.renderOutput, options.renderPreset);
    if (options.isRenderFrame())
        return kk::runRenderFrame(
            options.renderFrameProject, options.renderFrameIndex, options.renderFramePath);

    kk::uifonts::setSessionOverride(options.interfaceFont);
    kk::theme::setSessionOverrides(options.style, options.colorScheme);
    kk::theme::apply(app);
    kk::smoothmotion::install(app);
    kk::startuptrace::mark("theme applied");

    // Application-wide objects, handed to every widget through AppContext (no singletons).
    kk::Project project;
    kk::SelectionModel selection;
    kk::ActionRegistry actions;
    actions.loadDefaultKeymap();
    kk::registerStandardActions(actions);
    kk::theme::registerActions(actions); // Workspace > Color Theme / Style entries
    kk::SettingsPageRegistry settingsPages;
    kk::registerStandardSettingsPages(settingsPages, &actions);
    kk::theme::registerSettingsPage(settingsPages, actions);
    kk::registerSettingsTransferPage(settingsPages); // Preferences > Import and Export
    kk::registerAiModelsPage(settingsPages); // Preferences > AI Models (Background Removal)
    kk::startuptrace::mark("actions + settings pages registered");
    kk::registerPluginsPage(settingsPages); // Preferences > Plugins
    kk::registerPresetsPage(settingsPages); // Preferences > Presets (Inspector presets)
    // The Presets page counts and updates the clips of the open project that use a preset.
    kk::inspectorpresets::setClipHooks(
        {[&project](const QString& id) {
             return int(kk::inspectorpresets::clipsUsing(project.timeline()->data(), id).size());
         },
            [&project](const kk::inspectorpresets::Preset& preset) {
                project.beginEdit(QCoreApplication::translate("main", "Update Preset Clips"));
                const int n
                    = kk::inspectorpresets::updateClipsUsing(preset, project.timeline()->mutableData());
                if (n > 0) {
                    project.endEdit();
                    project.timeline()->notifyChanged();
                } else {
                    project.cancelEdit();
                }
                return n;
            }});
    // Program playback: owns the compositor (render thread + GL context) shared by every
    // viewer, follows the project's timeline and media pool.
    kk::startuptrace::mark("settings pages done");
    kk::applyStartupPreferences(); // before the compositor exists (GPU processing mode)
    kk::startuptrace::mark("startup preferences applied");
    kk::PlaybackEngine playback;
    kk::startuptrace::mark("playback engine constructed");
    playback.setBehaviour(kk::PlaybackBehaviour::fromSettings());
    playback.setMediaPool(project.mediaPool());
    playback.setTimeline(project.timeline());
    QObject::connect(
        &project, &kk::Project::editCommitted, &playback, &kk::PlaybackEngine::noteEditCommitted);

    // A Background Removal matte finished in the background: draw the paused frame again
    // (at most every 250 ms).
    auto* matteRedraw = new QTimer(&playback);
    matteRedraw->setSingleShot(true);
    matteRedraw->setInterval(250);
    QObject::connect(matteRedraw, &QTimer::timeout, &playback, &kk::PlaybackEngine::redrawStill);
    QObject::connect(&kk::matting::MatteService::instance(), &kk::matting::MatteService::matteComputed,
        matteRedraw, [matteRedraw] {
            if (!matteRedraw->isActive())
                matteRedraw->start();
        });
    // The same for a Speed Warp or Super Scale picture (spec 383).
    QObject::connect(&kk::aiframes::FrameService::instance(),
        &kk::aiframes::FrameService::frameComputed, matteRedraw, [matteRedraw] {
            if (!matteRedraw->isActive())
                matteRedraw->start();
        });
    // Magic Mask pictures of an earlier session are needed before the Color page is first shown
    // (Object Removal, export); a finished AI fill is drawn at once.
    if (kk::magicmask::MagicMaskStore::instance().root().isEmpty())
        kk::magicmask::MagicMaskStore::instance().setRoot(
            QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/MagicMask"));
    QObject::connect(&kk::removal::FillService::instance(), &kk::removal::FillService::changed,
        matteRedraw, [matteRedraw] {
            if (!kk::removal::FillService::instance().isRunning())
                matteRedraw->start();
        });

    // Thumbnails / waveforms give way to playback (spec: thumbnails during playback).
    QObject::connect(&playback, &kk::PlaybackEngine::rateChanged, &playback,
        [](double rate) { kk::media::MediaCache::instance().setPlaybackActive(rate != 0.0); });

    kk::AppContext ctx;
    ctx.project = &project;
    ctx.selection = &selection;
    ctx.actions = &actions;
    ctx.settingsPages = &settingsPages;
    ctx.playback = &playback;
    // Power bins: shared by every project (AppData; KK_POWER_BINS overrides the file, used for
    // documentation screenshots and tests).
    kk::PowerBins powerBins(qEnvironmentVariable("KK_POWER_BINS"));
    ctx.powerBins = &powerBins;
    // Proxy / optimized media and render cache (sets ctx.media; before any panel exists).
    kk::startuptrace::mark("power bins done");
    kk::MediaManagement mediaManagement(ctx);
    kk::startuptrace::mark("media management done");
    // Voice-over recording (arm buttons, Record, input level); sets ctx.voiceOver.
    kk::VoiceOverController voiceOver(ctx);
    kk::startuptrace::mark("app context ready (playback engine, media management)");

    // ---- Non-interactive modes ----
    if (options.isMenuReference()) {
        kk::MainWindowOptions windowOptions;
        windowOptions.restoreLayout = false;
        windowOptions.saveLayout = false;
        windowOptions.autosave = false;
        kk::MainWindow window(ctx, windowOptions);
        if (!kk::menureference::writeFile(window, options.menuReferenceFile, &error)) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 1;
        }
        return 0;
    }
    if (options.isScreenshot()) {
        kk::MainWindowOptions windowOptions;
        windowOptions.restoreLayout = false; // deterministic default layout
        windowOptions.saveLayout = false;
        windowOptions.autosave = false;
        kk::MainWindow window(ctx, windowOptions);
        // A single-file project opens through the controller (it holds the container).
        if (!options.projectFile.isEmpty() && kk::pack::isContainerFile(options.projectFile)) {
            if (!window.projectController()->openFile(options.projectFile, false))
                return 1;
        } else if (!options.projectFile.isEmpty() && !project.load(options.projectFile, &error)) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 1;
        }
        // Optional playhead for documentation screenshots (the viewer shows that frame).
        if (qEnvironmentVariableIsSet("KK_SCREENSHOT_FRAME")) {
            project.timeline()->setPlayhead(qEnvironmentVariableIntValue("KK_SCREENSHOT_FRAME"));
        }
        return kk::runScreenshot(window, options.screenshotPage, options.screenshotPath);
    }

    // ---- Interactive ----
    kk::MainWindowOptions windowOptions;
    windowOptions.restoreLayout = !options.resetLayout;
    windowOptions.lazyPages = qEnvironmentVariableIntValue("KK_EAGER_PAGES") == 0; // KK_EAGER_PAGES=1: measurements // Edit now, the other pages one per event-loop turn after the window shows
    kk::startuptrace::mark("constructing main window");
    kk::MainWindow window(ctx, windowOptions);
    kk::startuptrace::mark("main window constructed");
    // The hardware decoder device (the window applied the stored preference): opened in the
    // background now, so the first frame after an import does not wait 200 - 300 ms for it.
    kk::media::warmUpHwDecoding();
    kk::IdleRest idleRest; // closes it while another program is used
    window.showRestored();
    kk::startuptrace::mark("window shown (show() returned)");
    QTimer::singleShot(0, &window, [] { kk::startuptrace::mark("event loop idle (first iteration)"); });
    QTimer::singleShot(0, &window, [&window] { kk::gpuguard::noticeAfterApplication(&window); });
    // The project given on the command line (openFile() first offers its autosave if a crash
    // left one), otherwise crash recovery of any project. Without either, the Project Manager (or,
    // by preference, the last project). Offscreen runs (CI, scripted checks) never get the Project
    // Manager: nobody could close it.
    // Everything that is not the first frame waits until the window has painted once: the other
    // pages, the project (the last one, a recovery offer, the Project Manager) and the welcome
    // window. A project that opens or a dialog that appears first would keep the window blank.
    kk::runAfterFirstPaint(&window, [&window, &options, loadPlugins] {
        loadPlugins();
        window.buildRemainingPagesSoon();
        kk::ProjectController* projects = window.projectController();
        // First start (or the first after an update that adds questions): the welcome window opens
        // over the editor; the Project Manager waits until it is closed.
        kk::WelcomeDialog* welcome = nullptr;
        if (kk::WelcomeDialog::wantedAtStartup(options.noWelcome, QGuiApplication::platformName()))
            welcome = window.showWelcome();
        // The 5th, 10th, 25th and 50th start: a small request for support (never over the
        // welcome window or in offscreen runs; "Never Remind Me Again" ends it).
        if (!welcome && QGuiApplication::platformName() != QLatin1String("offscreen"))
            kk::support::maybeShow(&window);
        if (!options.projectFile.isEmpty()) {
            projects->openFile(options.projectFile, false); // offers that project's autosave
        } else if (projects->offerRecovery()) {
            // restored: that project is open
        } else if (kk::prefs::startupAction() == kk::prefs::StartupAction::NewProject) {
            // the window already holds a fresh untitled project
        } else if (kk::prefs::startupAction() == kk::prefs::StartupAction::LastProject) {
            projects->openLastProject();
        } else if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
            if (welcome) {
                QObject::connect(welcome, &QDialog::finished, projects,
                    [projects] { projects->showProjectManager(); });
            } else {
                projects->showProjectManager();
            }
        }
    });
    // A render that started and never finished: the kernel most likely killed the program.
    if (const QString killed = kk::memguard::takeInterruptedRender(); !killed.isEmpty()) {
        qWarning().noquote() << "the last render was interrupted:" << killed;
        if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
            QMessageBox::warning(&window, QObject::tr("Render Interrupted"),
                QObject::tr("The last render did not finish: %1\n\nThe program was probably "
                            "closed by the system because the computer ran out of memory. Close "
                            "other programs, or render in smaller parts, and try again.")
                    .arg(killed));
        }
    }
    return QApplication::exec();
}
