// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for app/FirstPaint.h: work that the first frame does not need (the other pages, the plugin
// scans, the project) runs after the window is on screen, once, and never before show().
#include "app/FirstPaint.h"

#include <QApplication>
#include <QTest>
#include <QWidget>

using namespace kk;

class TestFirstPaint : public QObject
{
    Q_OBJECT
private slots:
    void neverRunsInTheCallingTurn()
    {
        QWidget window;
        int runs = 0;
        window.show();
        runAfterFirstPaint(&window, [&] { ++runs; });
        QCOMPARE(runs, 0); // not synchronously
        QTRY_COMPARE(runs, 1);
    }

    void runsOnlyAfterTheWindowIsExposed()
    {
        QWidget window;
        int runs = 0;
        // Not shown yet: the work waits (fallback far away).
        runAfterFirstPaint(&window, [&] { ++runs; }, 10, 60000);
        QTest::qWait(150);
        QCOMPARE(runs, 0);
        window.show();
        QTRY_COMPARE_WITH_TIMEOUT(runs, 1, 3000);
    }

    void runsOnceEvenWhenTheFallbackAlsoFires()
    {
        QWidget window;
        int runs = 0;
        window.show();
        runAfterFirstPaint(&window, [&] { ++runs; }, 10, 50);
        QTest::qWait(400);
        QCOMPARE(runs, 1);
    }

    void fallbackRunsWhenTheWindowIsNeverShown()
    {
        QWidget window;
        int runs = 0;
        runAfterFirstPaint(&window, [&] { ++runs; }, 10, 100);
        QTRY_COMPARE_WITH_TIMEOUT(runs, 1, 3000);
    }
};

QTEST_MAIN(TestFirstPaint)
#include "test_firstpaint.moc"
