// SPDX-License-Identifier: GPL-3.0-or-later
// Screenshots of the Shader FX set (GitHub issue 51, spec section 271) in the real main window,
// in the Resolve look, Breeze Dark and Breeze Light: the Effects library filtered to the flares,
// the Inspector of a clip with Anamorphic Flare, Lens Water Drops and Lens Reflections, and the
// Inspector of a Noise Texture generator. Checks that the entries and rows exist; with
// KK_SCREENSHOT_DIR set each one is saved as a PNG for review.
#include "app/MainWindow.h"
#include "app/Theme.h"
#include "app/pages/EditPage.h"
#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/Mask.h"
#include "core/ParamKeys.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Page.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"
#include "ui/effects/EffectActions.h"
#include "ui/effects/EffectsLibraryPanel.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/viewer/EffectOverlay.h"
#include "ui/viewer/MaskOverlay.h"
#include "ui/viewer/ViewerPanel.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QTest>

using namespace kk;

namespace {

const TrackRef kV1 {TrackType::Video, 0};

struct App
{
    Project project;
    SelectionModel selection;
    ActionRegistry actions;
    std::unique_ptr<PlaybackEngine> playback;
    AppContext ctx;
    std::unique_ptr<MainWindow> window;

    App()
    {
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        PlaybackEngine::Options options;
        options.noAudio = true;
        playback = std::make_unique<PlaybackEngine>(std::move(options));
        playback->setMediaPool(project.mediaPool());
        playback->setTimeline(project.timeline());
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        ctx.playback = playback.get();
        MainWindowOptions wo;
        wo.autosave = false;
        wo.restoreLayout = false;
        wo.saveLayout = false;
        window = std::make_unique<MainWindow>(ctx, wo);
        window->resize(1600, 1000);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    }
    EditPage* page() const { return window->editPage(); }
    void settle(int ms = 500) { QTest::qWait(ms); }
};

void shot(QWidget* widget, const QString& name)
{
    const QString dir = qEnvironmentVariable("KK_SCREENSHOT_DIR");
    if (dir.isEmpty())
        return;
    QDir().mkpath(dir);
    QCoreApplication::processEvents();
    widget->grab().save(QDir(dir).filePath(name + QStringLiteral(".png")));
}

} // namespace

class TestShaderFxShots : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_shaderfxshots"));
        QSettings().clear();
        initResources();
    }

    void threeLooks_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("resolve");
        QTest::addColumn<QString>("scheme");
        QTest::newRow("resolve") << "resolve" << true << "";
        QTest::newRow("breeze-dark") << "breeze-dark" << false << "BreezeDark";
        QTest::newRow("breeze-light") << "breeze-light" << false << "BreezeLight";
    }

    void threeLooks()
    {
        QFETCH(QString, name);
        QFETCH(bool, resolve);
        QFETCH(QString, scheme);
        theme::setResolveLook(resolve);
        if (!resolve) {
            theme::setStyle(
                QStyleFactory::keys().contains(QStringLiteral("Breeze"), Qt::CaseInsensitive)
                    ? QStringLiteral("Breeze")
                    : QStringLiteral("Fusion"));
            theme::setColorScheme(scheme);
        }
        theme::apply(*qApp);
        App app;
        app.project.timeline()->mutableData()
            = makeDefaultTimeline(QStringLiteral("t"), Rational {25, 1}, 1280, 720, 2, 2);
        app.page()->setPanelVisible(PanelId::Inspector, true);
        app.page()->setPanelVisible(PanelId::Effects, true);

        // 1. The Effects library, filtered to the flares: an effect, a transition, and the
        // other new entries by their own words.
        EffectsLibraryPanel* library = app.page()->effectsLibrary();
        QVERIFY(library);
        library->setFilterText(QStringLiteral("flare"));
        app.settle(400);
        const QStringList flares = library->visibleDescriptorIds();
        QVERIFY(flares.contains(QStringLiteral("anamorphic_flare")));
        QVERIFY(flares.contains(QStringLiteral("lens_flare_wipe")));
        shot(app.window.get(), QStringLiteral("library-flare-%1").arg(name));
        for (const char* word : {"water", "noise texture", "leak", "ripple", "glitch"}) {
            library->setFilterText(QString::fromLatin1(word));
            QVERIFY2(!library->visibleDescriptorIds().isEmpty(), word);
        }
        library->setFilterText(QStringLiteral("noise"));
        QVERIFY(library->visibleDescriptorIds().contains(QStringLiteral("noise_texture")));
        shot(app.window.get(), QStringLiteral("library-noise-%1").arg(name));
        library->setFilterText({});

        // 2. A clip with the three light and lens effects: the Inspector shows their rows.
        app.project.beginEdit(QStringLiteral("Clips"));
        TimelineData& d = app.project.timeline()->mutableData();
        ClipData back;
        back.kind = ClipKind::Solid;
        back.solidColor = QColor(30, 40, 70);
        back.name = QStringLiteral("Street");
        back.start = 0;
        back.duration = 100;
        const quint64 clip = editops::overwriteClip(d, kV1, back);
        ClipData* c = editops::clipById(d, clip);
        const EffectRegistry& registry = EffectRegistry::instance();
        c->effects = {registry.createEffect(QLatin1String(fxid::AnamorphicFlare), d.allocateId()),
            registry.createEffect(QLatin1String(fxid::LensWaterDrops), d.allocateId()),
            registry.createEffect(QLatin1String(fxid::LensReflections), d.allocateId())};
        app.project.endEdit();
        app.selection.selectClip(clip);
        app.project.timeline()->setPlayhead(10);
        app.settle(600);
        InspectorPanel* inspector = app.page()->inspector();
        QVERIFY(inspector);
        inspector->inspect(clip, InspectorPanel::EffectsTab);
        app.settle(700);
        QStringList titles;
        for (ParamGroupBox* g : inspector->groups())
            titles.append(g->title());
        QVERIFY2(titles.contains(QStringLiteral("Anamorphic Flare")), qPrintable(titles.join(',')));
        QVERIFY(titles.contains(QStringLiteral("Lens Water Drops")));
        // Fold the first and the last so the Water Drops rows have the room.
        for (ParamGroupBox* g : inspector->groups()) {
            if (g->title() == QStringLiteral("Lens Reflections"))
                g->setCollapsed(true);
        }
        app.settle(600);
        shot(app.window.get(), QStringLiteral("inspector-effects-%1").arg(name));

        // 3. A Noise Texture generator clip.
        const quint64 noise
            = effectactions::addGeneratorClip(app.project, QStringLiteral("noise_texture"), 0, 100);
        QVERIFY(noise);
        app.selection.selectClip(noise);
        app.settle(600);
        inspector->inspect(noise, InspectorPanel::VideoTab);
        app.settle(700);
        shot(app.window.get(), QStringLiteral("inspector-noise-texture-%1").arg(name));
    }
};

QTEST_MAIN(TestShaderFxShots)
#include "test_shaderfxshots.moc"
