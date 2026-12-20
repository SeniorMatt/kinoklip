// SPDX-License-Identifier: GPL-3.0-or-later
// The viewer's on-screen controls button shows an icon (with a tooltip and an accessible name)
// instead of the word "Off", and the mode name again while a mode is active.
#include "ui/common/Icons.h"
#include "ui/common/Resources.h"
#include "ui/viewer/MaskOverlay.h"

#include <QAction>
#include <QMenu>
#include <QTest>
#include <QToolButton>
#include <QWidget>

using namespace kk;

class TestOnScreenOff : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase() { initResources(); }

    void iconExistsInBothSets()
    {
        QVERIFY(hasIcon(QStringLiteral("onscreen_off")));
        QVERIFY(!icon(QStringLiteral("onscreen_off")).isNull());
    }

    void offShowsAnIconAndAModeShowsItsName()
    {
        QWidget parent;
        QAction transform(QStringLiteral("Transform"));
        QToolButton* b = MaskOverlay::createModeButton(nullptr, &parent, &transform, nullptr, nullptr);
        QVERIFY(b);
        QVERIFY(b->text().isEmpty());
        QVERIFY(!b->icon().isNull());
        QCOMPARE(b->toolButtonStyle(), Qt::ToolButtonIconOnly);
        QVERIFY(!b->toolTip().isEmpty());
        QVERIFY(!b->accessibleName().isEmpty());

        transform.setChecked(true);
        QCOMPARE(b->text(), QStringLiteral("Transform"));
        QCOMPARE(b->toolButtonStyle(), Qt::ToolButtonTextOnly);
        QVERIFY(b->accessibleName().contains(QStringLiteral("Transform")));

        transform.setChecked(false);
        QVERIFY(b->text().isEmpty());
        QVERIFY(!b->icon().isNull());
    }
};

QTEST_MAIN(TestOnScreenOff)
#include "test_onscreenoff.moc"
