// SPDX-License-Identifier: GPL-3.0-or-later
// Screenshots of Mask, Crop and Transform as ordered effects (GitHub issue 48, spec section 243)
// in the real main window, in the Resolve look, Breeze Dark and Breeze Light: the effect stack
// with a Mask between two effects, the viewer handles of the Mask effect and of the Transform
// effect, and the right-click "Move to Effects" menu of the Transform section. Checks that each
// state appears; with KK_SCREENSHOT_DIR set each one is saved as a PNG for review.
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
const TrackRef kV2 {TrackType::Video, 1};

struct App
{
    Project project;
    SelectionModel selection;
    ActionRegistry actions;
    std::unique_ptr<PlaybackEngine> playback;
    AppContext ctx;
    std::unique_ptr<MainWindow> window;
    quint64 clip = 0;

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
        window->resize(1600, 1250);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    }
    EditPage* page() const { return window->editPage(); }
    void settle(int ms = 500) { QTest::qWait(ms); }

    /// V1: a dark backdrop; V2: an orange solid with Transform, Mask (ellipse) and Gaussian
    /// Blur in this order: the Mask sits between two effects.
    void build()
    {
        project.timeline()->mutableData()
            = makeDefaultTimeline(QStringLiteral("t"), Rational {25, 1}, 1280, 720, 2, 2);
        project.beginEdit(QStringLiteral("Clips"));
        TimelineData& d = project.timeline()->mutableData();
        ClipData back;
        back.kind = ClipKind::Solid;
        back.solidColor = QColor(38, 52, 80);
        back.name = QStringLiteral("Backdrop");
        back.start = 0;
        back.duration = 100;
        editops::overwriteClip(d, kV1, back);
        ClipData front = back;
        front.solidColor = QColor(240, 140, 30);
        front.name = QStringLiteral("Orange");
        clip = editops::overwriteClip(d, kV2, front);
        ClipData* c = editops::clipById(d, clip);
        const EffectRegistry& registry = EffectRegistry::instance();
        EffectInstance transform
            = effectactions::newClipEffect(project, *c, QLatin1String(fxid::Transform), d.allocateId());
        transform.params.setBase(fxkeys::OffsetX, 120);
        transform.params.setBase(fxkeys::Scale, 80);
        EffectInstance mask
            = effectactions::newClipEffect(project, *c, QLatin1String(fxid::Mask), d.allocateId());
        mask.mask = makeMask(MaskShape::Ellipse, mask.id, QSizeF(560, 420));
        mask.mask->params.setBase(maskkeys::FeatherOut, 30);
        mask.mask->params.setBase(maskkeys::PosX, 90);
        EffectInstance blur = registry.createEffect(QStringLiteral("gaussian_blur"), d.allocateId());
        blur.params.setBase(QStringLiteral("radius"), 6);
        c->effects = {transform, mask, blur};
        // The fixed sections hold something too, for the Move to Effects menu.
        c->transform.setBase(keys::PosY, 30);
        c->transform.setBase(keys::CropL, 80);
        project.endEdit();
        selection.selectClip(clip);
        project.timeline()->setPlayhead(10);
        settle(800);
    }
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

struct Look
{
    const char* name;
    bool resolve;
    const char* scheme;
};

} // namespace

class TestEffectStackShots : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_effectstackshots"));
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
            theme::setStyle(QStyleFactory::keys().contains(QStringLiteral("Breeze"), Qt::CaseInsensitive)
                    ? QStringLiteral("Breeze")
                    : QStringLiteral("Fusion"));
            theme::setColorScheme(scheme);
        }
        theme::apply(*qApp);
        App app;
        app.build();
        app.page()->setPanelVisible(PanelId::Inspector, true);
        app.settle(500);
        InspectorPanel* inspector = app.page()->inspector();
        QVERIFY(inspector);

        // 1. The effect stack: Transform, Mask, Gaussian Blur; the Mask's shape is edited in the
        // viewer (its handles show).
        inspector->inspect(app.clip, InspectorPanel::EffectsTab);
        const quint64 maskFx = app.project.timeline()->data().videoTracks[1].clips[0].effects[1].id;
        app.selection.setActiveMask(maskFx);
        // Fold the neighbours so all three headers show with the Mask's rows open between them.
        for (ParamGroupBox* g : inspector->groups()) {
            if (g->title() == QStringLiteral("Transform") || g->title() == QStringLiteral("Gaussian Blur"))
                g->setCollapsed(true);
        }
        app.settle(900);
        QVERIFY(app.page()->timelineViewer()->maskOverlay()->isEditing());
        shot(app.window.get(), QStringLiteral("effect-stack-%1").arg(name));

        // 2. Handles of the Transform effect.
        const quint64 transformFx = app.project.timeline()->data().videoTracks[1].clips[0].effects[0].id;
        app.selection.setActiveEffect(transformFx);
        app.settle(900);
        QVERIFY(app.page()->timelineViewer()->effectOverlay()->isEditing());
        shot(app.window.get(), QStringLiteral("viewer-handles-%1").arg(name));

        // 3. The right-click menu of the Transform section on the Video tab.
        inspector->inspect(app.clip, InspectorPanel::VideoTab);
        app.settle(700);
        ParamGroupBox* section = nullptr;
        for (ParamGroupBox* g : inspector->groups()) {
            if (g->title() == QStringLiteral("Transform") && !g->headerMenuActions().isEmpty())
                section = g;
        }
        QVERIFY(section);
        QMenu menu;
        menu.addActions(section->headerMenuActions());
        QVERIFY(!menu.actions().isEmpty());
        QAction* entry = menu.actions().first();
        for (QAction* a : menu.actions()) {
            if (a->objectName() == QLatin1String("move-to-effects"))
                entry = a;
        }
        QCOMPARE(entry->text(), QStringLiteral("Move to Effects"));
        QVERIFY(entry->isEnabled());
        // The menu opens under the section's header.
        menu.popup(section->mapToGlobal(QPoint(60, 24)));
        app.settle(300);
        QVERIFY(menu.isVisible());
        const QString dir = qEnvironmentVariable("KK_SCREENSHOT_DIR");
        if (!dir.isEmpty()) {
            QPixmap composed = app.window->grab();
            QPainter p(&composed);
            p.drawPixmap(app.window->mapFromGlobal(menu.pos()), menu.grab());
            p.end();
            QDir().mkpath(dir);
            composed.save(QDir(dir).filePath(QStringLiteral("move-to-effects-menu-%1.png").arg(name)));
        }
        menu.close();
    }
};

QTEST_MAIN(TestEffectStackShots)
#include "test_effectstackshots.moc"
