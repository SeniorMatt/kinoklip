// SPDX-License-Identifier: GPL-3.0-or-later
// Smooth motion of the interface (GitHub issue 68, spec 270): the preference, reduced motion and
// the offscreen default turn every ease off (a duration of 0); an eased wheel scroll, an eased
// wheel zoom and a sliding Inspector group end exactly where the instant ones end.
#include "core/Preferences.h"
#include "ui/common/SmoothMotion.h"
#include "ui/common/SmoothWheelScroller.h"
#include "ui/inspector/ParamGroupBox.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPixmap>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>

using namespace kk;

namespace {

void wheelOn(QWidget* target, int angleY)
{
    QWheelEvent e(QPointF(10, 10), target->mapToGlobal(QPointF(10, 10)), QPoint(), QPoint(0, angleY),
        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(target, &e);
}

/// A scroll area with content much taller than its view; the scroller comes from the
/// application-wide install(), as for every scroll area of the program.
QScrollArea* tallArea()
{
    auto* area = new QScrollArea;
    auto* content = new QWidget;
    auto* box = new QVBoxLayout(content);
    for (int i = 0; i < 80; ++i)
        box->addWidget(new QLabel(QStringLiteral("row %1").arg(i)));
    area->setWidget(content);
    area->setWidgetResizable(true);
    area->resize(200, 200);
    area->show();
    return area;
}

} // namespace

class TestSmoothMotion : public QObject
{
    Q_OBJECT

    void turnMotion(bool on)
    {
        smoothmotion::setEnabledForTesting(on);
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QSettings().clear();
        smoothmotion::install(*qApp);
    }

    void cleanup()
    {
        smoothmotion::setEnabledForTesting(std::nullopt);
        SmoothWheelScroller::setAnimationDuration(-1);
        qunsetenv("KK_REDUCED_MOTION");
        QSettings().clear();
        smoothmotion::reload();
    }

    // Offscreen (the tests) has no motion unless asked for; the preference, KK_REDUCED_MOTION
    // and the forced switch decide otherwise.
    void preferenceAndReducedMotionTurnTheEasesOff()
    {
        QVERIFY(prefs::smoothMotionEnabled()); // on by default
        smoothmotion::reload();
        QVERIFY(!smoothmotion::enabled()); // offscreen
        QCOMPARE(smoothmotion::duration(150), 0);
        QCOMPARE(SmoothWheelScroller::animationDuration(), 0);

        qputenv("KK_ANIMATIONS", "1"); // the same opt-in the timeline animations use
        smoothmotion::reload();
        QVERIFY(smoothmotion::enabled());
        QCOMPARE(smoothmotion::duration(150), 150);
        QCOMPARE(SmoothWheelScroller::animationDuration(), 130);

        prefs::setSmoothMotionEnabled(false);
        smoothmotion::reload();
        QVERIFY(!smoothmotion::enabled());
        QCOMPARE(smoothmotion::duration(150), 0);
        QCOMPARE(SmoothWheelScroller::animationDuration(), 0);

        prefs::setSmoothMotionEnabled(true);
        smoothmotion::reload();
        QVERIFY(smoothmotion::enabled());
        qputenv("KK_REDUCED_MOTION", "1");
        QVERIFY(smoothmotion::reducedMotionRequested());
        smoothmotion::reload();
        QVERIFY(!smoothmotion::enabled());
        QCOMPARE(smoothmotion::duration(150), 0);
        qputenv("KK_REDUCED_MOTION", "0");
        smoothmotion::reload();
        QVERIFY(smoothmotion::enabled());
        qunsetenv("KK_ANIMATIONS");
    }

    // The same wheel notches end at the same scroll position with and without the ease, and the
    // position is what Qt's own wheel scrolling gives (3 lines of single steps per notch).
    void easedWheelScrollEndsWhereTheInstantOneEnds()
    {
        QApplication::setWheelScrollLines(3);
        QScrollArea* area = tallArea();
        QVERIFY(QTest::qWaitForWindowExposed(area));
        QScrollBar* bar = area->verticalScrollBar();
        QVERIFY(bar->maximum() > 500);
        QWidget* view = area->viewport();

        turnMotion(false);
        for (int i = 0; i < 4; ++i)
            wheelOn(view, -120);
        const int instant = bar->value();
        QCOMPARE(instant, 4 * 3 * bar->singleStep());
        wheelOn(view, 240);
        wheelOn(view, 240);
        QCOMPARE(bar->value(), 0); // clamped at the top, as before

        turnMotion(true);
        SmoothWheelScroller::setAnimationDuration(-1); // the default, now 130 ms
        QCOMPARE(SmoothWheelScroller::animationDuration(), 130);
        for (int i = 0; i < 4; ++i)
            wheelOn(view, -120);
        QVERIFY(bar->value() < instant); // still on its way: it eases
        QTRY_COMPARE_WITH_TIMEOUT(bar->value(), instant, 3000);
        delete area;
    }

