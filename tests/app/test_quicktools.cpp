// SPDX-License-Identifier: GPL-3.0-or-later
// Holding a tool key for a temporary tool (spec 334) and the settings in the command palette
// (spec 335).
#include "app/HoldTool.h"
#include "app/MainWindow.h"
#include "app/Theme.h"
#include "app/VimController.h"
#include "app/pages/EditPage.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Resources.h"
#include "ui/common/SettingsPages.h"
#include "ui/common/StandardActions.h"
#include "ui/common/VimPicker.h"
#include "ui/dialogs/PluginsPage.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/dialogs/PresetsPage.h"
#include "ui/dialogs/SettingsIndex.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/timeline/TimelineWidget.h"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLineEdit>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>

#include <memory>

using namespace kk;

namespace {

struct Fixture
{
    Project project;
    SelectionModel selection;
    ActionRegistry actions;
    SettingsPageRegistry pages;
    AppContext ctx;
    std::unique_ptr<MainWindow> window;
    HoldTool* hold = nullptr;
    qint64 now = 1000; ///< the pretended time

    Fixture()
    {
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        registerStandardSettingsPages(pages, &actions);
        theme::registerSettingsPage(pages, actions);
        registerPluginsPage(pages);
        registerPresetsPage(pages);
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        ctx.settingsPages = &pages;
        MainWindowOptions options;
        options.autosave = false;
        window = std::make_unique<MainWindow>(ctx, options);
        window->resize(1600, 900);
        window->show();
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window.get()));
        hold = window->findChild<HoldTool*>();
        QVERIFY(hold);
        hold->setClock([this] { return now; });
        timeline()->setFocus();
    }

    TimelineWidget* timeline() const { return window->editPage()->timeline()->timelineWidget(); }
    TimelineTool tool() const { return window->editPage()->timeline()->controller()->tool(); }
    QKeyCombination key(const char* id) const { return actions.action(QLatin1String(id))->shortcut()[0]; }
    void press(const char* id)
    {
        QTest::keyPress(timeline(), key(id).key(), key(id).keyboardModifiers());
    }
    void release(const char* id)
    {
        QTest::keyRelease(timeline(), key(id).key(), key(id).keyboardModifiers());
    }
    /// An empty part of the timeline, right of everything.
    QPoint empty() const { return {timeline()->viewport()->width() - 20, timeline()->viewport()->height() / 2}; }
};

} // namespace

