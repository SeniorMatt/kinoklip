// SPDX-License-Identifier: GPL-3.0-or-later
// The timeline repaints only what changed (issue 68): after random scrolls, playhead moves,
// selections and box selections on random timelines, the window holds the same pixels as a
// repaint of everything. And scrolling and zooming for a long time does not grow the memory
// (KK_SOAK_SECONDS sets how long; a short run by default).
#include "SpeedProject.h"
#include "ui/timeline/TimelineController.h"

#include <QElapsedTimer>
#include <QMouseEvent>
#include <QScreen>
#include <QScrollBar>
#include <QTemporaryFile>
#include <QTest>

using namespace kk;
using namespace kk::test;

namespace {

/// Text smoothed for the display's subpixels, as on most Linux desktops: only then does text that
/// Qt paints differently into a picture than into a window show. Before QApplication reads it.
const bool kSubpixelText = [] {
#ifdef Q_OS_LINUX
    static QTemporaryFile conf;
    if (!conf.open())
        return false;
    conf.write("<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"fonts.dtd\"><fontconfig>"
               "<include ignore_missing=\"yes\">/etc/fonts/fonts.conf</include>"
               "<match target=\"pattern\"><edit name=\"rgba\" mode=\"assign\" binding=\"strong\">"
               "<const>rgb</const></edit><edit name=\"antialias\" mode=\"assign\" binding=\"strong\">"
               "<bool>true</bool></edit></match>"
               "<match target=\"font\"><edit name=\"rgba\" mode=\"assign\" binding=\"strong\">"
               "<const>rgb</const></edit></match></fontconfig>");
    conf.flush();
    qputenv("FONTCONFIG_FILE", conf.fileName().toLocal8Bit());
    return true;
#else
    return false;
#endif
}();

/// How coloured the edges of the text in the ruler are (0 = smoothed in grey).
double textFringe(const QImage& image, int left)
{
    qint64 sum = 0, n = 0;
    for (int y = 0; y < timelinemetrics::rulerHeight() / 2; ++y) {
        for (int x = left; x < image.width(); ++x) {
            const QRgb p = image.pixel(x, y);
            if (qGreen(p) > 60 && qGreen(p) < 235) {
                sum += std::abs(qRed(p) - qBlue(p));
                ++n;
            }
        }
    }
    return n ? double(sum) / double(n) : 0.0;
}

constexpr int kRounding = 24; ///< of 255: antialiasing at a clip edge
/// Single pixels that may differ more: an edge on half a pixel rounds either way in the kept
/// picture, which was painted at another scroll position.
constexpr int kStrayPixels = 4;

/// What the window shows now, without painting anything.
QImage shown(QWidget& w)
{
    flush();
    return w.screen()->grabWindow(w.winId()).toImage();
}

/// Differing pixels and, for the message, the box they are in and how far off the worst one
/// is. Qt rasterises an antialiased shape cut by a clip rectangle with slightly other coverage,
/// so @p worst (the largest channel difference) tells that from a stale pixel.
int differing(const QImage& a, const QImage& b, QString* where, int* worst, int* strong)
{
    *worst = 0;
    *strong = 0;
    if (a.size() != b.size())
        return -1;
    int n = 0;
    QRect box;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y);
            const QRgb q = b.pixel(x, y);
            if (p != q) {
                const int delta = std::max({std::abs(qRed(p) - qRed(q)),
                    std::abs(qGreen(p) - qGreen(q)), std::abs(qBlue(p) - qBlue(q))});
                *worst = std::max(*worst, delta);
                if (delta > kRounding)
                    ++*strong;
                ++n;
                box |= QRect(x, y, 1, 1);
            }
        }
    }
    if (n)
        *where = QStringLiteral("%1 pixels in %2,%3 %4x%5, off by up to %6").arg(n).arg(box.x())
                     .arg(box.y()).arg(box.width()).arg(box.height()).arg(*worst);
    return n;
}

void send(TimelineWidget& w, QEvent::Type type, QPointF pos, Qt::MouseButton button,
    Qt::MouseButtons buttons)
{
    QMouseEvent e(type, pos, w.viewport()->mapToGlobal(pos), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(w.viewport(), &e);
}

qint64 residentBytes()
{
    QFile f(QStringLiteral("/proc/self/statm"));
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    return f.readAll().split(' ').value(1).toLongLong() * 4096;
}

} // namespace

