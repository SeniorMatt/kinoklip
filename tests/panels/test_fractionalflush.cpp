// SPDX-License-Identifier: GPL-3.0-or-later
// Issue 101: partial repaints of a window with an OpenGL child at fractional display scales,
// compared on the screen itself. Needs an X server (CI: xvfb-run with QT_SCALE_FACTOR); it is
// skipped on the offscreen platform. KK_FLUSH_FIX=0 leaves the fix out, to show the fault.
#include "ui/common/ScrollCopyGuard.h"

#include <QApplication>
#include <QImage>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPainter>
#include <QPixmap>
#include <QRandomGenerator>
#include <QScreen>
#include <QTest>

using namespace kk;

namespace {

class GlBox : public QOpenGLWidget
{
public:
    using QOpenGLWidget::QOpenGLWidget;

protected:
    void paintGL() override
    {
        context()->functions()->glClearColor(0.2f, 0.4f, 0.2f, 1.0f);
        context()->functions()->glClear(GL_COLOR_BUFFER_BIT);
    }
};

/// Coloured rectangles; adding one repaints only its own area, as scrolling a list does.
class Canvas : public QWidget
{
public:
    QList<QPair<QRect, QColor>> rects;
    using QWidget::QWidget;

    void add(const QRect& r, const QColor& c)
    {
        rects.append({r, c});
        update(r);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(20, 20, 20));
        for (const auto& [r, c] : std::as_const(rects))
            p.fillRect(r, c);
    }
};

QImage onScreen(QWidget& window)
{
    QTest::qWait(150);
    return window.screen()->grabWindow(window.winId()).toImage();
}

} // namespace

class TestFractionalFlush : public QObject
{
    Q_OBJECT
private slots:
    void partialRepaintsReachTheScreen()
    {
        if (QGuiApplication::platformName() != QLatin1String("xcb"))
            QSKIP("needs an X server");
        const bool fix = qEnvironmentVariable("KK_FLUSH_FIX") != QLatin1String("0");
        if (fix)
            scrollcopy::installFlushFilter(qApp);
        Canvas window;
        window.resize(800, 600);
        auto* gl = new GlBox(&window);
        gl->setGeometry(600, 20, 160, 120);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        onScreen(window);
        QRandomGenerator rng(101);
        int worst = 0;
        int bad = 0;
        for (int step = 0; step < 30; ++step) {
            const QRect r(20 + rng.bounded(500), 20 + rng.bounded(420), 10 + rng.bounded(200),
                10 + rng.bounded(140));
            window.add(r, QColor::fromHsv(rng.bounded(360), 200, 230));
            const QImage partial = onScreen(window);
            window.update();
            const QImage full = onScreen(window);
            QCOMPARE(partial.size(), full.size());
            int differing = 0;
            for (int y = 0; y < full.height(); ++y) {
                for (int x = 0; x < full.width(); ++x)
                    differing += partial.pixel(x, y) != full.pixel(x, y);
            }
            bad += differing > 0;
            worst = std::max(worst, differing);
        }
        qInfo("FLUSH scale %.2f fix %d: %d of 30 partial repaints differ from a full one, worst %d pixels",
            window.devicePixelRatio(), int(fix), bad, worst);
        if (fix)
            QCOMPARE(bad, 0);
    }
};

QTEST_MAIN(TestFractionalFlush)
#include "test_fractionalflush.moc"