    // Collapsing an Inspector group slides and ends with the layout of the instant collapse;
    // expanding again returns to the full height.
    void inspectorCollapseEndsInTheSameLayout()
    {
        auto build = [](QWidget& host) {
            auto* box = new QVBoxLayout(&host);
            auto* group = new ParamGroupBox(QStringLiteral("Transform"));
            for (int i = 0; i < 6; ++i)
                group->addWidgetRow(QStringLiteral("Row %1").arg(i), new QLabel(QStringLiteral("v")));
            box->addWidget(group);
            box->addStretch(1);
            host.resize(300, 400);
            host.show();
            return group;
        };
        QWidget plainHost;
        ParamGroupBox* plain = build(plainHost);
        QVERIFY(QTest::qWaitForWindowExposed(&plainHost));
        QWidget slideHost;
        ParamGroupBox* slide = build(slideHost);
        QVERIFY(QTest::qWaitForWindowExposed(&slideHost));
        const int openHeight = plain->sizeHint().height();

        turnMotion(false);
        plain->setCollapsed(true, true);
        QVERIFY(!plain->isAnimating());
        QCOMPARE(plain->findChild<QWidget*>("InspectorGroupBody")->isVisible(), false);
        const int shutHeight = plain->sizeHint().height();
        QVERIFY(shutHeight < openHeight);

        turnMotion(true);
        slide->setCollapsed(true, true);
        QVERIFY(slide->isCollapsed());
        QVERIFY(slide->isAnimating());
        QTRY_VERIFY_WITH_TIMEOUT(!slide->isAnimating(), 3000);
        QWidget* body = slide->findChild<QWidget*>("InspectorGroupBody");
        QVERIFY(!body->isVisible());
        QCOMPARE(body->maximumHeight(), QWIDGETSIZE_MAX);
        QCOMPARE(slide->sizeHint().height(), shutHeight);

        slide->setCollapsed(false, true);
        QTRY_VERIFY_WITH_TIMEOUT(!slide->isAnimating(), 3000);
        QVERIFY(body->isVisible());
        QCOMPARE(body->maximumHeight(), QWIDGETSIZE_MAX);
        QCOMPARE(slide->sizeHint().height(), openHeight);
    }

    // The eased zoom hands the view factors whose product is the factor asked for.
    void easedZoomEndsWhereTheInstantZoomEnds()
    {
        double zoom = 1.0;
        smoothmotion::SmoothZoom z(this, [&zoom](QPointF, double f) { zoom *= f; });
        turnMotion(false);
        z.zoomBy({5, 5}, 1.15);
        z.zoomBy({5, 5}, 1.15);
        const double instant = zoom;
        QVERIFY(std::abs(instant - 1.15 * 1.15) < 1e-12);

        zoom = 1.0;
        turnMotion(true);
        z.zoomBy({5, 5}, 1.15);
        QVERIFY(z.isAnimating());
        QTest::qWait(40);
        z.zoomBy({7, 5}, 1.15); // what is left joins the new request
        QTRY_VERIFY_WITH_TIMEOUT(!z.isAnimating(), 3000);
        QVERIFY(std::abs(zoom - instant) < 1e-9);
    }

    // With KK_SCREENSHOT_DIR set: grabs frames (frame_0000.png ...) of a list scrolled by wheel
    // notches and of Inspector groups that slide shut and open, for a clip of the motion
    // (ffmpeg -framerate 30 -i frame_%04d.png). Skipped otherwise.
    void recordMotionFrames()
    {
        const QString dir = qEnvironmentVariable("KK_SCREENSHOT_DIR");
        if (dir.isEmpty())
            QSKIP("set KK_SCREENSHOT_DIR to record the motion frames");
        QDir().mkpath(dir);
        turnMotion(true);
        QWidget host;
        auto* row = new QHBoxLayout(&host);
        auto* list = new QListWidget;
        for (int i = 0; i < 300; ++i)
            list->addItem(QStringLiteral("Clip %1.mov").arg(i, 3, 10, QLatin1Char('0')));
        list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        list->verticalScrollBar()->setSingleStep(12);
        row->addWidget(list, 1);
        auto* column = new QVBoxLayout;
        QList<ParamGroupBox*> groups;
        for (const char* title : {"Transform", "Cropping", "Composite"}) {
            auto* group = new ParamGroupBox(QString::fromLatin1(title));
            for (int i = 0; i < 4; ++i)
                group->addWidgetRow(QStringLiteral("Parameter %1").arg(i + 1),
                    new QLabel(QStringLiteral("%1.0").arg(i * 25)));
            groups.append(group);
            column->addWidget(group);
        }
        column->addStretch(1);
        row->addLayout(column, 1);
        host.resize(640, 420);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        SmoothWheelScroller::setAnimationDuration(260); // slower than the default so the clip shows the ease
        QElapsedTimer clock;
        clock.start();
        int frame = 0;
        bool scrolled = false, shut = false, opened = false;
        while (clock.elapsed() < 2400) {
            const qint64 t = clock.elapsed();
            if (!scrolled && t > 200) {
                scrolled = true;
                for (int i = 0; i < 6; ++i)
                    wheelOn(list->viewport(), -120);
            }
            if (!shut && t > 1000) {
                shut = true;
                groups[0]->setCollapsed(true, true);
                groups[1]->setCollapsed(true, true);
            }
            if (!opened && t > 1700) {
                opened = true;
                groups[0]->setCollapsed(false, true);
            }
            QTest::qWait(16);
            host.grab().save(QStringLiteral("%1/frame_%2.png").arg(dir).arg(frame++, 4, 10, QLatin1Char('0')));
        }
        QVERIFY(frame > 30);
    }
};

QTEST_MAIN(TestSmoothMotion)
#include "test_smoothmotion.moc"
