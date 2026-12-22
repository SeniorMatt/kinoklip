// SPDX-License-Identifier: GPL-3.0-or-later
// Speed of the timeline as the user feels it (issues 68 and 101): each frame is one action on a
// 2560x1440 view (scroll, wheel zoom, playback, drag, trim, box selection, selection change)
// followed by the repaint it causes, on projects of 200 to 5000 clips. Prints lines starting
// with SPEED (median and 95th percentile in ms, then each part's share of the paint time) and
// PIXELS (a hash of full renders of random views, to compare two builds). No time limits: a
// shared CI machine is not steady enough; docs/notes/timeline-speed.md records the numbers.
#include "SpeedProject.h"
#include "TimelineTestUtils.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineWidget.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QRandomGenerator>
#include <QScrollBar>
#include <QTest>

#include <algorithm>
#include <cmath>

using namespace kk;
using namespace kk::test;
using namespace kk::timelinemetrics;

namespace {

constexpr int kFrames = 40;

void send(TimelineWidget& w, QEvent::Type type, QPointF pos, Qt::MouseButton button,
    Qt::MouseButtons buttons)
{
    QMouseEvent e(type, pos, w.viewport()->mapToGlobal(pos), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(w.viewport(), &e);
}

} // namespace

class TestTimelineSpeed : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { initTimelineTestCase("test_timelinespeed"); }

    void speed_data()
    {
        QTest::addColumn<int>("clips");
        QTest::addColumn<int>("tracks");
        QTest::newRow("200x4") << 200 << 4;
        QTest::newRow("1000x4") << 1000 << 4;
        QTest::newRow("1000x12") << 1000 << 12;
        QTest::newRow("5000x30") << 5000 << 30;
    }

    void speed()
    {
        QFETCH(int, clips);
        QFETCH(int, tracks);
        TimelineFixture f;
        buildProject(f, clips, tracks, 68);
        TimelineController c(f.ctx);
        TimelineWidget w(f.ctx, &c);
        setProviders(w);
        w.resize(2560, 1440);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        TimelinePaintStats stats;
        for (const bool fit : {false, true}) {
            auto view = [&] {
                if (fit) {
                    w.zoomToFit();
                } else {
                    w.setPixelsPerFrame(3.0, w.layout().headerWidth());
                    w.scrollToFrame(200);
                }
                flush();
            };
            auto measure = [&](const char* what, const std::function<void(int)>& action) {
                std::vector<double> ms;
                stats = {};
                w.setPaintStats(&stats);
                for (int i = 0; i < kFrames; ++i) {
                    QElapsedTimer t;
                    t.start();
                    action(i);
                    flush();
                    ms.push_back(t.nsecsElapsed() / 1e6);
                }
                w.setPaintStats(nullptr);
                std::sort(ms.begin(), ms.end());
                qint64 total = 0;
                for (const qint64 ns : stats.ns)
                    total += ns;
                QString parts;
                const char* names[] = {"background", "body", "thumbnails", "waveform", "text",
                    "badges", "headers", "ruler", "overlays"};
                for (int i = 0; i < TimelinePaintStats::Count; ++i)
                    parts += QStringLiteral(" %1 %2%").arg(QLatin1String(names[i])).arg(
                        total ? stats.ns[i] * 100 / total : 0);
                qInfo("SPEED %s %s %-10s median %7.2f p95 %7.2f paints %d |%s",
                    QTest::currentDataTag(), fit ? "fit " : "3px ", what, ms[kFrames / 2],
                    ms[kFrames * 95 / 100], stats.paints, qPrintable(parts));
            };
            view();
            QScrollBar* h = w.horizontalScrollBar();
            h->setMaximum(h->maximum() + 4000); // room to scroll when fitted
            measure("scroll", [&](int i) { h->setValue(h->value() + (i < kFrames / 2 ? 36 : -36)); });
            view();
            const double ppf = w.pixelsPerFrame();
            measure("zoom", [&](int i) {
                w.setPixelsPerFrame(ppf * (i % 2 ? 1.17 : 1.0), 1000);
            });
            view();
            f.project.timeline()->setPlayhead(int64_t(w.visibleFrameRange().first) + 2);
            flush();
            measure("playback", [&](int) {
                f.project.timeline()->setPlayhead(f.project.timeline()->playhead() + 1);
            });
            view();
            measure("selection", [&](int i) {
                const auto& t = f.view().videoTracks[0].clips;
                f.selection.setClips({t[size_t(2 + i % 3)].id});
            });
            f.selection.clear();
            // A clip of the first video track that is in view, for the drags.
            const int row = w.layout().rowOf({TrackType::Video, 0});
            QRectF target;
            for (const ClipData& clip : f.view().videoTracks[0].clips) {
                const QRectF r = w.layout().clipRect(row, clip);
                if (r.left() > w.layout().headerWidth() + 300 && r.width() >= 12) {
                    target = r;
                    break;
                }
            }
            QVERIFY(!target.isEmpty());
            auto drag = [&](const char* what, QPointF from, QPointF step) {
                view();
                send(w, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
                flush();
                measure(what, [&](int i) {
                    send(w, QEvent::MouseMove, from + step * double(10 + i % 20), Qt::NoButton,
                        Qt::LeftButton);
                });
                QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QCoreApplication::sendEvent(&w, &esc);
                send(w, QEvent::MouseButtonRelease, from, Qt::LeftButton, Qt::NoButton);
                f.selection.clear();
                flush();
            };
            const QPointF nameBand(target.center().x(), target.bottom() - 6);
            drag("drag", nameBand, {5, 0});
            drag("trim", QPointF(target.right() - 2, target.bottom() - 6), {-1, 0});
            // Box selection: from the empty room above the top video track, down and right.
            const QRect top = w.layout().rowRect(0);
            drag("box", QPointF(w.layout().headerWidth() + 5, std::max(rulerHeight() + 2, top.top() - 8)),
                {40, 20});
        }
    }

    /// Full renders of random views: two builds that print the same hash draw the same pixels.
    void pixels()
    {
        QCryptographicHash hash(QCryptographicHash::Sha1);
        for (quint32 seed = 1; seed <= 12; ++seed) {
            TimelineFixture f;
            QRandomGenerator rng(seed);
            buildProject(f, 100 + rng.bounded(400), 2 + rng.bounded(10), seed);
            TimelineController c(f.ctx);
            TimelineWidget w(f.ctx, &c);
            setProviders(w);
            w.resize(900 + rng.bounded(700), 400 + rng.bounded(400));
            w.show();
            QVERIFY(QTest::qWaitForWindowExposed(&w));
            for (int view = 0; view < 4; ++view) {
                w.setShowSourceTimecode(view % 2);
                w.setPixelsPerFrame(0.05 + rng.generateDouble() * 8, 200);
                w.scrollToFrame(rng.bounded(1500));
                f.selection.setClips({f.view().videoTracks[0].clips[size_t(rng.bounded(5))].id});
                f.project.timeline()->setPlayhead(rng.bounded(2000));
                QImage image(w.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
                image.fill(Qt::black);
                w.viewport()->render(&image);
                hash.addData(QByteArrayView(image.constBits(), image.sizeInBytes()));
            }
        }
        qInfo("PIXELS %s", hash.result().toHex().constData());
    }
};

QTEST_MAIN(TestTimelineSpeed)
#include "test_timelinespeed.moc"
