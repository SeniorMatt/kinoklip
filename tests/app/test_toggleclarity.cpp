// SPDX-License-Identifier: GPL-3.0-or-later
// The on/off toggles of the timeline (tool bar and track headers) must be told apart at a glance in
// every widget style and colour scheme, light ones included (#85).
#include "app/Theme.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Resources.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StandardActions.h"
#include "ui/common/StyleTokens.h"
#include "ui/timeline/TimelineLayout.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/timeline/TimelineWidget.h"

#include <QAbstractScrollArea>
#include <QAction>
#include <QApplication>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QTest>
#include <QToolBar>
#include <QToolButton>

#include <memory>

using namespace kk;

namespace {

/// Pixels of @p a that differ from the same pixel of @p b by a clearly visible contrast.
int clearPixels(const QImage& a, const QImage& b)
{
    int n = 0;
    for (int y = 0; y < std::min(a.height(), b.height()); ++y)
        for (int x = 0; x < std::min(a.width(), b.width()); ++x)
            n += colorContrast(a.pixelColor(x, y), b.pixelColor(x, y)) >= 2.5 ? 1 : 0;
    return n;
}

QImage plain(const QSize& size, const QColor& color)
{
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    return image;
}

} // namespace

class TestToggleClarity : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("toggleclarity"));
        QSettings().clear();
        initResources();
    }

    void onAndOffAreClear_data()
    {
        QTest::addColumn<QString>("widgetStyle");
        QTest::addColumn<QString>("scheme");
        QTest::addColumn<bool>("resolve");
        for (const char* style : {"Kinoklip", "Fusion", "Breeze"}) {
            if (qstrcmp(style, "Kinoklip") != 0
                && !QStyleFactory::keys().contains(QLatin1String(style), Qt::CaseInsensitive))
                continue;
            for (const char* scheme : {"BreezeLight", "BreezeDark", "Kinoklip", "HighContrast"}) {
                for (const bool resolve : {true, false}) {
                    QTest::addRow("%s %s %s", style, scheme, resolve ? "resolve" : "plain")
                        << QString::fromLatin1(style) << QString::fromLatin1(scheme) << resolve;
                }
            }
        }
    }

    void onAndOffAreClear()
    {
        QFETCH(QString, widgetStyle);
        QFETCH(QString, scheme);
        QFETCH(bool, resolve);
        theme::setResolveLook(resolve);
        theme::setStyle(widgetStyle);
        const bool highContrast = scheme == QLatin1String("HighContrast");
        theme::setColorScheme(highContrast ? QStringLiteral("BreezeDark") : scheme);
        if (highContrast) {
            QPalette p = QApplication::palette();
            for (const auto role : {QPalette::Window, QPalette::Base, QPalette::Button})
                p.setColor(role, Qt::black);
            for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
                p.setColor(role, Qt::white);
            QApplication::setPalette(p);
        }

        Project project;
        SelectionModel selection;
        ActionRegistry actions;
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        AppContext ctx;
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        TimelinePanel panel(ctx);
        panel.resize(1200, 500);
        panel.show();
        QCoreApplication::processEvents();

        auto* bar = panel.findChild<QToolBar*>();
        QVERIFY(bar);
        for (const char* id : {"timeline.snapping", "timeline.linked_selection"}) {
            QAction* action = actions.action(QLatin1String(id));
            auto* button = qobject_cast<QToolButton*>(bar->widgetForAction(action));
            QVERIFY(button);
            action->setChecked(true);
            QCoreApplication::processEvents();
            const QImage on = button->grab().toImage().convertToFormat(QImage::Format_RGB32);
            action->setChecked(false);
            QCoreApplication::processEvents();
            const QImage off = button->grab().toImage().convertToFormat(QImage::Format_RGB32);
            const QImage back = plain(off.size(), off.pixelColor(1, 1));
            QVERIFY2(clearPixels(on, off) >= 12, id);
            QVERIFY2(clearPixels(on, back) >= 8, id);
            QVERIFY2(clearPixels(off, back) >= 8, id);
        }

        TimelineWidget* timeline = panel.timelineWidget();
        const TimelineLayout& L = timeline->layout();
        QWidget* view = timeline->viewport();
        const int row = L.rowOf({TrackType::Audio, 0});
        for (const HeaderButton b : {HeaderButton::Lock, HeaderButton::SyncLock, HeaderButton::AutoSelect,
                 HeaderButton::Mute, HeaderButton::Solo}) {
            const QRect rect = L.headerButtonRect(row, b);
            const QImage before = view->grab(rect).toImage().convertToFormat(QImage::Format_RGB32);
            QTest::mouseClick(view, Qt::LeftButton, {}, rect.center());
            QCoreApplication::processEvents();
            const QImage after = view->grab(rect).toImage().convertToFormat(QImage::Format_RGB32);
            const QImage back = plain(before.size(), before.pixelColor(0, 0));
            const QByteArray what = "header button " + QByteArray::number(int(b));
            QVERIFY2(clearPixels(before, after) >= 10, what.constData());
            QVERIFY2(clearPixels(before, back) >= 6, what.constData());
            QVERIFY2(clearPixels(after, back) >= 6, what.constData());
            QTest::mouseClick(view, Qt::LeftButton, {}, rect.center());
        }
    }

    void cleanupTestCase()
    {
        theme::setStyle(QStringLiteral("Fusion"));
        QSettings().clear();
    }
};

QTEST_MAIN(TestToggleClarity)
#include "test_toggleclarity.moc"