class TestQuickTools : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_quicktools"));
        QSettings().clear();
        initResources();
        theme::apply(*qApp);
    }

    void init() { QSettings().clear(); }

    void tapKeepsTheToolHoldGivesItBack()
    {
        Fixture f;
        f.press("tool.blade");
        QCOMPARE(f.tool(), TimelineTool::Blade);
        f.now += 60;
        f.release("tool.blade");
        QCOMPARE(f.tool(), TimelineTool::Blade);

        f.press("tool.trim");
        QCOMPARE(f.tool(), TimelineTool::Trim);
        QVERIFY(f.actions.action(QStringLiteral("tool.trim"))->isChecked()); // the tool bar
        f.now += HoldTool::kHoldMs + 50;
        f.release("tool.trim");
        QCOMPARE(f.tool(), TimelineTool::Blade);
        QVERIFY(f.actions.action(QStringLiteral("tool.blade"))->isChecked());

        // The key of the tool already in use: nothing changes.
        f.press("tool.blade");
        f.now += 1000;
        f.release("tool.blade");
        QCOMPARE(f.tool(), TimelineTool::Blade);
    }

    void theMouseMakesItAHoldAndTheDragEndsFirst()
    {
        Fixture f;
        f.press("tool.blade");
        QTest::mouseClick(f.timeline()->viewport(), Qt::LeftButton, {}, f.empty());
        f.release("tool.blade");
        QTRY_COMPARE(f.tool(), TimelineTool::Select);

        f.press("tool.blade");
        f.now += 500;
        QTest::mousePress(f.timeline()->viewport(), Qt::LeftButton, {}, f.empty());
        f.release("tool.blade");
        QCOMPARE(f.tool(), TimelineTool::Blade); // the drag goes on with the held tool
        QTest::mouseRelease(f.timeline()->viewport(), Qt::LeftButton, {}, f.empty());
        QTRY_COMPARE(f.tool(), TimelineTool::Select);
    }

    void autoRepeatDoesNothing()
    {
        Fixture f;
        QVERIFY(!f.actions.action(QStringLiteral("tool.blade"))->autoRepeat());
        f.press("tool.blade");
        f.now += 500;
        const QKeyCombination k = f.key("tool.blade");
        for (const QEvent::Type type : {QEvent::KeyRelease, QEvent::ShortcutOverride, QEvent::KeyPress}) {
            QKeyEvent repeat(type, k.key(), k.keyboardModifiers(), QStringLiteral("b"), true);
            QApplication::sendEvent(f.timeline(), &repeat);
            QCOMPARE(f.tool(), TimelineTool::Blade);
        }
        f.release("tool.blade");
        QCOMPARE(f.tool(), TimelineTool::Select);
    }

    void losingTheKeyboardGivesTheToolBack()
    {
        Fixture f;
        f.press("tool.blade");
        QEvent deactivate(QEvent::WindowDeactivate);
        QApplication::sendEvent(f.window.get(), &deactivate);
        QCOMPARE(f.tool(), TimelineTool::Select);
        f.release("tool.blade");
        QCOMPARE(f.tool(), TimelineTool::Select);

        f.press("tool.trim");
        QCOMPARE(f.tool(), TimelineTool::Trim);
        QDialog dialog(f.window.get());
        dialog.show();
        QCOMPARE(f.tool(), TimelineTool::Select);
    }

    void customKeysTextFieldsAndTheSwitch()
    {
        Fixture f;
        f.actions.action(QStringLiteral("tool.blade"))->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K));
        f.press("tool.blade");
        QCOMPARE(f.tool(), TimelineTool::Blade);
        f.now += 500;
        f.release("tool.blade");
        QCOMPARE(f.tool(), TimelineTool::Select);

        QLineEdit field(f.window.get());
        field.show();
        field.setFocus();
        QTest::keyPress(&field, f.key("tool.trim").key());
        f.now += 500;
        QTest::keyRelease(&field, f.key("tool.trim").key());
        QCOMPARE(f.tool(), TimelineTool::Select);
        QCOMPARE(field.text().size(), qsizetype(1));
        field.hide();
        f.timeline()->setFocus();

        QSettings().setValue(QStringLiteral("edit/holdToolKey"), false);
        f.press("tool.trim");
        f.now += 500;
        f.release("tool.trim");
        QCOMPARE(f.tool(), TimelineTool::Trim);
    }

    void thePaletteFindsSettings()
    {
        Fixture f;
        QElapsedTimer time;
        time.start();
        f.actions.action(QStringLiteral("help.command_palette"))->trigger();
        qInfo() << "palette open, first time:" << time.elapsed() << "ms";
        auto* picker = f.window->findChild<VimPicker*>();
        auto* index = f.window->findChild<SettingsIndex*>();
        QVERIFY(picker && picker->isOpen() && index);
        QTRY_VERIFY(index->complete());
        qInfo() << "settings collected after:" << time.elapsed() << "ms," << index->entries().size();

        QSet<QString> keys;
        QSet<QString> shown;
        for (const SettingsIndex::Entry& e : index->entries()) {
            QVERIFY2(!keys.contains(e.key), qPrintable(e.key));
            QVERIFY2(!shown.contains(e.section + e.label), qPrintable(e.label));
            QVERIFY(!e.key.startsWith(QLatin1String("presets/")));
            keys.insert(e.key);
            shown.insert(e.section + e.label);
        }
        for (const char* key : {"editing/StillSeconds", "editing/HoldToolKey", "playback/PreviewQuality",
                 "appearance/ColorSchemeCombo", "plugins/OfxEnabled", "memory/GpuProcessing"})
            QVERIFY2(keys.contains(QLatin1String(key)), key);

        picker->setFilter(QStringLiteral("standard still duration")); // by label
        QCOMPARE(picker->currentText(), QStringLiteral("Standard still duration"));
        picker->setFilter(QStringLiteral("Editing still")); // by page
        QCOMPARE(picker->currentText(), QStringLiteral("Standard still duration"));

        bool checked = false;
        QTimer watch;
        connect(&watch, &QTimer::timeout, this, [&] {
            auto* dialog = qobject_cast<PreferencesDialog*>(QApplication::activeModalWidget());
            if (!dialog || !dialog->findChild<QWidget*>(QStringLiteral("SettingMark")))
                return;
            watch.stop();
            auto* spin = dialog->findChild<QWidget*>(QStringLiteral("StillSeconds"));
            checked = spin && spin->isVisible() && dialog->focusWidget() == spin;
            dialog->reject();
        });
        watch.start(20);
        QTimer::singleShot(10000, this, [] {
            if (QWidget* dialog = QApplication::activeModalWidget())
                dialog->close();
        });
        QVERIFY(picker->acceptCurrent()); // returns when the dialog closed
        QVERIFY(checked);

        // The last choice comes first; the dialog is not asked for it again by the menu.
        QVERIFY(!f.actions.action(QStringLiteral("edit.preferences"))->data().isValid());
        f.actions.action(QStringLiteral("help.command_palette"))->trigger();
        QCOMPARE(picker->currentText(), QStringLiteral("Standard still duration"));
        picker->closePicker();
    }
};

QTEST_MAIN(TestQuickTools)
#include "test_quicktools.moc"
