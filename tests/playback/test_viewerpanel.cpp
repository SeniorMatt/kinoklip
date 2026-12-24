// SPDX-License-Identifier: GPL-3.0-or-later
// Offscreen UI tests of the viewers: timeline viewer showing the program engine's frames
// (raster path), header/timecode/marks/zoom, source viewer loading a clip with its own marks
// (I/O keys claimed from the timeline while focused), transport routing to the active viewer,
// full-screen viewer, and F9 inserting the source viewer's marked range (EditPage wiring).
#include "render/GlApi.h"
#include "../core/ClassicTimeline.h"
#include "../media/MediaTestUtil.h"
#include "app/pages/EditPage.h"
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/ParamKeys.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Resources.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/DragMime.h"
#include "ui/common/StandardActions.h"
#include "ui/mediapool/MediaPoolPanel.h"
#include "ui/viewer/PlaybackResolution.h"
#include "ui/viewer/ClipWaveformView.h"
#include "ui/viewer/ScrubBar.h"
#include "ui/viewer/SourceDragHandle.h"
#include "ui/viewer/TransformOverlay.h"
#include "ui/viewer/ViewerPanel.h"
#include "ui/viewer/ViewerSurface.h"
#include "ui/viewer/ViewerTransport.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QMainWindow>
#include <QMenu>
#include <QSettings>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QPainter>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <QUndoStack>

#include <cstdlib>
#include <memory>

using namespace kk;

namespace {

/// What main() creates (project, actions, program engine without sound).
struct Fixture
{
    Project project;
    SelectionModel selection;
    ActionRegistry actions;
    std::unique_ptr<PlaybackEngine> engine;
    AppContext ctx;

    explicit Fixture(bool withEngine = true)
    {
        actions.loadDefaultKeymap();
        registerStandardActions(actions);
        ctx.project = &project;
        ctx.selection = &selection;
        ctx.actions = &actions;
        kk::test::useClassicTimeline(project); // the tests count frames at 25 fps
        if (withEngine) {
            PlaybackEngine::Options options;
            options.noAudio = true;
            engine = std::make_unique<PlaybackEngine>(std::move(options));
            engine->setMediaPool(project.mediaPool());
            engine->setTimeline(project.timeline());
            ctx.playback = engine.get();
        }
    }

    /// 320x180 timeline with a red solid over 100 frames.
    void solidTimeline()
    {
        TimelineData tl = makeDefaultTimeline(QStringLiteral("Demo"), {25, 1}, 320, 180, 2, 2);
        ClipData red;
        red.id = tl.allocateId();
        red.kind = ClipKind::Solid;
        red.solidColor = Qt::red;
        red.duration = 100;
        tl.videoTracks[0].clips.push_back(red);
        project.timeline()->setData(tl);
    }
};

QColor centreOf(QWidget* w, const QRect& r)
{
    return w->grab().toImage().pixelColor(r.center());
}

} // namespace

