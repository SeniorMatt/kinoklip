// SPDX-License-Identifier: GPL-3.0-or-later
// Colour strip and pitch colours on the timeline (behaviour spec 332, 333): off changes
// nothing; the colours follow trim, speed and reverse.
#include "TimelineTestUtils.h"
#include "core/EditBehaviour.h"
#include "core/MediaPool.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineWidget.h"

#include <QCoreApplication>
#include <QTest>

using namespace kk;
using namespace kk::test;
using namespace kk::timelinemetrics;
namespace ops = kk::editops;

namespace {

/// The source is red for its first 5 s and blue after.
std::shared_ptr<const media::ColorStripData> redBlue()
{
    static const auto data = [] {
        auto d = std::make_shared<media::ColorStripData>();
        d->timesUs = {0, 4'999'000, 5'000'000, 10'000'000};
        d->colors = {qRgb(255, 0, 0), qRgb(255, 0, 0), qRgb(0, 0, 255), qRgb(0, 0, 255)};
        return d;
    }();
    return data;
}

struct View
{
    TimelineFixture f;
    TimelineController c {f.ctx};
    TimelineWidget w {f.ctx, &c};
    QString media;
    View()
    {
        MediaItem item;
        // Any existing file, so the item is online; the providers are fakes.
        item.path = QCoreApplication::applicationFilePath();
        item.name = QStringLiteral("clip.mp4");
        item.info.valid = true;
        item.info.hasVideo = true;
        item.info.durationUs = 10'000'000;
        item.info.width = 1920;
        item.info.height = 1080;
        media = f.project.mediaPool()->addItem(item);
        c.connectActions();
        w.setThumbnailProvider({});
        w.setWaveformProvider([](const QString&, double, double, int n, float* peaks, float* rms) {
            std::fill(peaks, peaks + n, 0.8f);
            std::fill(rms, rms + n, 0.5f);
            return true;
        });
        // Bass only.
        w.setWaveBandsProvider(
            [](const QString&, double, double, int n, float* low, float* mid, float* high) {
                std::fill(low, low + n, 0.5f);
                std::fill(mid, mid + n, 0.0f);
                std::fill(high, high + n, 0.0f);
                return true;
            });
        w.setColorStripProvider([](const QString&) { return redBlue(); });
        w.resize(1200, 500);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.setPixelsPerFrame(4.0, kHeaderWidth);
        w.scrollToFrame(0);
    }
    void put(TrackRef ref, double speed, int64_t sourceInUs)
    {
        ClipData clip;
        clip.kind = ClipKind::Media;
        clip.mediaId = media;
        clip.name = QStringLiteral("clip");
        clip.start = 0;
        clip.duration = 100; // 400 px
        clip.sourceInUs = sourceInUs;
        clip.sourceDurationUs = 10'000'000;
        clip.speed = speed;
        f.project.beginEdit(QStringLiteral("setup"));
        ops::overwriteClip(f.data(), ref, clip);
        f.project.endEdit();
    }
    QImage shot() { return w.viewport()->grab().toImage(); }
};

int count(const QImage& image, QRgb color)
{
    int n = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            n += image.pixel(x, y) == color;
    return n;
}

/// Mean x of the pixels of @p color, -1 without any.
double meanX(const QImage& image, QRgb color)
{
    double sum = 0;
    int n = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (image.pixel(x, y) == color) {
                sum += x;
                ++n;
            }
    return n ? sum / n : -1;
}

constexpr QRgb kRed = qRgb(255, 0, 0);
constexpr QRgb kBlue = qRgb(0, 0, 255);

} // namespace

class TestClipOverviewPaint : public QObject
{
    Q_OBJECT

private slots:
    void stripIsDrawnOnlyWhenOn()
    {
        View v;
        v.put({TrackType::Video, 0}, 1.0, 0);
        QVERIFY(!v.w.showColorStrip());
        const QImage before = v.shot();
        QCOMPARE(count(before, kRed), 0);
        QCOMPARE(count(before, kBlue), 0);
        v.w.setShowColorStrip(true);
        QVERIFY(count(v.shot(), kRed) > 100);
        v.w.setShowColorStrip(false);
        const QImage after = v.shot();
        QCOMPARE(count(after, kRed), 0);
#ifndef Q_OS_MACOS // its scroll bars fade away by themselves meanwhile
        QCOMPARE(after, before);
#endif
    }

    void stripFollowsTrimSpeedAndReverse()
    {
        const double fps = View().f.data().fps.toDouble();
        const double clipSeconds = 100 / fps;
        QVERIFY(clipSeconds > 3 && clipSeconds < 5);
        auto colors = [](double speed, int64_t inUs, int* red, int* blue, double* redX,
                          double* blueX) {
            View v;
            v.put({TrackType::Video, 0}, speed, inUs);
            v.w.setShowColorStrip(true);
            const QImage image = v.shot();
            *red = count(image, kRed);
            *blue = count(image, kBlue);
            *redX = meanX(image, kRed);
            *blueX = meanX(image, kBlue);
        };
        int red = 0, blue = 0;
        double redX = 0, blueX = 0;
        colors(1.0, 0, &red, &blue, &redX, &blueX); // the first seconds: all red
        QVERIFY(red > 100);
        QCOMPARE(blue, 0);
        colors(1.0, 6'000'000, &red, &blue, &redX, &blueX); // trimmed into the blue part
        QCOMPARE(red, 0);
        QVERIFY(blue > 100);
        colors(2.0, 1'000'000, &red, &blue, &redX, &blueX); // fast: red, then blue
        QVERIFY(red > 100 && blue > 100);
        QVERIFY(redX < blueX);
        colors(-2.0, 9'000'000, &red, &blue, &redX, &blueX); // reversed: blue, then red
        QVERIFY(red > 100 && blue > 100);
        QVERIFY(blueX < redX);
    }

    void pitchColorsOnlyWhenOn()
    {
        View v;
        v.put({TrackType::Audio, 0}, 1.0, 0);
        const QRgb bass = qRgb(0xff, 0x5c, 0x4d);
        QVERIFY(!v.w.pitchColors());
        const QImage before = v.shot();
        QCOMPARE(count(before, bass), 0);
        v.w.setPitchColors(true);
        const QImage on = v.shot();
        QVERIFY(count(on, bass) > 1000);
        QCOMPARE(count(on, qRgb(0x55, 0xc4, 0xff)), 0);
        v.w.setPitchColors(false);
        const QImage after = v.shot();
        QCOMPARE(count(after, bass), 0);
#ifndef Q_OS_MACOS // its scroll bars fade away by themselves meanwhile
        QCOMPARE(after, before);
#endif
    }
};

QTEST_MAIN(TestClipOverviewPaint)
#include "test_clipoverviewpaint.moc"
