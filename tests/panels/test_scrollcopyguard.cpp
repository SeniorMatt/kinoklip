// SPDX-License-Identifier: GPL-3.0-or-later
// Stale pixels after scrolling on Fedora 45 / Plasma 6.8 (GitHub issue 66): scroll copies are
// switched off on Wayland and with fractional scaling, and a scrolled tree and list look exactly
// like a fresh repaint of the same state.
#include "ui/common/ScrollCopyGuard.h"
#include "ui/viewer/DeviceSnap.h"

#include <QApplication>
#include <QImage>
#include <QListWidget>
#include <QScrollBar>
#include <QTest>
#include <QTreeWidget>

using namespace kk;

class TestScrollCopyGuard : public QObject
{
    Q_OBJECT

    static int differing(const QImage& a, const QImage& b)
    {
        if (a.size() != b.size())
            return -1;
        int n = 0;
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x)
                n += a.pixel(x, y) != b.pixel(x, y);
        return n;
    }

private slots:
    void theChoiceFollowsPlatformAndScale()
    {
        qunsetenv("KK_FAST_SCROLL");
        QVERIFY(!scrollcopy::shouldRepaintInsteadOfCopy(QStringLiteral("xcb"), {1.0, 2.0}));
        QVERIFY(scrollcopy::shouldRepaintInsteadOfCopy(QStringLiteral("xcb"), {1.0, 1.5}));
        QVERIFY(scrollcopy::shouldRepaintInsteadOfCopy(QStringLiteral("xcb"), {1.25}));
        QVERIFY(scrollcopy::shouldRepaintInsteadOfCopy(QStringLiteral("wayland"), {1.0}));
        qputenv("KK_FAST_SCROLL", "1");
        QVERIFY(!scrollcopy::shouldRepaintInsteadOfCopy(QStringLiteral("wayland"), {1.5}));
        qputenv("KK_FAST_SCROLL", "0");
        QVERIFY(scrollcopy::shouldRepaintInsteadOfCopy(QStringLiteral("xcb"), {1.0}));
        qunsetenv("KK_FAST_SCROLL");
    }

    void deviceRectsStayOnWholePixelsAt75Percent()
    {
        // 75 %: picture 641 x 361 logical at (10, 7). Truncating gave 480 x 270 from a 480.75 x
        // 270.75 quad at x 7 (7.5); rounded edges keep the quad within half a pixel everywhere.
        const QRect d = devicesnap::toDevice(QRectF(10, 7, 641, 361), 0.75);
        QCOMPARE(d, QRect(QPoint(8, 5), QSize(481, 271)));
        QCOMPARE(devicesnap::framebufferSize(QSize(801, 603), 0.75), QSize(601, 452));
        for (const double dpr : {0.75, 1.25, 1.5}) {
            const QRect r = devicesnap::toDevice(QRectF(3.0, 5.0, 100.0, 60.0), dpr);
            QVERIFY(std::abs(r.width() - 100.0 * dpr) <= 1.0);
            QVERIFY(std::abs(r.height() - 60.0 * dpr) <= 1.0);
        }
    }

    void scrolledAreasInvalidateTheirViewportInTheWindow()
    {
        QTreeWidget tree;
        for (int i = 0; i < 100; ++i)
            new QTreeWidgetItem(&tree, {QStringLiteral("Row %1").arg(i)});
        tree.resize(200, 200);
        scrollcopy::installFlushFilter(qApp);
        tree.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tree));
        QVERIFY(tree.property("kkScrollFlush").toBool());
        const QRect rect = scrollcopy::ScrollFlushFilter::flushRect(&tree);
        QVERIFY(rect.contains(QRect(tree.viewport()->mapTo(&tree, QPoint(0, 0)), tree.viewport()->size())));
        QVERIFY(rect.width() > tree.viewport()->width());
    }

    void aScrolledTreeEqualsAFreshRepaint()
    {
        QTreeWidget tree;
        tree.setHeaderHidden(true);
        for (int i = 0; i < 60; ++i) {
            auto* top = new QTreeWidgetItem(&tree, {QStringLiteral("Group %1").arg(i)});
            for (int j = 0; j < 4; ++j)
                new QTreeWidgetItem(top, {QStringLiteral("Effect %1.%2").arg(i).arg(j)});
        }
        tree.resize(220, 300);
        tree.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tree));
        (void)tree.grab();
        for (const int v : {7, 31, 64, 18}) {
            tree.verticalScrollBar()->setValue(v);
            tree.topLevelItem(v % 60)->setExpanded(!tree.topLevelItem(v % 60)->isExpanded());
            QCoreApplication::processEvents();
            const QImage a = tree.viewport()->grab().toImage();
            tree.viewport()->update();
            QCoreApplication::processEvents();
            const QImage b = tree.viewport()->grab().toImage();
            QCOMPARE(differing(a, b), 0);
        }
    }

    void aScrolledListEqualsAFreshRepaint()
    {
        QListWidget list;
        list.setViewMode(QListView::IconMode);
        list.setIconSize(QSize(64, 40));
        list.setResizeMode(QListView::Adjust);
        for (int i = 0; i < 80; ++i)
            list.addItem(QStringLiteral("Clip %1").arg(i));
        list.resize(300, 260);
        list.show();
        QVERIFY(QTest::qWaitForWindowExposed(&list));
        for (const int v : {13, 90, 41}) {
            list.verticalScrollBar()->setValue(v);
            QCoreApplication::processEvents();
            const QImage a = list.viewport()->grab().toImage();
            list.viewport()->update();
            QCoreApplication::processEvents();
            QCOMPARE(differing(a, list.viewport()->grab().toImage()), 0);
        }
    }
};

QTEST_MAIN(TestScrollCopyGuard)
#include "test_scrollcopyguard.moc"
