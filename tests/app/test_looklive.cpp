// SPDX-License-Identifier: GPL-3.0-or-later
// The Resolve look switches live: style, colour scheme, icons and the page layouts change at once
// while the project, the current page and the playhead stay, the user's own style and scheme come
// back when it is turned off, and repeated switching does not leak widgets or memory.
#include "app/MainWindow.h"
#include "app/PageBar.h"
#include "app/Theme.h"
#include "app/pages/ColorPage.h"
#include "app/pages/EditPage.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/SettingsPages.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/timeline/TimelineWidget.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFile>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include <cmath>
#include <memory>

using namespace kk;

#ifndef LEAK_PAGE
#define LEAK_PAGE "color"
#endif

namespace {

/// Resident memory in KiB (Linux), 0 elsewhere.
qint64 residentKiB()
{
    QFile f(QStringLiteral("/proc/self/statm"));
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    const QList<QByteArray> fields = f.readAll().split(' ');
    return fields.size() > 1 ? fields[1].toLongLong() * 4 : 0;
}

struct Fixture
{
    Project project;
    SelectionModel selection;
    ActionRegistry actions;
    AppContext ctx;
    std::unique_ptr<MainWindow> window;

    Fixture()
    {
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        theme::registerActions(actions);
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        MainWindowOptions options;
        options.autosave = false;
        options.restoreLayout = false;
        options.saveLayout = false;
        window = std::make_unique<MainWindow>(ctx, options);
        window->show();
    }
};

} // namespace