class TestTimelineRepaint : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { initTimelineTestCase("test_timelinerepaint"); }

    void partialRepaintsEqualFullOnes_data()
    {
        QTest::addColumn<int>("seed");
        for (int seed = 1; seed <= 10; ++seed)
            QTest::addRow("seed %d", seed) << seed;
    }

    void partialRepaintsEqualFullOnes()
    {
        QFETCH(int, seed);
        QRandomGenerator rng{quint32(seed)};
        TimelineFixture f;
        buildProject(f, 60 + rng.bounded(300), 2 + rng.bounded(8), quint32(seed));
        TimelineController c(f.ctx);
        TimelineWidget w(f.ctx, &c);
        setProviders(w);
        w.setShowSourceTimecode(seed % 2);
        w.resize(900 + rng.bounded(500), 420 + rng.bounded(300));
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QScrollBar* h = w.horizontalScrollBar();
        int dx[4] = {};
        auto check = [&](const char* what, int step) {
            const QImage partial = shown(w);
            w.viewport()->update();
            QString where;
            int worst = 0;
            const QImage full = shown(w);
            int strong = 0;
            const int n = differing(partial, full, &where, &worst, &strong);
            const QString dir = qEnvironmentVariable("KK_DIFF_DIR");
            if (strong > kStrayPixels && !dir.isEmpty()) {
                // Both pictures and their scroll position, to look at.
                const QString name = QStringLiteral("%1/seed%2-%3-%4-").arg(dir).arg(seed)
                                         .arg(QLatin1String(what)).arg(step);
                partial.save(name + QStringLiteral("partial.png"));
                full.save(name + QStringLiteral("full.png"));
                qInfo("PIXELDIFF at scroll %d, zoom %.4f, header %d, dx %d %d %d %d", h->value(),
                    w.pixelsPerFrame(), w.layout().headerWidth(), dx[0], dx[1], dx[2], dx[3]);
            }
            if (n)
                qInfo("PIXELDIFF %s step %d: %s", what, step, qPrintable(where));
            QVERIFY2(n >= 0 && strong <= kStrayPixels, qPrintable(QStringLiteral("%1, step %2: %3")
                                            .arg(QLatin1String(what)).arg(step).arg(where)));
        };
        for (int step = 0; step < 12; ++step) {
            if (step % 3 == 0) {
                w.setPixelsPerFrame(0.1 + rng.generateDouble() * 6, w.layout().headerWidth());
                h->setMaximum(h->maximum() + 3000);
                h->setValue(rng.bounded(1500));
                flush();
            }
            // Several scrolls in a row, small and large, both ways: the later ones move pixels.
            for (int i = 0; i < 4; ++i) {
                const int before = h->value();
                h->setValue(before + (rng.bounded(2) ? 1 : -1) * (1 + rng.bounded(i % 2 ? 90 : 9)));
                dx[i] = h->value() - before;
                flush();
            }
            check("scroll", step);
            const auto range = w.visibleFrameRange();
            for (int i = 0; i < 3; ++i) {
                f.project.timeline()->setPlayhead(std::max<int64_t>(
                    0, int64_t(range.first) + rng.bounded(int(range.second - range.first) + 1)));
                flush();
            }
            check("playhead", step);
            const auto& clips = f.view().videoTracks[0].clips;
            for (int i = 0; i < 3; ++i) {
                f.selection.setClips({clips[size_t(rng.bounded(int(clips.size())))].id});
                flush();
            }
            check("selection", step);
            // Box selection from empty room above the top video track.
            const QPointF from(w.layout().headerWidth() + 3 + rng.bounded(300),
                timelinemetrics::rulerHeight() + 3);
            send(w, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
            flush();
            for (int i = 0; i < 4; ++i) {
                send(w, QEvent::MouseMove, from + QPointF(rng.bounded(500), rng.bounded(300)),
                    Qt::NoButton, Qt::LeftButton);
                flush();
            }
            check("box", step);
            send(w, QEvent::MouseButtonRelease, from, Qt::LeftButton, Qt::NoButton);
            f.selection.clear();
            flush();
        }
    }

    void scrollingKeepsTheTextSmoothing()
    {
        TimelineFixture f;
        buildProject(f, 100, 3, 5);
        TimelineController c(f.ctx);
        TimelineWidget w(f.ctx, &c);
        setProviders(w);
        w.resize(1200, 600);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QScrollBar* h = w.horizontalScrollBar();
        h->setMaximum(std::max(h->maximum(), 4000));
        h->setValue(300);
        flush();
        h->setValue(312);
        const double scrolled = textFringe(shown(w), w.layout().headerWidth());
        w.viewport()->update();
        const double rest = textFringe(shown(w), w.layout().headerWidth());
        qInfo("TEXT colour at the edges: scrolling %.1f, at rest %.1f (subpixel font settings %s)",
            scrolled, rest, kSubpixelText ? "on" : "off");
        QVERIFY2(std::abs(scrolled - rest) < 2.0, "text is smoothed differently while scrolling");
        if (rest < 20.0)
            QSKIP("no subpixel text here: nothing to compare");
    }

    void aChangeAndAScrollInOneFrameShowBoth_data()
    {
        QTest::addColumn<int>("change");
        QTest::newRow("zoom") << 0;
        QTest::newRow("waveforms") << 1;
        QTest::newRow("source timecode") << 2;
        QTest::newRow("thumbnails") << 3;
        QTest::newRow("clip moved") << 4;
    }

    void aChangeAndAScrollInOneFrameShowBoth()
    {
        QFETCH(int, change);
        TimelineFixture f;
        buildProject(f, 200, 4, 7);
        TimelineController c(f.ctx);
        TimelineWidget w(f.ctx, &c);
        setProviders(w);
        w.resize(1200, 600);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QScrollBar* h = w.horizontalScrollBar();
        w.setPixelsPerFrame(2.0, w.layout().headerWidth());
        h->setMaximum(std::max(h->maximum(), 4000));
        h->setValue(400);
        flush();
        h->setValue(410); // from here on the kept picture is in use
        flush();
        switch (change) {
        case 0: w.setPixelsPerFrame(2.2, w.layout().headerWidth()); break;
        case 1: w.setShowWaveforms(false); break;
        case 2: w.setShowSourceTimecode(true); break;
        case 3: w.setClipThumbnails(ClipThumbnails::None); break;
        case 4: {
            auto& clips = f.project.timeline()->mutableData().videoTracks[0].clips;
            clips.erase(clips.begin(), clips.begin() + 3);
            f.project.timeline()->notifyChanged();
            break;
        }
        }
        h->setValue(h->value() + 5); // no paint in between
        const QImage quick = shown(w);
        w.viewport()->update();
        const QImage full = shown(w);
        QString where;
        int worst = 0, strong = 0;
        const int n = differing(quick, full, &where, &worst, &strong);
        QVERIFY2(n >= 0 && strong <= kStrayPixels, qPrintable(where));
    }

    void scrollingAndZoomingDoesNotGrowMemory()
    {
        bool set = false;
        const int seconds = qEnvironmentVariableIntValue("KK_SOAK_SECONDS", &set);
        TimelineFixture f;
        buildProject(f, 1000, 12, 4);
        TimelineController c(f.ctx);
        TimelineWidget w(f.ctx, &c);
        setProviders(w);
        w.resize(1600, 900);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QScrollBar* h = w.horizontalScrollBar();
        int i = 0;
        auto step = [&] {
            ++i;
            if (i % 50 == 0)
                w.setPixelsPerFrame(0.05 * (1 + i / 50 % 90), 600);
            h->setMaximum(std::max(h->maximum(), 20000));
            h->setValue(i * 37 % 20000);
            flush();
        };
        while (i < 600)
            step(); // warm up: fonts, glyphs, every clip seen once
        const qint64 before = residentBytes();
        QElapsedTimer t;
        t.start();
        const qint64 limit = (set ? seconds : 5) * 1000;
        while (t.elapsed() < limit)
            step();
        const qint64 grown = residentBytes() - before;
        qInfo("SPEED memory: %d steps in %lld s, grew %lld KiB", i, t.elapsed() / 1000,
            grown / 1024);
        QVERIFY2(grown < 40 * 1024 * 1024, "memory keeps growing");
    }
};

QTEST_MAIN(TestTimelineRepaint)
#include "test_timelinerepaint.moc"