class TestViewerPanel : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        initResources();
        // Private settings (the playback resolution is persisted).
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_viewerpanel"));
        QSettings().clear();
    }

    void timelineViewerShowsProgram()
    {
        Fixture f;
        f.solidTimeline();
        ViewerPanel viewer(ViewerPanel::Mode::Timeline, f.ctx);
        viewer.resize(640, 480);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));
        // Resolve's viewer header shows only the name of what is loaded.
        QVERIFY(viewer.title().contains(QLatin1String("Demo")));
        QCOMPARE(viewer.engine(), f.engine.get());
        QWidget* surface = viewer.surface()->widget();
        QVERIFY(QTest::qWaitFor(
            [&] { return centreOf(surface, viewer.surface()->pictureRect()).red() > 200; }, 3000));
        // The engine renders for the viewer's picture size (raster: images).
        QVERIFY(f.engine->outputSize().width() <= viewer.surface()->pictureRect().width() + 1);

        f.project.timeline()->setPlayhead(25);
        QTRY_COMPARE(viewer.findChild<QLabel*>(QStringLiteral("TimecodeLabel"))->text(),
            QStringLiteral("00:00:01:00"));
        auto* scrub = viewer.findChild<ScrubBar*>();
        QCOMPARE(scrub->duration(), int64_t(100));
        QCOMPARE(scrub->position(), int64_t(25));

        // Marks show in the scrub bar and the marks label.
        TimelineData d = f.project.timeline()->data();
        d.markIn = 10;
        d.markOut = 60;
        f.project.timeline()->setData(d);
        QCOMPARE(scrub->markIn(), int64_t(10));
        QCOMPARE(scrub->markOut(), int64_t(60));
        const QString marks = viewer.findChild<QLabel*>(QStringLiteral("ViewerMarks"))->text();
        QVERIFY2(marks.contains(QLatin1String("00:00:02:00")), qPrintable(marks)); // 50 frames
        // Scrubbing through the bar moves the program playhead.
        QTest::mouseClick(
            scrub, Qt::LeftButton, {}, QPoint(int(scrub->xOf(80)) + 1, scrub->height() / 2));
        QCOMPARE(f.project.timeline()->playhead(), int64_t(80));
    }

    // 41.22: zoomed and panned, the raster surface draws only the visible part of the frame,
    // pixel for pixel where the picture mapping says.
    // Breeze looks: the header of a narrow viewer drops parts instead of drawing them on each other.
    void narrowHeaderDoesNotOverlap()
    {
        Fixture f(false);
        f.solidTimeline();
        ViewerPanel viewer(ViewerPanel::Mode::Source, f.ctx);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));
        for (const int width : {900, 460, 388, 340, 900}) {
            viewer.resize(width, 400);
            QCoreApplication::processEvents();
            auto* timecode = viewer.findChild<QLabel*>(QStringLiteral("TimecodeLabel"));
            auto* quality = viewer.findChild<QComboBox*>(QStringLiteral("ViewerQuality"));
            auto* zoom = viewer.findChild<QComboBox*>(QStringLiteral("ViewerZoom"));
            QVERIFY(timecode && quality && zoom);
            if (quality->parentWidget() != timecode->parentWidget())
                QSKIP("the Resolve look has a row of its own for them");
            QVERIFY2(!quality->geometry().intersects(timecode->geometry()),
                qPrintable(QString::number(width)));
            QVERIFY(timecode->width() >= timecode->minimumSizeHint().width());
            QVERIFY(width < 900 || !zoom->isHidden());
        }
    }

    void zoomedRasterDrawsVisiblePart()
    {
        Fixture f(false);
        f.solidTimeline();
        ViewerPanel viewer(ViewerPanel::Mode::Timeline, f.ctx);
        viewer.resize(700, 500);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));
        QImage frame(320, 180, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < frame.height(); ++y)
            for (int x = 0; x < frame.width(); ++x)
                frame.setPixel(x, y, qRgb(x % 256, y, (x / 256) * 128));
        viewer.showFrame(frame);
        viewer.setZoomFactor(4.0);
        viewer.setPan({-150, 90});
        QCoreApplication::processEvents();
        QWidget* surface = viewer.surface()->widget();
        const QRect pic = viewer.surface()->pictureRect();
        QVERIFY(!surface->rect().contains(pic)); // partly outside: the clipped path
        const QImage shown = surface->grab().toImage();
        const qreal dpr = surface->devicePixelRatioF();
        const double scale = pic.width() / 320.0;
        QCOMPARE(scale, 4.0 / dpr);
        int checked = 0;
        // The centres of frame pixels that land inside the widget.
        for (const QPoint px : {QPoint(130, 90), QPoint(150, 30), QPoint(200, 60), QPoint(250, 80),
                 QPoint(300, 170)}) {
            const QPoint w(
                int(pic.x() + (px.x() + 0.5) * scale), int(pic.y() + (px.y() + 0.5) * scale));
            if (!surface->rect().contains(w))
                continue;
            QCOMPARE(QColor(shown.pixel(QPoint(int(w.x() * dpr), int(w.y() * dpr)))).rgb(),
                QColor(frame.pixel(px)).rgb());
            ++checked;
        }
        QVERIFY(checked >= 3);

        // Paint cost of a 4K frame at 400 % against Fit (reported, not asserted: the host may
        // be loaded). Scaling only the visible part keeps the zoomed paint about as cheap.
        QImage uhd(3840, 2160, QImage::Format_ARGB32_Premultiplied);
        uhd.fill(QColor(0x40, 0x80, 0xc0));
        viewer.surface()->setAspect(uhd.size()); // a UHD timeline
        viewer.showFrame(uhd);
        auto paintMs = [surface] {
            QElapsedTimer t;
            t.start();
            for (int i = 0; i < 5; ++i)
                surface->repaint();
            return t.elapsed() / 5.0;
        };
        viewer.zoomToFit();
        const double fitMs = paintMs();
        viewer.setZoomFactor(4.0);
        const double zoomedMs = paintMs();
        qInfo("4K raster paint: Fit %.1f ms, 400 %% %.1f ms", fitMs, zoomedMs);
    }

    /// A narrow viewer (small or scaled screen) hides whole items, it never draws them over
    /// each other.
    void narrowTransportKeepsItemsApart()
    {
        Fixture f;
        f.solidTimeline();
        ViewerPanel viewer(ViewerPanel::Mode::Timeline, f.ctx);
        viewer.resize(1000, 600);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));
        auto* transport = viewer.findChild<QWidget*>(QStringLiteral("ViewerTransport"));
        auto* shrink = viewer.findChild<QToolButton*>(QStringLiteral("ViewerShrinkView"));
        QVERIFY(transport && shrink);
        QVERIFY(shrink->isVisible());
        for (const bool bigTimecode : {false, true}) {
            if (bigTimecode)
                viewer.mergeToolRowIntoTitle(24);
            for (const int width : {1000, 620, 520, 460}) {
                viewer.resize(width, 600);
                QCoreApplication::processEvents();
                QList<QWidget*> items;
                for (QWidget* w : transport->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
                    if (w->isVisible())
                        items << w;
                }
                std::sort(items.begin(), items.end(),
                    [](const QWidget* a, const QWidget* b) { return a->x() < b->x(); });
                for (int i = 1; i < items.size(); ++i)
                    QVERIFY2(items[i - 1]->geometry().right() < items[i]->x(),
                        qPrintable(QStringLiteral("%1 px: %2 over %3").arg(width)
                                .arg(items[i - 1]->objectName(), items[i]->objectName())));
            }
        }
    }

    void shrinkViewButton()
    {
        Fixture f;
        f.solidTimeline();
        ViewerPanel viewer(ViewerPanel::Mode::Timeline, f.ctx);
        viewer.resize(900, 600);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));
        auto* button = viewer.findChild<QToolButton*>(QStringLiteral("ViewerShrinkView"));
        QVERIFY(button);
        QVERIFY(button->isCheckable());
        QVERIFY(!button->toolTip().isEmpty());
        QVERIFY(!button->accessibleName().isEmpty());
        QVERIFY(!button->icon().isNull());
        viewer.zoomToFit();
        const int fitWidth = viewer.surface()->pictureRect().width();
        button->click();
        QVERIFY(button->isChecked());
        QVERIFY(viewer.shrinkView());
        QVERIFY(viewer.surface()->pictureRect().width() < fitWidth * 0.8);
        QVERIFY(viewer.surface()->pictureRect().width() > fitWidth * 0.6);
        // Another zoom ends the mode and unchecks the button.
        viewer.setZoom(ViewerPanel::Zoom::Percent50);
        QVERIFY(!viewer.shrinkView());
        QVERIFY(!button->isChecked());
        // Clicking again from a zoomed state shrinks relative to Fit; clicking off returns to Fit.
        button->click();
        QVERIFY(viewer.shrinkView());
        QVERIFY(std::abs(viewer.surface()->pictureRect().width() - fitWidth * 0.7) < 3.0);
        button->click();
        QVERIFY(!viewer.shrinkView());
        QCOMPARE(viewer.zoomFactor(), 0.0);
    }

    void zoomModes()
    {
        Fixture f;
        f.solidTimeline();
        ViewerPanel viewer(ViewerPanel::Mode::Timeline, f.ctx);
        viewer.resize(900, 600);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));
        const qreal dpr = viewer.surface()->widget()->devicePixelRatioF();
        viewer.setZoom(ViewerPanel::Zoom::Percent100);
        QCOMPARE(viewer.surface()->pictureRect().size(), QSize(int(320 / dpr), int(180 / dpr)));
        QCOMPARE(viewer.findChild<QComboBox*>(QStringLiteral("ViewerZoom"))->currentIndex(), 2);
        viewer.setZoom(ViewerPanel::Zoom::Percent200);
        QCOMPARE(viewer.surface()->pictureRect().width(), int(640 / dpr));
        QCOMPARE(f.engine->outputSize(), QSize(320, 180)); // never above timeline resolution
        viewer.setZoom(ViewerPanel::Zoom::Fit);
        QVERIFY(viewer.surface()->pictureRect().width() > 640);
        // The resolution box drives the engine and the shared setting (menu, other viewers).
        auto* box = viewer.findChild<QComboBox*>(QStringLiteral("ViewerQuality"));
        QCOMPARE(box->currentText(), QStringLiteral("Full Res"));
        QCOMPARE(f.engine->qualityMode(), PlaybackEngine::QualityMode::Full);
        box->setCurrentIndex(box->findData(int(PlaybackEngine::QualityMode::Half)));
        QCOMPARE(f.engine->qualityMode(), PlaybackEngine::QualityMode::Half);
        QCOMPARE(PlaybackResolution::instance().mode(), PlaybackEngine::QualityMode::Half);
        QCOMPARE(prefs::previewQuality(), QStringLiteral("half"));
        ViewerPanel other(ViewerPanel::Mode::Timeline, f.ctx);
        auto* otherBox = other.findChild<QComboBox*>(QStringLiteral("ViewerQuality"));
        QCOMPARE(otherBox->currentData().toInt(), int(PlaybackEngine::QualityMode::Half));
        PlaybackResolution::instance().setMode(PlaybackEngine::QualityMode::Quarter); // menu
        QCOMPARE(box->currentText(), QStringLiteral("Quarter Res"));
        QCOMPARE(otherBox->currentText(), QStringLiteral("Quarter Res"));
        QCOMPARE(f.engine->qualityMode(), PlaybackEngine::QualityMode::Quarter);
        PlaybackResolution::instance().setMode(PlaybackEngine::QualityMode::Full);
    }

    void timelineViewerWithoutEngine()
    {
        Fixture f(false);
        f.solidTimeline();
        ViewerPanel viewer(ViewerPanel::Mode::Timeline, f.ctx);
        QVERIFY(!viewer.engine());
        f.project.timeline()->setPlayhead(50);
        QCOMPARE(viewer.findChild<QLabel*>(QStringLiteral("TimecodeLabel"))->text(),
            QStringLiteral("00:00:02:00"));
    }

    void sourceViewerLoadsClipAndMarks()
    {
        QString why;
        if (!test::ensureFixtures(&why)) {
            QSKIP(qPrintable(why));
        }
        Fixture f;
        const QString id
            = f.project.importMedia({test::fixture("h264_25fps.mp4")}).importedIds.value(0);
        QVERIFY(!id.isEmpty());
        QMainWindow window; // shortcuts need a window with the actions
        auto* panel = new ViewerPanel(ViewerPanel::Mode::Source, f.ctx);
        ViewerPanel& viewer = *panel;
        window.addActions(f.actions.actions());
        window.setCentralWidget(panel);
        window.resize(640, 480);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(!viewer.sourcePlayer()); // created on first use
        viewer.setSourceMedia(id);
        QVERIFY(viewer.sourcePlayer());
        QVERIFY(viewer.title().contains(QLatin1String("h264_25fps")));
        QWidget* surface = viewer.surface()->widget();
        // testsrc2 picture: not black once decoded.
        QVERIFY(QTest::qWaitFor(
            [&] {
                const QColor c = centreOf(surface, viewer.surface()->pictureRect());
                return c.red() + c.green() + c.blue() > 60;
            },
            5000));
        PlaybackEngine* e = viewer.engine();
        QVERIFY(e && e != f.engine.get());
        QCOMPARE(e->duration(), int64_t(250)); // 10 s at 25 fps

        // I / O with focus in the source viewer mark the clip, not the timeline.
        viewer.surface()->widget()->setFocus();
        e->seek(25);
        QTest::keyClick(viewer.surface()->widget(), Qt::Key_I);
        e->seek(74);
        QTest::keyClick(viewer.surface()->widget(), Qt::Key_O);
        QCOMPARE(viewer.sourcePlayer()->markIn(), int64_t(25));
        QCOMPARE(viewer.sourcePlayer()->markOut(), int64_t(75));
        QCOMPARE(f.project.timeline()->data().markIn, int64_t(-1));
        const auto range = viewer.sourceSelection();
        QVERIFY(range);
        QCOMPARE(range->inUs, int64_t(1'000'000));
        QCOMPARE(range->outUs, int64_t(3'000'000));
        // Home goes to the clip start; Shift+I back to the in mark.
        QTest::keyClick(viewer.surface()->widget(), Qt::Key_Home);
        QCOMPARE(e->position(), int64_t(0));
        QTest::keyClick(viewer.surface()->widget(), Qt::Key_I, Qt::ShiftModifier);
        QCOMPARE(e->position(), int64_t(25));
        // Marks are remembered per clip.
        viewer.setSourceMedia(QString());
        QVERIFY(viewer.sourceSelection() == std::nullopt);
        viewer.setSourceMedia(id);
        QCOMPARE(viewer.sourcePlayer()->markIn(), int64_t(25));
        // Removing the item from the pool unloads it.
        f.project.mediaPool()->removeItem(id);
        QVERIFY(viewer.sourceMedia().isEmpty());
    }

    /// Issue 66: a still opened in the Clip Monitor keeps its own aspect ratio (fit, letterboxed)
    /// in a 16:9 project: a 4:3 picture with a white square in the middle shows a square.
    void sourceViewerKeepsTheAspectOfAStill_data()
    {
        QTest::addColumn<int>("w");
        QTest::addColumn<int>("h");
        QTest::addColumn<bool>("alpha");
        QTest::newRow("400x300 rgb") << 400 << 300 << false;
        QTest::newRow("400x300 rgba") << 400 << 300 << true;
        QTest::newRow("1200x900 rgba") << 1200 << 900 << true;
        QTest::newRow("2400x1800 rgba") << 2400 << 1800 << true;
        QTest::newRow("900x1200 rgba portrait") << 900 << 1200 << true;
        QTest::newRow("5000x3750 rgb") << 5000 << 3750 << false;
    }

    void sourceViewerKeepsTheAspectOfAStill()
    {
        QFETCH(int, w);
        QFETCH(int, h);
        QFETCH(bool, alpha);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage png(w, h, alpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
        png.fill(alpha ? QColor(0, 0, 0, 0) : QColor(0, 0, 160));
        {
            QPainter p(&png);
            p.fillRect(QRect(w * 3 / 8, h / 2 - w / 8, w / 4, w / 4), Qt::white); // a square
        }
        const QString path = dir.filePath(QStringLiteral("logo.png"));
        QVERIFY(png.save(path));
        Fixture f;
        f.solidTimeline(); // 16:9 project
        const QString id = f.project.importMedia({path}).importedIds.value(0);
        QVERIFY(!id.isEmpty());
        QMainWindow window;
        auto* panel = new ViewerPanel(ViewerPanel::Mode::Source, f.ctx);
        window.setCentralWidget(panel);
        window.resize(900, 600);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        panel->setSourceMedia(id);
        QWidget* surface = panel->surface()->widget();
        const auto whiteBox = [&](QRect* box) {
            const QImage img = surface->grab().toImage();
            int x0 = img.width(), y0 = img.height(), x1 = -1, y1 = -1;
            for (int y = 0; y < img.height(); ++y)
                for (int x = 0; x < img.width(); ++x)
                    if (qRed(img.pixel(x, y)) > 200 && qGreen(img.pixel(x, y)) > 200
                        && qBlue(img.pixel(x, y)) > 200) {
                        x0 = std::min(x0, x); y0 = std::min(y0, y);
                        x1 = std::max(x1, x); y1 = std::max(y1, y);
                    }
            if (x1 < 0)
                return false;
            *box = QRect(QPoint(x0, y0), QPoint(x1, y1));
            return true;
        };
        QRect box;
        QVERIFY(QTest::qWaitFor([&] { return whiteBox(&box) && box.width() > 20; }, 5000));
        QVERIFY2(std::abs(box.width() - box.height()) <= 3,
            qPrintable(QStringLiteral("white square shows as %1 x %2")
                           .arg(box.width()).arg(box.height())));
        const QRect pic = panel->surface()->pictureRect();
        QVERIFY2(std::abs(double(pic.width()) / pic.height() - double(w) / h) < 0.02,
            qPrintable(QStringLiteral("picture %1 x %2").arg(pic.width()).arg(pic.height())));
    }

    /// GitHub issue 57: two grips in the Clip Monitor's transport row drag only the video or only
    /// the audio of the marked range; a clip without a part has no grip for it.
    void clipMonitorDragGrips()
    {
        QString why;
        if (!test::ensureFixtures(&why)) {
            QSKIP(qPrintable(why));
        }
        Fixture f;
        const QString av
            = f.project.importMedia({test::fixture("h264_25fps.mp4")}).importedIds.value(0);
        const QString wav = f.project.importMedia({test::fixture("formats/audio.wav")}).importedIds.value(0);
        QVERIFY(!av.isEmpty() && !wav.isEmpty());
        QMainWindow window;
        auto* panel = new ViewerPanel(ViewerPanel::Mode::Source, f.ctx);
        window.addActions(f.actions.actions());
        window.setCentralWidget(panel);
        window.resize(900, 480);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(!panel->dragHandle(ViewerPanel::SourcePart::Video)->isVisible()); // nothing loaded
        QVERIFY(!std::unique_ptr<QMimeData>(panel->sourceMime(ViewerPanel::SourcePart::Both)));

        panel->setSourceMedia(av);
        SourceDragHandle* video = panel->dragHandle(ViewerPanel::SourcePart::Video);
        SourceDragHandle* audio = panel->dragHandle(ViewerPanel::SourcePart::Audio);
        QVERIFY(video->isVisible() && audio->isVisible());
        QVERIFY(QTest::qWaitFor([&] { return panel->engine() && panel->engine()->duration() > 0; }, 5000));
        panel->surface()->widget()->setFocus();
        panel->engine()->seek(25);
        QTest::keyClick(panel->surface()->widget(), Qt::Key_I);
        panel->engine()->seek(74);
        QTest::keyClick(panel->surface()->widget(), Qt::Key_O);
        const auto range = panel->sourceSelection();
        QVERIFY(range);
        const auto json = [](QMimeData* data) {
            if (!data)
                return QJsonObject(); // no payload: the checks below fail
            const QJsonObject o = QJsonDocument::fromJson(data->data(QLatin1String(mime::SourceRange))).object();
            delete data;
            return o;
        };
        const QJsonObject both = json(panel->sourceMime(ViewerPanel::SourcePart::Both));
        QVERIFY(!both.isEmpty() && !both.contains(QLatin1String("parts"))); // the whole-clip drag is unchanged
        for (const auto part : {ViewerPanel::SourcePart::Video, ViewerPanel::SourcePart::Audio}) {
            const QJsonObject o = json(panel->sourceMime(part));
            QVERIFY(!o.isEmpty());
            QCOMPARE(o.value(QLatin1String("parts")).toString(),
                part == ViewerPanel::SourcePart::Video ? QStringLiteral("video") : QStringLiteral("audio"));
            QCOMPARE(o.value(QLatin1String("mediaId")).toString(), av);
            QCOMPARE(int64_t(o.value(QLatin1String("inUs")).toDouble()), range->inUs); // the marks
            QCOMPARE(int64_t(o.value(QLatin1String("outUs")).toDouble()), range->outUs);
        }
        // Pulling a grip asks for the drag (a plain click does not).
        QSignalSpy spy(audio, &SourceDragHandle::dragRequested);
        QTest::mouseClick(audio, Qt::LeftButton);
        QCOMPARE(spy.count(), 0);
        QTest::mousePress(audio, Qt::LeftButton, {}, QPoint(4, 4));
        QMouseEvent move(QEvent::MouseMove, QPointF(40, 4), QPointF(40, 4), Qt::NoButton, Qt::LeftButton, {});
        QCoreApplication::sendEvent(audio, &move);
        QCOMPARE(spy.count(), 1);
        QTest::mouseRelease(audio, Qt::LeftButton, {}, QPoint(40, 4));

        // An audio-only clip has no video grip; a clip without audio has no audio grip.
        panel->setSourceMedia(wav);
        QVERIFY(!video->isVisible() && audio->isVisible());
        QVERIFY(!std::unique_ptr<QMimeData>(panel->sourceMime(ViewerPanel::SourcePart::Video)));
        QVERIFY(std::unique_ptr<QMimeData>(panel->sourceMime(ViewerPanel::SourcePart::Audio)));
        panel->setSourceMedia(QString());
        QVERIFY(!video->isVisible() && !audio->isVisible());
    }

    /// GitHub issue 58: an audio-only clip shows its waveform (one lane per channel) over the
    /// viewer with the marks; it zooms with the scrub bar; clips with a picture show it only
    /// when the viewer option is on.
    void audioClipShowsWaveform()
    {
        QString why;
        if (!test::ensureFixtures(&why)) {
            QSKIP(qPrintable(why));
        }
        Fixture f;
        const QString av
            = f.project.importMedia({test::fixture("h264_25fps.mp4")}).importedIds.value(0);
        const QString wav = f.project.importMedia({test::fixture("formats/audio.wav")}).importedIds.value(0);
        QVERIFY(!av.isEmpty() && !wav.isEmpty());
        QMainWindow window;
        auto* panel = new ViewerPanel(ViewerPanel::Mode::Source, f.ctx);
        window.addActions(f.actions.actions());
        window.setCentralWidget(panel);
        window.resize(900, 480);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        ClipWaveformView* wave = panel->waveformView();
        QVERIFY(wave);
        QVERIFY(!wave->isVisible());

        panel->setSourceMedia(wav);
        QVERIFY(wave->isVisible());
        QCOMPARE(wave->laneCount(), 2); // stereo: two lanes
        QVERIFY2(QTest::qWaitFor([&] { return wave->hasWaveform(); }, 15000), "waveform never computed");
        panel->surface()->widget()->setFocus();
        panel->engine()->seek(10);
        QTest::keyClick(panel->surface()->widget(), Qt::Key_I);
        QCOMPARE(panel->sourceSelection()->inUs, int64_t(400'000)); // the mark the view draws
        QTest::qWait(50);
        // Pixel check: the waveform colour fills both lanes (top and bottom half).
        const QColor lane = schemeColors().audioClip.lighter(120);
        const auto count = [&](int y0, int y1) {
            const QImage image = wave->grab().toImage().convertToFormat(QImage::Format_RGB32);
            int n = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < image.width(); ++x)
                    n += std::abs(qRed(image.pixel(x, y)) - lane.red()) <= 2
                        && std::abs(qGreen(image.pixel(x, y)) - lane.green()) <= 2
                        && std::abs(qBlue(image.pixel(x, y)) - lane.blue()) <= 2;
            return n;
        };
        const int h = wave->height();
        QVERIFY2(count(0, h / 2) > 50, "left lane is empty");
        QVERIFY2(count(h / 2, h) > 50, "right lane is empty");

        // Zooming the scrub bar zooms the waveform.
        auto* scrub = panel->findChild<ScrubBar*>();
        QVERIFY(scrub && scrub->duration() > 40);
        scrub->setViewRange(10, 20);
        QCOMPARE(wave->viewFirst(), int64_t(10));
        QCOMPARE(wave->viewFrames(), int64_t(20));
        scrub->setViewRange(0, 0);
        QCOMPARE(wave->viewFrames(), int64_t(0));

        // A clip with a picture: no waveform unless the option is on (off by default).
        panel->setSourceMedia(av);
        QVERIFY(!ViewerPanel::waveformOnVideo());
        QVERIFY(!wave->isVisible());
        ViewerPanel::setWaveformOnVideo(true);
        QVERIFY(wave->isVisible() && wave->overlay());
        ViewerPanel::setWaveformOnVideo(false);
        QVERIFY(!wave->isVisible());
    }

    // Issue 108: markers on the bar under the viewer, and a click near one goes to its frame.
    void scrubBarShowsMarkers()
    {
        ScrubBar bar;
        bar.resize(416, bar.height()); // 400 px of track
        bar.setDuration(4000);
        bar.setPosition(3900);
        Marker one;
        one.frame = 1003;
        one.color = QColor(250, 10, 240);
        Marker range = one;
        range.frame = 2000;
        range.duration = 500;
        range.color = QColor(10, 250, 20);
        bar.setMarkers({one, range});
        const QImage image = bar.grab().toImage();
        const auto count = [&image](QColor c) {
            int n = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    n += (std::abs(image.pixelColor(x, y).red() - c.red()) < 8
                        && std::abs(image.pixelColor(x, y).green() - c.green()) < 8
                        && std::abs(image.pixelColor(x, y).blue() - c.blue()) < 8);
            return n;
        };
        QVERIFY(count(one.color) >= 8);
        QVERIFY(count(range.color) > count(one.color) + 40); // the bar over its frames
        QSignalSpy spy(&bar, &ScrubBar::scrubbed);
        QTest::mouseClick(&bar, Qt::LeftButton, {}, QPoint(int(bar.xOf(1003)) + 3, 10));
        QCOMPARE(spy.takeFirst().at(0).toLongLong(), 1003LL);
        QTest::mouseClick(&bar, Qt::LeftButton, {}, QPoint(int(bar.xOf(1500)), 10));
        QVERIFY(std::abs(spy.takeFirst().at(0).toLongLong() - 1500) <= 10);
    }

    void transportFollowsActiveViewer()
    {
        QString why;
        if (!test::ensureFixtures(&why)) {
            QSKIP(qPrintable(why));
        }
        Fixture f;
        f.solidTimeline();
        const QString id
            = f.project.importMedia({test::fixture("h264_25fps.mp4")}).importedIds.value(0);
        QWidget host;
        auto* layout = new QHBoxLayout(&host);
        auto* source = new ViewerPanel(ViewerPanel::Mode::Source, f.ctx);
        auto* program = new ViewerPanel(ViewerPanel::Mode::Timeline, f.ctx);
        layout->addWidget(source);
        layout->addWidget(program);
        host.addActions(f.actions.actions());
        host.resize(1000, 400);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        source->setSourceMedia(id);
        ViewerTransport transport(f.ctx);
        transport.connectActions();

        program->activate();
        QCOMPARE(transport.targetEngine(), f.engine.get());
        f.actions.action(QStringLiteral("transport.next_frame"))->trigger();
        QCOMPARE(f.engine->position(), int64_t(1));

        source->activate();
        QCOMPARE(transport.targetEngine(), source->engine());
        f.actions.action(QStringLiteral("transport.forward_1s"))->trigger();
        QCOMPARE(source->engine()->position(), int64_t(25));
        QCOMPARE(f.engine->position(), int64_t(1)); // untouched
        // Space plays the active (source) viewer; K stops it.
        f.actions.action(QStringLiteral("transport.play_pause"))->trigger();
        QVERIFY(source->engine()->isPlaying());
        QVERIFY(!f.engine->isPlaying());
        f.actions.action(QStringLiteral("transport.shuttle_stop"))->trigger();
        QVERIFY(!source->engine()->isPlaying());
        // L twice = 2x, J = reverse 1x.
        f.actions.action(QStringLiteral("transport.shuttle_forward"))->trigger();
        f.actions.action(QStringLiteral("transport.shuttle_forward"))->trigger();
        QCOMPARE(source->engine()->rate(), 2.0);
        f.actions.action(QStringLiteral("transport.shuttle_reverse"))->trigger();
        QCOMPARE(source->engine()->rate(), -1.0);
        source->engine()->stop();
        // The Play and Play Reverse buttons (#105): the running direction's button pauses, the other
        // one turns around without a stop.
        PlaybackEngine* e = source->engine();
        e->pressPlayReverse();
        QCOMPARE(e->rate(), -1.0);
        e->pressPlay();
        QCOMPARE(e->rate(), 1.0);
        e->pressPlayReverse();
        QCOMPARE(e->rate(), -1.0);
        e->pressPlayReverse();
        QCOMPARE(e->rate(), 0.0);
        e->pressPlay();
        e->pressPlay();
        QCOMPARE(e->rate(), 0.0);
        QToolButton* reverse = source->findChild<QToolButton*>(QStringLiteral("ViewerButton_transport.shuttle_reverse"));
        QToolButton* forward = source->findChild<QToolButton*>(QStringLiteral("ViewerButton_transport.play_pause"));
        QVERIFY(reverse && forward);
        const auto face = [](const QToolButton* b) { return b->icon().pixmap(32, 32).toImage(); };
        const QImage stillReverse = face(reverse), stillForward = face(forward);
        reverse->click();
        QCOMPARE(e->rate(), -1.0);
        QVERIFY(face(reverse) != stillReverse); // Pause
        QCOMPARE(face(forward), stillForward);
        forward->click();
        QCOMPARE(e->rate(), 1.0);
        QCOMPARE(face(reverse), stillReverse);
        QVERIFY(face(forward) != stillForward);
        e->stop();
        // The loop toggle applies to every viewer's engine.
        f.actions.action(QStringLiteral("transport.loop"))->trigger();
        QVERIFY(source->engine()->loop());
        QVERIFY(f.engine->loop());
        f.actions.action(QStringLiteral("transport.loop"))->trigger();

        // Focus in a tagged widget (the timeline panel) targets the program viewer.
        auto* timelineStandIn = new QWidget;
        timelineStandIn->setFocusPolicy(Qt::StrongFocus);
        timelineStandIn->setProperty("kkProgramFocus", true);
        layout->addWidget(timelineStandIn);
        timelineStandIn->show();
        host.activateWindow(); // focus changes need an active window (xvfb has no WM)
        QVERIFY(QTest::qWaitForWindowActive(&host));
        timelineStandIn->clearFocus(); // activation may already have focused it
        source->activate();
        timelineStandIn->setFocus();
        QTRY_COMPARE(ViewerPanel::activeViewer(), program);

        // Full-screen viewer (Ctrl+F action): opens a picture-only program viewer.
        f.actions.action(QStringLiteral("view.fullscreen_viewer"))->trigger();
        QVERIFY(transport.isFullScreenViewerOpen());
        QTRY_VERIFY2(transport.targetEngine() == f.engine.get(),
            qPrintable(QStringLiteral("target viewer %1")
                           .arg(transport.targetViewer() ? transport.targetViewer()->objectName()
                                                         : QStringLiteral("none"))));
        f.actions.action(QStringLiteral("view.fullscreen_viewer"))->trigger();
        QTRY_VERIFY(!transport.isFullScreenViewerOpen());
    }

    /// F9 on the Edit page inserts the source viewer's marked range at the playhead.
    /// Polish round 2 (offline media): the timeline viewer says "Media Offline" with the clip
    /// name while the top clip at the playhead has no file; a solid there clears it; the
    /// source viewer says it for an offline source clip.
    void mediaOfflineNotice()
    {
        Fixture f;
        f.solidTimeline();
        MediaItem item;
        item.path = QStringLiteral("/nonexistent/moved.mp4");
        item.name = QStringLiteral("moved.mp4");
        item.info.valid = true;
        item.info.hasVideo = true;
        item.info.durationUs = 10'000'000;
        const QString id = f.project.mediaPool()->addItem(item);
        QVERIFY(f.project.mediaPool()->isOffline(id));
        ClipData clip;
        clip.kind = ClipKind::Media;
        clip.mediaId = id;
        clip.name = QStringLiteral("moved.mp4");
        clip.start = 200;
        clip.duration = 50;
        clip.sourceDurationUs = 10'000'000;
        f.project.beginEdit(QStringLiteral("place"));
        editops::overwriteClip(f.project.timeline()->mutableData(), {TrackType::Video, 0}, clip);
        f.project.endEdit();
        ViewerPanel program(ViewerPanel::Mode::Timeline, f.ctx);
        program.resize(480, 320);
        program.show();
        QVERIFY(QTest::qWaitForWindowExposed(&program));
        QVERIFY(program.offlineNotice());
        QVERIFY(!program.offlineNotice()->isVisible()); // the solid at frame 0
        f.project.timeline()->setPlayhead(220);
        QTRY_VERIFY(program.offlineNotice()->isVisible());
        QVERIFY(program.offlineNotice()->text().contains(QLatin1String("Media Offline")));
        QVERIFY(program.offlineNotice()->text().contains(QLatin1String("moved.mp4")));
        f.project.timeline()->setPlayhead(10);
        QTRY_VERIFY(!program.offlineNotice()->isVisible());
        ViewerPanel source(ViewerPanel::Mode::Source, f.ctx);
        source.show();
        source.setSourceMedia(id);
        source.updateOfflineNotice();
        QVERIFY(source.offlineNotice()->isVisible());
        // Round 2 audit C1: the viewers have a context menu of registry commands.
        std::unique_ptr<QMenu> menu(program.buildContextMenu(nullptr));
        QVERIFY(menu->actions().contains(f.actions.action(QStringLiteral("transport.play_pause"))));
        QVERIFY(menu->actions().contains(f.actions.action(QStringLiteral("mark.in"))));
        QVERIFY(menu->actions().contains(f.actions.action(QStringLiteral("clip.match_frame"))));
        std::unique_ptr<QMenu> sourceMenu(source.buildContextMenu(nullptr));
        QVERIFY(
            !sourceMenu->actions().contains(f.actions.action(QStringLiteral("clip.match_frame"))));
    }

    /// Polish round 2 (titles): with the on-screen controls on Transform, dragging in the
    /// timeline viewer moves the current clip (Position X / Y in timeline pixels), one undo
    /// step per drag; Shift keeps one axis.
    void onScreenTransformMovesTheClip()
    {
        Fixture f;
        f.solidTimeline(); // 320x180, a solid over frames 0..99 on V1
        const quint64 id = f.project.timeline()->data().videoTracks[0].clips[0].id;
        f.selection.setClips({id});
        ViewerPanel program(ViewerPanel::Mode::Timeline, f.ctx);
        program.resize(700, 500);
        program.show();
        QVERIFY(QTest::qWaitForWindowExposed(&program));
        TransformOverlay* overlay = program.transformOverlay();
        QVERIFY(overlay);
        QVERIFY(!overlay->isEditing()); // the controls are off
        f.actions.action(QStringLiteral("view.onscreen_transform"))->setChecked(true);
        QTRY_VERIFY(overlay->isEditing());
        const auto map = overlay->frameToWidget();
        QVERIFY(map);
        // Off the centre: the anchor cross there moves the anchor point (spec 24.11).
        const QPoint from = map->map(QPointF(130, 110)).toPoint();
        const QPoint to = map->map(QPointF(170, 90)).toPoint(); // +40 px right, 20 px up
        const int steps = f.project.undoStack()->count();
        QTest::mousePress(overlay, Qt::LeftButton, {}, from);
        QTest::mouseMove(overlay, (from + to) / 2);
        QTest::mouseMove(overlay, to);
        QTest::mouseRelease(overlay, Qt::LeftButton, {}, to);
        const ClipData* clip = editops::clipById(f.project.timeline()->data(), id);
        QVERIFY(std::abs(clip->transform.value(keys::PosX, 0) - 40) <= 2);
        QVERIFY(std::abs(clip->transform.value(keys::PosY, 0) + 20) <= 2);
        QCOMPARE(f.project.undoStack()->count(), steps + 1);
        QCOMPARE(f.project.undoStack()->undoText(), QStringLiteral("Move Clip"));
        // Shift: one axis only.
        QTest::mousePress(overlay, Qt::LeftButton, {}, from);
        QTest::mouseMove(overlay, to, 0);
        QMouseEvent move(QEvent::MouseMove, QPointF(to), overlay->mapToGlobal(QPointF(to)),
            Qt::NoButton, Qt::LeftButton, Qt::ShiftModifier);
        QCoreApplication::sendEvent(overlay, &move);
        QTest::mouseRelease(overlay, Qt::LeftButton, Qt::ShiftModifier, to);
        clip = editops::clipById(f.project.timeline()->data(), id);
        QVERIFY(std::abs(clip->transform.value(keys::PosX, 0) - 80) <= 3);
        QVERIFY(std::abs(clip->transform.value(keys::PosY, 0) + 20) <= 2); // unchanged
        // The Mask mode turns Transform off (one mode at a time).
        f.actions.action(QStringLiteral("view.onscreen_masks"))->setChecked(true);
        f.actions.action(QStringLiteral("view.onscreen_transform"))->setChecked(false);
        QTRY_VERIFY(!overlay->isEditing());
        f.actions.action(QStringLiteral("view.onscreen_masks"))->setChecked(false);
    }

    void insertMarkedSourceRange()
    {
        QString why;
        if (!test::ensureFixtures(&why)) {
            QSKIP(qPrintable(why));
        }
        Fixture f;
        f.project.newProject();
        kk::test::useClassicTimeline(f.project); // a 25 fps timeline
        const QString id
            = f.project.importMedia({test::fixture("h264_25fps.mp4")}).importedIds.value(0);
        QMainWindow window;
        auto* edit = new EditPage(f.ctx);
        EditPage& page = *edit;
        window.addActions(f.actions.actions());
        window.setCentralWidget(edit);
        window.resize(1600, 900);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        ViewerPanel* source = page.sourceViewer();
        source->setSourceMedia(id);
        source->sourcePlayer()->setMarks(50, 100); // 2 s .. 4 s of the clip
        f.actions.action(QStringLiteral("edit.insert"))->trigger();
        const TimelineData& tl = f.project.timeline()->data();
        QVERIFY(!tl.videoTracks.empty());
        QCOMPARE(int(tl.videoTracks[0].clips.size()), 1);
        const ClipData& clip = tl.videoTracks[0].clips[0];
        QCOMPARE(clip.mediaId, id);
        QCOMPARE(clip.sourceInUs, int64_t(2'000'000));
        QCOMPARE(clip.duration, int64_t(50)); // 2 s at the 25 fps timeline
        QVERIFY(!tl.audioTracks.empty() && !tl.audioTracks[0].clips.empty()); // linked audio
        // The program viewer now shows it (after the playhead moved to the end of the clip).
        QCOMPARE(f.project.timeline()->playhead(), int64_t(50));
    }

    /// Spec 24.27: what the viewer no longer shows stops playing. In single viewer mode the
    /// playing source clip stops when the one viewer switches to the timeline (Q, a timeline
    /// opened from the media pool, work in the timeline, the mode buttons) and the playing
    /// timeline stops when it switches to a clip; the stopped player keeps its position; dual
    /// mode keeps both viewers as they are.
    void singleViewerStopsWhatIsNotShown()
    {
        QString why;
        if (!test::ensureFixtures(&why)) {
            QSKIP(qPrintable(why));
        }
        Fixture f;
        f.solidTimeline();
        const QString id
            = f.project.importMedia({test::fixture("h264_25fps.mp4")}).importedIds.value(0);
        QMainWindow window;
        auto* edit = new EditPage(f.ctx);
        EditPage& page = *edit;
        window.addActions(f.actions.actions());
        window.setCentralWidget(edit);
        window.resize(1600, 900);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        page.setPanelVisible(PanelId::Inspector, true); // the layout this test was written for
        ViewerPanel* source = page.sourceViewer();
        ViewerPanel* program = page.timelineViewer();
        page.setSingleViewer(true);

        const auto playSource = [&] {
            emit page.mediaPool()->openInSourceViewer(id);
            QVERIFY(page.singleViewerShowsSource());
            source->engine()->seek(10);
            source->engine()->play();
            QVERIFY(source->engine()->isPlaying());
        };
        const auto expectSourceStopped = [&] {
            QVERIFY(!page.singleViewerShowsSource());
            QVERIFY(!source->engine()->isPlaying());
            QVERIFY(source->engine()->position() >= 10); // keeps its position
            QVERIFY(!program->isHidden());
        };

        // Q.
        playSource();
        QVERIFY(!QTest::currentTestFailed());
        f.actions.action(QStringLiteral("view.toggle_source_timeline"))->trigger();
        expectSourceStopped();
        QVERIFY(!QTest::currentTestFailed());
        // A timeline opened from the media pool (double click on it).
        playSource();
        QVERIFY(!QTest::currentTestFailed());
        emit page.mediaPool()->timelineOpened(f.project.timeline()->data().uid);
        expectSourceStopped();
        QVERIFY(!QTest::currentTestFailed());
        // Work in the timeline (its viewer becomes the active one).
        playSource();
        QVERIFY(!QTest::currentTestFailed());
        program->activate();
        expectSourceStopped();
        QVERIFY(!QTest::currentTestFailed());
        // The page's mode buttons: dual mode keeps the playing source, single shows one again.
        playSource();
        QVERIFY(!QTest::currentTestFailed());
        page.setSingleViewer(false);
        QVERIFY(source->engine()->isPlaying());
        page.timelineViewer()->activate();
        QVERIFY(source->engine()->isPlaying());
        page.setSingleViewer(true); // the timeline viewer is the active one: it stays
        expectSourceStopped();
        QVERIFY(!QTest::currentTestFailed());

        // The other way: the playing timeline stops when the viewer switches to a clip.
        program->activate();
        f.engine->seek(5);
        f.engine->play();
        QVERIFY(f.engine->isPlaying());
        emit page.mediaPool()->openInSourceViewer(id);
        QVERIFY(page.singleViewerShowsSource());
        QVERIFY(!f.engine->isPlaying());
        QVERIFY(f.engine->position() >= 5);
        // Back to the timeline: it shows the timeline playhead, nothing plays.
        f.actions.action(QStringLiteral("view.toggle_source_timeline"))->trigger();
        QVERIFY(!source->engine()->isPlaying());
        QVERIFY(!f.engine->isPlaying());
        QCOMPARE(f.project.timeline()->playhead(), f.engine->position());
    }

    /// Spec 24.27: switching the page stops the playing viewer of the page left (the Media and
    /// Cut pages have their own viewers), a minimised window does not.
    void pageSwitchStopsPlayingViewer()
    {
        QString why;
        if (!test::ensureFixtures(&why)) {
            QSKIP(qPrintable(why));
        }
        Fixture f;
        f.solidTimeline();
        const QString id
            = f.project.importMedia({test::fixture("h264_25fps.mp4")}).importedIds.value(0);
        QStackedWidget stack;
        auto* a = new ViewerPanel(ViewerPanel::Mode::Source, f.ctx);
        auto* b = new ViewerPanel(ViewerPanel::Mode::Timeline, f.ctx);
        stack.addWidget(a);
        stack.addWidget(b);
        stack.resize(640, 480);
        stack.show();
        QVERIFY(QTest::qWaitForWindowExposed(&stack));
        a->setSourceMedia(id);
        a->engine()->seek(10);
        a->engine()->play();
        QVERIFY(a->engine()->isPlaying());
        stack.setCurrentWidget(b);
        QVERIFY(!a->engine()->isPlaying());
        QVERIFY(a->engine()->position() >= 10);
        f.engine->play();
        stack.setCurrentWidget(a);
        QVERIFY(!f.engine->isPlaying());
    }
};

int main(int argc, char** argv)
{
    qputenv("KK_NO_AUDIO", "1"); // source players use the default output: keep the tests silent
    // Same GL set-up as main(): shared contexts let GL viewers draw compositor textures.
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    kk::render::applyGlApiFromEnvironment(); // desktop 3.3 core, or ES 3.0 with KK_GL_API=gles
    QApplication app(argc, argv);
    TestViewerPanel test;
    return QTest::qExec(&test, argc, argv);
}
#include "test_viewerpanel.moc"
