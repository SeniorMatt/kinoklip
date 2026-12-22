// SPDX-License-Identifier: GPL-3.0-or-later
// Colour strip data and waveform bands (behaviour spec 332, 333).
#include "media/ColorStripData.h"
#include "media/MediaCache.h"
#include "media/WaveformData.h"

#include <QDataStream>
#include <QFile>
#include <QPainter>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <numbers>

using namespace kk::media;

namespace {

/// One second of a mono 16 bit 48 kHz sine at half of full scale.
void writeSine(const QString& path, double hz)
{
    constexpr int kRate = 48000;
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(36 + kRate * 2);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(kRate) << quint32(kRate * 2)
        << quint16(2) << quint16(16);
    out.writeRawData("data", 4);
    out << quint32(kRate * 2);
    for (int i = 0; i < kRate; ++i)
        out << qint16(std::lround(16000 * std::sin(2 * std::numbers::pi * hz * i / kRate)));
}

QImage picture(QColor ground)
{
    QImage image(64, 36, QImage::Format_ARGB32);
    image.fill(ground);
    return image;
}

bool closeTo(QRgb c, QRgb want, int off = 24)
{
    return std::abs(qRed(c) - qRed(want)) <= off && std::abs(qGreen(c) - qGreen(want)) <= off
        && std::abs(qBlue(c) - qBlue(want)) <= off;
}

} // namespace

class TestClipOverview : public QObject
{
    Q_OBJECT

private slots:
    void smallSaturatedObjectWinsOverGrey()
    {
        QImage image = picture(QColor(120, 120, 120));
        QPainter(&image).fillRect(10, 10, 16, 10, QColor(220, 20, 20)); // 7 % of the picture
        QVERIFY(closeTo(prominentColor(image), qRgb(220, 20, 20)));
    }

    void skyAndGrassDoNotMixIntoMud()
    {
        QImage image = picture(QColor(90, 160, 235));
        QPainter(&image).fillRect(0, 24, 64, 12, QColor(60, 150, 40));
        QVERIFY(closeTo(prominentColor(image), qRgb(90, 160, 235)));
    }

    void blackStaysBlack()
    {
        QCOMPARE(prominentColor(picture(Qt::black)), qRgb(0, 0, 0));
        QCOMPARE(prominentColor(QImage()), qRgb(0, 0, 0));
    }

