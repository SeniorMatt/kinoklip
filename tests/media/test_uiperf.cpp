// SPDX-License-Identifier: GPL-3.0-or-later
// Speed of what the user waits for on a big project (spec 379): save, open, one edit, switching
// timelines, the Media Pool, and how soon the pictures asked for last (the ones on screen after
// a fast scroll) are ready. Prints lines starting with UIPERF with the processor's name; only
// the order of the pictures is asserted, a shared CI machine is not steady enough for limits.
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/MediaUsage.h"
#include "core/Project.h"
#include "media/MediaCache.h"
#include "ui/mediapool/MediaPoolModel.h"

#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace kk;
using kk::media::MediaCache;

namespace {

QByteArray cpuName()
{
    QFile f(QStringLiteral("/proc/cpuinfo"));
    if (f.open(QIODevice::ReadOnly)) {
        for (const QByteArray& line : f.readAll().split('\n')) {
            if (line.startsWith("model name"))
                return line.mid(line.indexOf(':') + 2);
        }
    }
    return "unknown processor";
}

double ms(const QElapsedTimer& t)
{
    return double(t.nsecsElapsed()) / 1e6;
}

} // namespace

class TestUiPerf : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_uiperf"));
        QVERIFY(m_dir.isValid());
        qInfo("UIPERF processor: %s", cpuName().constData());
    }

    void bigProject()
    {
        constexpr int kItems = 2000, kTimelines = 4, kClips = 2000;
        Project project;
        QStringList media;
        for (int i = 0; i < kItems; ++i) {
            MediaItem item;
            item.path = m_dir.filePath(QStringLiteral("take %1.mp4").arg(i));
            QFile(item.path).open(QIODevice::WriteOnly);
            item.info.valid = item.info.hasVideo = item.info.hasAudio = true;
            item.info.width = 1920;
            item.info.height = 1080;
            item.info.durationUs = 60'000'000;
            media << project.mediaPool()->addItem(item);
        }
        QVector<quint64> uids {project.activeTimelineUid()};
        for (int t = 1; t < kTimelines; ++t)
            uids << project.createTimeline(QStringLiteral("Timeline %1").arg(t + 1));
        for (const quint64 uid : std::as_const(uids)) {
            QVERIFY(project.setActiveTimeline(uid));
            project.beginEdit(QStringLiteral("build"));
            TimelineData& d = project.timeline()->mutableData();
            for (int i = 0; i < kClips; ++i) {
                ClipData c;
                c.id = d.allocateId();
                c.kind = ClipKind::Media;
                c.mediaId = media[i % kItems];
                c.start = int64_t(i / 2) * 50;
                c.duration = 48;
                c.sourceDurationUs = 60'000'000;
                c.name = QStringLiteral("take %1").arg(i);
                auto& track = i % 2 ? d.audioTracks.front() : d.videoTracks.front();
                track.clips.push_back(c);
            }
            project.endEdit();
        }
        const QString path = m_dir.filePath(QStringLiteral("big.kkproj"));
        QElapsedTimer timer;
        QString error;

        timer.start();
        const Project::SaveSnapshot snapshot = project.captureSave();
        const double capture = ms(timer);
        timer.start();
        QVERIFY2(Project::writeSnapshot(snapshot, path, &error), qPrintable(error));
        qInfo("UIPERF save: snapshot %.1f ms, write %.0f ms (%.1f MB)", capture, ms(timer),
            double(QFile(path).size()) / 1e6);

        Project loaded;
        timer.start();
        QVERIFY2(loaded.load(path, &error), qPrintable(error));
        qInfo("UIPERF open: %.0f ms (%d timelines x %d clips, %d media)", ms(timer), kTimelines,
            kClips, kItems);
        for (const quint64 uid : std::as_const(uids))
            QVERIFY(*loaded.timelineData(uid) == *project.timelineData(uid));

        timer.start();
        for (int i = 0; i < 10; ++i)
            QVERIFY(loaded.setActiveTimeline(uids[i % kTimelines]));
        qInfo("UIPERF switch timeline: %.2f ms", ms(timer) / 10);

        timer.start();
        for (int i = 0; i < 10; ++i) {
            loaded.beginEdit(QStringLiteral("move"));
            loaded.timeline()->mutableData().videoTracks.front().clips[size_t(i)].duration = 40;
            loaded.endEdit();
        }
        qInfo("UIPERF one edit: %.2f ms", ms(timer) / 10);

        timer.start();
        usage::Counts counts;
        for (int i = 0; i < 10; ++i)
            counts = usage::compute(loaded);
        qInfo("UIPERF usage count: %.2f ms", ms(timer) / 10);
        QVERIFY(!counts.isEmpty());

        timer.start();
        MediaPoolModel model(&loaded);
        qInfo("UIPERF media pool model: %.1f ms (%d rows)", ms(timer), model.rowCount());
    }

    void newestPicturesFirst()
    {
        constexpr int kOld = 200, kNew = 12;
        MediaCache& cache = MediaCache::instance();
        cache.setCacheDirectory(m_dir.filePath(QStringLiteral("cache")));
        QImage picture(1280, 720, QImage::Format_RGB32);
        QPainter p(&picture);
        for (int x = 0; x < picture.width(); x += 3)
            p.fillRect(x, 0, 3, picture.height(), QColor::fromHsv(x % 360, 200, 40 + x % 200));
        p.end();
        const QString first = m_dir.filePath(QStringLiteral("still0.png"));
        QVERIFY(picture.save(first));
        QStringList paths {first};
        for (int i = 1; i < kOld + kNew; ++i) {
            paths << m_dir.filePath(QStringLiteral("still%1.png").arg(i));
            QVERIFY(QFile::copy(first, paths.back()));
        }
        const QSet<QString> newest(paths.begin() + kOld, paths.end());
        int oldDone = 0, newDone = 0;
        connect(&cache, &MediaCache::posterFrameReady, this, [&](const QString& path) {
            newest.contains(path) ? ++newDone : ++oldDone;
        });
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < kOld; ++i)
            QVERIFY(cache.posterFrame(paths[i], 90).isNull());
        QCoreApplication::processEvents(); // the view scrolled: a new repaint asks for others
        for (int i = kOld; i < kOld + kNew; ++i)
            QVERIFY(cache.posterFrame(paths[i], 90).isNull());
        QTRY_COMPARE_WITH_TIMEOUT(newDone, kNew, 60000);
        const double onScreen = ms(timer);
        const int before = oldDone;
        QTRY_COMPARE_WITH_TIMEOUT(oldDone, kOld, 120000);
        qInfo("UIPERF pictures: %d on screen ready after %.0f ms (%d scrolled-past ones first), "
              "all %d after %.0f ms",
            kNew, onScreen, before, kOld + kNew, ms(timer));
        cache.disconnect(this);
        if (qEnvironmentVariableIsEmpty("KK_PERF_BASELINE"))
            QVERIFY(before < kOld / 2);
    }
};

QTEST_MAIN(TestUiPerf)

#include "test_uiperf.moc"
