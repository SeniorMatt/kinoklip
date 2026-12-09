// SPDX-License-Identifier: GPL-3.0-or-later
// Scene cut detection: the score maths and the cuts found in a clip made of three shots.
#include "media/SceneDetect.h"

#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace kk::media::scenedetect;

class TestSceneDetect : public QObject
{
    Q_OBJECT
private slots:
    void aHardCutScoresHighAndAFlashOrPanScoresLow()
    {
        QVERIFY(sceneScore(90.0, 1.0) > 0.85); // the picture jumps
        QVERIFY(sceneScore(2.0, 90.0) < 0.05); // the frame after a cut
        QVERIFY(sceneScore(40.0, 38.0) < 0.05); // a steady fast pan: high difference, no jump
        QCOMPARE(sceneScore(500.0, 0.0), 1.0); // limited to 1
    }

    void cutsRespectTheThresholdAndTheMinimumGap()
    {
        const QVector<double> scores {0.0, 0.5, 0.6, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.9, 0.1};
        QCOMPARE(cutsFromScores(scores, 0.3, 6), (QVector<int> {1, 9}));
        QCOMPARE(cutsFromScores(scores, 0.3, 1), (QVector<int> {1, 2, 9}));
        QCOMPARE(cutsFromScores(scores, 0.7, 6), (QVector<int> {9}));
        QVERIFY(cutsFromScores({}, 0.3).isEmpty());
    }

    void findsTheShotsOfAClip()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty())
            QSKIP("ffmpeg CLI not found; cannot make the test clip");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("shots.mp4"));
        QProcess ff;
        ff.start(QStringLiteral("ffmpeg"),
            {"-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
                "color=c=red:s=160x90:r=25:d=1", "-f", "lavfi", "-i",
                "testsrc2=s=160x90:r=25:d=1", "-f", "lavfi", "-i", "color=c=blue:s=160x90:r=25:d=1",
                "-filter_complex", "[0][1][2]concat=n=3:v=1:a=0", "-c:v", "libx264", "-g", "50",
                "-pix_fmt", "yuv420p", path});
        QVERIFY(ff.waitForFinished(60000) && ff.exitCode() == 0);
        const QVector<int64_t> cuts = detectCuts(path, 0, 3'000'000);
        QCOMPARE(cuts.size(), 2);
        QVERIFY(std::abs(cuts[0] - 1'000'000) <= 40'000);
        QVERIFY(std::abs(cuts[1] - 2'000'000) <= 40'000);
        // A range inside the second shot has no cut; a stop request ends the search.
        QVERIFY(detectCuts(path, 1'100'000, 1'900'000).isEmpty());
        QVERIFY(detectCuts(path, 0, 3'000'000, kDefaultThreshold, [] { return true; }).isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestSceneDetect)
#include "test_scenedetect.moc"