class TestLookLive : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_looklive"));
        QSettings().clear();
        initResources();
        theme::setResolveLook(false);
        theme::setStyle(QStringLiteral("Fusion"));
        theme::setColorScheme(QStringLiteral("BreezeLight"));
        theme::apply(*qApp);
    }

    void switching_applies_at_once_and_keeps_the_work()
    {
        Fixture f;
        MainWindow& window = *f.window;
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QCOMPARE(theme::currentStyle(), QStringLiteral("Fusion"));
        QVERIFY(!style::resolveLook());
        QVERIFY(!style::kinoklipActive());
        QVERIFY(window.findChild<PageBar*>()->height() != style::kPageBarHeight);

        f.project.setName(QStringLiteral("Live look"));
        f.project.timeline()->setPlayhead(123);
        QVERIFY(window.setCurrentPage(QStringLiteral("color")));
        ColorPage* offColor = window.colorPage();

        // On: the Kinoklip style, scheme and icons, the Resolve 21 metrics, new pages.
        QSignalSpy rebuilt(&window, &MainWindow::looksRebuilt);
        theme::setResolveLook(true);
        QVERIFY(rebuilt.wait(5000));
        QVERIFY(style::resolveLook());
        QVERIFY(style::kinoklipActive());
        QCOMPARE(theme::currentStyle(), QStringLiteral("Kinoklip"));
        QCOMPARE(theme::currentColorScheme(), QStringLiteral("Kinoklip"));
        QCOMPARE(window.findChild<PageBar*>()->maximumHeight(), style::kPageBarHeight);
        {
            PanelFrame panel(QStringLiteral("Inspector"));
            QCOMPARE(panel.findChild<QWidget*>(QStringLiteral("PanelTitleBar"))->maximumHeight(),
                style::kPanelTitleHeight);
        }
        QVERIFY(window.colorPage() != nullptr);
        QVERIFY(window.colorPage() != offColor);
        QCOMPARE(f.project.name(), QStringLiteral("Live look"));
        QCOMPARE(window.currentPageId(), QStringLiteral("color"));
        QCOMPARE(f.project.timeline()->playhead(), qint64(123));
        QVERIFY(QSettings().value(QStringLiteral("ui/resolveLook")).toBool());
        // The saved choices of the user are still there.
        QCOMPARE(QSettings().value(QStringLiteral("ui/widgetStyle")).toString(), QStringLiteral("Fusion"));

        // Off: the user's own style and scheme again, the older metrics.
        theme::setResolveLook(false);
        QVERIFY(rebuilt.wait(5000));
        QVERIFY(!style::kinoklipActive());
        QCOMPARE(theme::currentStyle(), QStringLiteral("Fusion"));
        QCOMPARE(theme::currentColorScheme(), QStringLiteral("BreezeLight"));
        QVERIFY(window.findChild<PageBar*>()->height() != style::kPageBarHeight);
        QCOMPARE(window.currentPageId(), QStringLiteral("color"));
        QCOMPARE(f.project.timeline()->playhead(), qint64(123));
    }

    void switching_keeps_zoom_and_place_of_the_timeline()
    {
        Fixture f;
        MainWindow& window = *f.window;
        window.resize(1400, 900);
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(window.setCurrentPage(QStringLiteral("edit")));
        f.project.beginEdit(QStringLiteral("clip"));
        ClipData clip;
        clip.id = 9001;
        clip.start = 0;
        clip.duration = 20000;
        clip.kind = ClipKind::Solid;
        clip.solidColor = QColor(40, 80, 160);
        f.project.timeline()->mutableData().videoTracks[0].clips.push_back(clip);
        f.project.endEdit();
        QTest::qWait(50);
        const auto view = [&window] { return window.editPage()->findChild<TimelineWidget*>(); };
        QVERIFY(view());
        TimelineWidget::Place wanted = view()->place();
        wanted.fitPending = false;
        wanted.pixelsPerFrame = 3.5;
        wanted.firstFrame = 4321;
        wanted.heightScale = 1.5;
        view()->setPlace(wanted);
        QTest::qWait(50);
        QCOMPARE(view()->place().pixelsPerFrame, 3.5);
        QSignalSpy rebuilt(&window, &MainWindow::looksRebuilt);
        for (const bool on : {true, false}) {
            theme::setResolveLook(on);
            QVERIFY(rebuilt.wait(5000));
            QTest::qWait(100); // the new page is laid out
            const TimelineWidget::Place now = view()->place();
            QCOMPARE(now.pixelsPerFrame, 3.5);
            QVERIFY2(std::abs(now.firstFrame - 4321) < 1, qPrintable(QString::number(now.firstFrame)));
            QCOMPARE(now.heightScale, 1.5);
        }
    }

    /// Plasma reads KDE_COLOR_SCHEME_PATH when the application palette changes and colours the title
    /// bar from it: the last such change has to come after the last change of the path.
    void title_bar_hears_of_the_final_colours()
    {
        Fixture f;
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        struct Plasma : QObject
        {
            QVariant told;
            bool eventFilter(QObject* watched, QEvent* event) override
            {
                if (watched == qApp && event->type() == QEvent::ApplicationPaletteChange)
                    told = qApp->property("KDE_COLOR_SCHEME_PATH");
                return false;
            }
        } plasma;
        qApp->installEventFilter(&plasma);
        QSignalSpy rebuilt(f.window.get(), &MainWindow::looksRebuilt);
        const auto check = [&plasma] { return plasma.told == qApp->property("KDE_COLOR_SCHEME_PATH"); };
        theme::setResolveLook(true);
        QVERIFY(check());
        QVERIFY(rebuilt.wait(5000));
        theme::setResolveLook(false);
        QVERIFY(check());
        QVERIFY(rebuilt.wait(5000));
        for (const char* scheme : {"Kinoklip", "BreezeDark", "", "BreezeLight"}) {
            theme::setColorScheme(QLatin1String(scheme));
            QVERIFY2(check(), scheme);
        }
        qApp->removeEventFilter(&plasma);
    }

    /// Preferences: unticking the Resolve look opens the own choices at once, and one Apply uses
    /// them; Apply with the look on leaves them alone.
    void preferences_choose_the_own_look_in_one_go()
    {
        Fixture f;
        QVERIFY(QTest::qWaitForWindowExposed(f.window.get()));
        QSignalSpy rebuilt(f.window.get(), &MainWindow::looksRebuilt);
        theme::setResolveLook(true);
        QVERIFY(rebuilt.wait(5000));
        SettingsPageRegistry pages;
        registerStandardSettingsPages(pages);
        theme::registerSettingsPage(pages, f.actions);
        PreferencesDialog dialog(&pages);
        auto* look = dialog.findChild<QCheckBox*>(QStringLiteral("ResolveLookCheck"));
        auto* scheme = dialog.findChild<QComboBox*>(QStringLiteral("ColorSchemeCombo"));
        auto* widgetStyle = dialog.findChild<QComboBox*>(QStringLiteral("WidgetStyleCombo"));
        QVERIFY(look && scheme && widgetStyle);
        QVERIFY(look->isChecked() && !scheme->isEnabled());
        dialog.apply();
        QCOMPARE(QSettings().value(QStringLiteral("ui/widgetStyle")).toString(), QStringLiteral("Fusion"));
        look->setChecked(false);
        QVERIFY(scheme->isEnabled() && widgetStyle->isEnabled());
        QCOMPARE(widgetStyle->currentData().toString(), theme::styleActionId(QStringLiteral("Fusion")));
        widgetStyle->setCurrentIndex(widgetStyle->findData(theme::styleActionId(QStringLiteral("Kinoklip"))));
        dialog.apply();
        QVERIFY(!style::resolveLook());
        QCOMPARE(theme::currentStyle(), QStringLiteral("Kinoklip"));
        QCOMPARE(theme::currentColorScheme(), QStringLiteral("BreezeLight"));
        QVERIFY(rebuilt.wait(5000));
        theme::setStyle(QStringLiteral("Fusion")); // as the other tests expect
    }

    /// A Breeze choice from before the Resolve look was the default is forgotten once.
    void old_breeze_choice_does_not_come_back()
    {
        QSettings settings;
        const auto stored = [] { return QSettings().value(QStringLiteral("ui/widgetStyle")).toString(); };
        settings.setValue(QStringLiteral("ui/widgetStyle"), QStringLiteral("Breeze"));
        settings.remove(QStringLiteral("ui/ownLookRevision"));
        theme::setResolveLook(true);
        theme::apply(*qApp);
        QVERIFY(stored().isEmpty());
        theme::setResolveLook(false);
        QCOMPARE(theme::currentStyle(), QStringLiteral("Kinoklip"));
        // Chosen later: kept.
        settings.setValue(QStringLiteral("ui/widgetStyle"), QStringLiteral("Breeze"));
        theme::setResolveLook(true);
        theme::apply(*qApp);
        QCOMPARE(stored(), QStringLiteral("Breeze"));
        theme::setResolveLook(false);
        theme::setStyle(QStringLiteral("Fusion"));
        theme::setColorScheme(QStringLiteral("BreezeLight"));
    }

    void switching_twenty_times_does_not_leak()
    {
        Fixture f;
        MainWindow& window = *f.window;
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(window.setCurrentPage(QStringLiteral(LEAK_PAGE)));
        QSignalSpy rebuilt(&window, &MainWindow::looksRebuilt);
        const auto flip = [&](bool on) {
            theme::setResolveLook(on);
            rebuilt.wait(5000);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        };
        for (int i = 0; i < 2; ++i) { // warm up: the first rounds fill caches
            flip(true);
            flip(false);
        }
        const auto histogram = [] {
            QHash<QString, int> kinds;
            for (QWidget* w : QApplication::allWidgets())
                kinds[QString::fromLatin1(w->metaObject()->className()) + QLatin1Char(' ')
                    + (w->parentWidget() ? QString::fromLatin1(w->parentWidget()->metaObject()->className())
                                         : QStringLiteral("-"))]++;
            return kinds;
        };
        const QHash<QString, int> before = histogram();
        const int widgets = QApplication::allWidgets().size();
        const qint64 memory = residentKiB();
        for (int i = 0; i < 20; ++i) {
            flip(true);
            flip(false);
        }
        if (qEnvironmentVariableIsSet("KK_LEAK_DEBUG")) {
            const QHash<QString, int> after = histogram();
            for (auto it = after.begin(); it != after.end(); ++it)
                if (it.value() != before.value(it.key()))
                    qWarning().noquote() << it.key() << before.value(it.key()) << "->" << it.value();
        }
        QVERIFY2(QApplication::allWidgets().size() <= widgets + 20,
            qPrintable(QStringLiteral("%1 -> %2 widgets").arg(widgets).arg(QApplication::allWidgets().size())));
        if (memory > 0) {
            QVERIFY2(residentKiB() - memory < 150 * 1024,
                qPrintable(QStringLiteral("%1 KiB -> %2 KiB").arg(memory).arg(residentKiB())));
        }
    }
};

QTEST_MAIN(TestLookLive)
#include "test_looklive.moc"