    void colorsAreInterpolatedAndKept()
    {
        ColorStripData data;
        data.timesUs = {0, 1'000'000};
        data.colors = {qRgb(0, 0, 0), qRgb(200, 100, 0)};
        QCOMPARE(data.colorAt(-5), qRgb(0, 0, 0));
        QCOMPARE(data.colorAt(500'000), qRgb(100, 50, 0));
        QCOMPARE(data.colorAt(9'000'000), qRgb(200, 100, 0));
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("c.kkcs"));
        QVERIFY(saveColorStrip(data, file));
        const auto back = loadColorStrip(file);
        QVERIFY(back);
        QCOMPARE(back->timesUs, data.timesUs);
        QCOMPARE(back->colors, data.colors);
        QFile cut(file);
        QVERIFY(cut.resize(cut.size() - 3));
        QVERIFY(!loadColorStrip(file));
    }

    /// Red then blue with a single keyframe: the extra frames find the change.
    void fileWithOneKeyframeIsSampled()
    {
        const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
        if (ffmpeg.isEmpty())
            QSKIP("ffmpeg CLI not found");
        QTemporaryDir dir;
        const QString video = dir.filePath(QStringLiteral("two.mp4"));
        QProcess process;
        process.start(ffmpeg,
            {"-v", "error", "-f", "lavfi", "-i", "color=c=red:s=160x90:r=10:d=20", "-f", "lavfi",
                "-i", "color=c=blue:s=160x90:r=10:d=20", "-filter_complex",
                "[0:v][1:v]concat=n=2:v=1:a=0", "-c:v", "mpeg4", "-g", "600", "-sc_threshold",
                "1000000000", video});
        QVERIFY(process.waitForFinished(60000));
        QCOMPARE(process.exitCode(), 0);
        const auto data = computeColorStrip(video);
        QVERIFY(data);
        QVERIFY(data->size() >= 4);
        QVERIFY2(data->size() <= 42, qPrintable(QString::number(data->size())));
        QVERIFY(closeTo(data->colorAt(2'000'000), qRgb(255, 0, 0), 40));
        QVERIFY(closeTo(data->colorAt(35'000'000), qRgb(0, 0, 255), 40));
        QVERIFY(!computeColorStrip(video, [] { return false; }));

        // Through the cache: delivered later, and read back from disk.
        MediaCache& cache = MediaCache::instance();
        cache.setCacheDirectory(dir.filePath(QStringLiteral("cache")));
        QSignalSpy spy(&cache, &MediaCache::colorStripReady);
        QVERIFY(!cache.colorStrip(video));
        QTRY_VERIFY_WITH_TIMEOUT(cache.colorStrip(video) && !spy.isEmpty(), 60000);
        QTRY_COMPARE_WITH_TIMEOUT(cache.colorStrip(video)->colors, data->colors, 60000);
        cache.clearMemoryCache();
        QVERIFY(!cache.colorStrip(video));
        QTRY_VERIFY_WITH_TIMEOUT(cache.colorStrip(video) != nullptr, 60000);
    }

    void stillHasOneColor()
    {
        QTemporaryDir dir;
        const QString still = dir.filePath(QStringLiteral("still.png"));
        QVERIFY(picture(QColor(30, 200, 60)).save(still));
        const auto data = computeColorStrip(still);
        QVERIFY(data);
        QCOMPARE(data->size(), 1);
        QVERIFY(closeTo(data->colors[0], qRgb(30, 200, 60)));
    }

    void bandsSeparateTones_data()
    {
        QTest::addColumn<double>("hz");
        QTest::addColumn<int>("band");
        QTest::newRow("60 Hz") << 60.0 << 0;
        QTest::newRow("1 kHz") << 1000.0 << 1;
        QTest::newRow("8 kHz") << 8000.0 << 2;
    }

    void bandsSeparateTones()
    {
        QFETCH(double, hz);
        QFETCH(int, band);
        QTemporaryDir dir;
        const QString wav = dir.filePath(QStringLiteral("tone.wav"));
        writeSine(wav, hz);
        const auto data = computeWaveform(wav);
        QVERIFY(data);
        QVERIFY(data->hasBands());
        const WaveformBands b = data->bandRange(100'000, 900'000);
        const float v[3] = {b.low, b.mid, b.high};
        const float rms = 16000.0f / 32768.0f / std::sqrt(2.0f);
        QVERIFY2(v[band] > 0.8f * rms && v[band] < 1.1f * rms, qPrintable(QString::number(v[band])));
        for (int i = 0; i < 3; ++i) {
            if (i != band)
                QVERIFY2(v[i] < 0.3f * v[band], qPrintable(QString::number(v[i])));
        }
        // One block, a narrow range and the whole tone agree (the summary levels).
        const WaveformBands one = data->bandRange(500'000, 505'000);
        const WaveformBands narrow = data->bandRange(500'000, 501'000);
        const float o[3] = {one.low, one.mid, one.high};
        const float n[3] = {narrow.low, narrow.mid, narrow.high};
        QVERIFY(std::abs(o[band] - v[band]) < 0.15f * rms);
        QVERIFY(std::abs(n[band] - v[band]) < 0.15f * rms);

        const QString file = dir.filePath(QStringLiteral("w.cwwf"));
        QVERIFY(saveWaveform(*data, file));
        const auto back = loadWaveform(file);
        QVERIFY(back);
        QCOMPARE(back->bandLow, data->bandLow);
        QCOMPARE(back->bandMid, data->bandMid);
        QCOMPARE(back->bandHigh, data->bandHigh);
        QCOMPARE(back->bandRange(0, 1'000'000).high, data->bandRange(0, 1'000'000).high);
    }

    /// A file of the previous format is computed again, not misread.
    void oldWaveformFileIsRefused()
    {
        QTemporaryDir dir;
        QFile file(dir.filePath(QStringLiteral("old.cwwf")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QDataStream out(&file);
        out.setVersion(QDataStream::Qt_6_4);
        const QVector<qint16> v(10, 100);
        out << quint32(0x43575746) << quint32(2) << qint32(200) << v << v << v << v << v << v;
        file.close();
        QVERIFY(!loadWaveform(file.fileName()));
    }
};

QTEST_GUILESS_MAIN(TestClipOverview)
#include "test_clipoverview.moc"
