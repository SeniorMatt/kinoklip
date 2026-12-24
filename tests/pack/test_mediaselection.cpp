// SPDX-License-Identifier: GPL-3.0-or-later
// test_mediaselection — "only used media" and "trim used media" (spec 378): which media a
// project document needs, cutting files without recoding (the same pictures at the same
// timeline places), cancelling and a full disk.
#include "core/Serialization.h"
#include "core/TimelineData.h"
#include "media/MediaInfo.h"
#include "media/StreamTrim.h"
#include "media/VideoDecoder.h"
#include "pack/MediaSelection.h"
#include "pack/ProjectArchive.h"

#include "../media/MediaTestUtil.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/resource.h>
#endif

using namespace kk;
using namespace kk::pack;

namespace {

const Rational kFps {25, 1};

QJsonObject fileItem(const QString& id, const QString& path)
{
    return {{QStringLiteral("id"), id}, {QStringLiteral("name"), QFileInfo(path).fileName()},
        {QStringLiteral("path"), path},
        {QStringLiteral("info"), serialization::mediaInfoToJson(media::probe(path))}};
}

ClipData clip(quint64 id, const QString& media, int64_t start, int64_t duration, int64_t inUs,
    double speed = 1.0)
{
    ClipData c;
    c.id = id;
    c.mediaId = media;
    c.start = start;
    c.duration = duration;
    c.sourceInUs = inUs;
    c.sourceDurationUs = 10'000'000;
    c.speed = speed;
    return c;
}

TimelineData timeline(quint64 uid, const std::vector<ClipData>& clips)
{
    TimelineData t;
    t.uid = uid;
    t.name = QStringLiteral("Timeline %1").arg(uid);
    t.fps = kFps;
    TrackData track;
    track.id = 100;
    track.clips = clips;
    t.videoTracks.push_back(track);
    t.nextId = 200;
    return t;
}

QJsonObject document(const QJsonArray& items, const std::vector<TimelineData>& timelines)
{
    QJsonArray all;
    QJsonArray pool = items;
    for (const TimelineData& t : timelines) {
        all.append(serialization::timelineToJson(t));
        pool.append(QJsonObject {{QStringLiteral("id"), QStringLiteral("t%1").arg(t.uid)},
            {QStringLiteral("kind"), QStringLiteral("timeline")},
            {QStringLiteral("timelineUid"), qint64(t.uid)}, {QStringLiteral("name"), t.name}});
    }
    return {{QStringLiteral("mediaPool"), QJsonObject {{QStringLiteral("items"), pool}}},
        {QStringLiteral("timelines"), all}};
}

QStringList itemIds(const QJsonObject& root)
{
    QStringList ids;
    for (const QJsonValue& v : root.value(QStringLiteral("mediaPool"))
             .toObject().value(QStringLiteral("items")).toArray())
        ids.append(v.toObject().value(QStringLiteral("id")).toString());
    return ids;
}

/// Every picture of [fromUs, toUs] of @p source is in @p cut at the moved time.
void comparePictures(const QString& source, const QString& cut, int64_t offsetUs, int64_t fromUs,
    int64_t toUs, int64_t stepUs)
{
    media::VideoDecoder a;
    media::VideoDecoder b;
    QVERIFY(a.open(source));
    QVERIFY(b.open(cut));
    for (int64_t t = fromUs; t <= toUs; t += stepUs) {
        const QImage x = a.frameAt(t);
        const QImage y = b.frameAt(t - offsetUs);
        QVERIFY(!x.isNull());
        QVERIFY2(x == y, qPrintable(QStringLiteral("picture at %1 us differs").arg(t)));
    }
}

} // namespace

class TestMediaSelection : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;

private Q_SLOTS:
    void initTestCase()
    {
        QString why;
        if (!test::ensureFixtures(&why))
            QSKIP(qPrintable(why));
        QVERIFY(m_dir.isValid());
    }

    void trimKeepsThePictures_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<qint64>("from");
        QTest::addColumn<qint64>("to");
        QTest::newRow("h264 long GOP") << "h264_25fps.mp4" << qint64(5'000'000) << qint64(7'000'000);
        QTest::newRow("29.97") << "h264_2997.mp4" << qint64(3'200'000) << qint64(4'500'000);
        QTest::newRow("variable frame rate") << "vfr_odd.mp4" << qint64(2'000'000)
                                             << qint64(3'000'000);
    }

    void trimKeepsThePictures()
    {
        QFETCH(QString, name);
        QFETCH(qint64, from);
        QFETCH(qint64, to);
        const QString source = test::fixture(name.toLatin1().constData());
        const QString cut = m_dir.filePath(QStringLiteral("cut_") + name);
        const media::TrimResult r = media::trimFile(source, cut, from, to);
        if (r.status == media::TrimResult::Status::WholeFile && name.startsWith("vfr"))
            QSKIP(qPrintable(r.reason)); // one key frame only
        QVERIFY2(r.status == media::TrimResult::Status::Trimmed, qPrintable(r.reason));
        QVERIFY(r.offsetUs > 0);
        QVERIFY(r.offsetUs <= from);
        QVERIFY(QFileInfo(cut).size() < QFileInfo(source).size());
        QCOMPARE(media::probe(cut).audioTrackCount(), media::probe(source).audioTrackCount());
        comparePictures(source, cut, r.offsetUs, from, to, 20'000);
    }

    void cancelLeavesNothing()
    {
        const QString cut = m_dir.filePath(QStringLiteral("cancelled.mp4"));
        const media::TrimResult r = media::trimFile(test::fixture("h264_25fps.mp4"), cut, 1'000'000,
            9'000'000, [](double) { return false; });
        QCOMPARE(r.status, media::TrimResult::Status::Cancelled);
        QVERIFY(!QFileInfo::exists(cut));
    }

    void usedOnlyFollowsNestedTimelinesAndCompositions()
    {
        const QString a = test::fixture("h264_25fps.mp4");
        const QJsonArray items {fileItem("a", a), fileItem("b", a), fileItem("c", a),
            fileItem("d", a)};
        ClipData nested = clip(2, {}, 50, 25, 0);
        nested.kind = ClipKind::Nested;
        nested.nestedUid = 2;
        ClipData first = clip(1, "a", 0, 50, 4'000'000);
        CompNode in;
        in.id = 1;
        in.type = QStringLiteral("media_in");
        in.mediaId = QStringLiteral("d");
        first.composition = Composition {};
        first.composition->nodes.append(in);
        const QJsonObject root = document(
            items, {timeline(1, {first, nested}), timeline(2, {clip(1, "b", 0, 25, 1'000'000)})});

        SelectionOptions options;
        options.usedOnly = true;
        const Selection all = analyzeSelection(root, options);
        QVERIFY(all.uses.value("a").used);
        QVERIFY(all.uses.value("b").used);
        QVERIFY(!all.uses.value("c").used);
        QVERIFY(all.uses.value("d").used);
        QVERIFY(!all.uses.value("d").wholeReason.isEmpty());
        QVERIFY(all.uses.value("a").fromUs <= 4'000'000 - 24 * 40'000);
        QVERIFY(all.uses.value("a").toUs >= 4'000'000 + 49 * 40'000 + 24 * 40'000);

        const PreparedMedia prepared = prepareMedia(
            QJsonDocument(root).toJson(), m_dir.path(), options, m_dir.filePath("stage1"));
        QCOMPARE(prepared.status, Status::Ok);
        QCOMPARE(prepared.removed, 1);
        QCOMPARE(itemIds(QJsonDocument::fromJson(prepared.json).object()),
            QStringList({"a", "b", "d", "t1", "t2"}));

        options.timelines = {2};
        const Selection second = analyzeSelection(root, options);
        QCOMPARE(second.inScope, QSet<QString>({QStringLiteral("b")}));
    }

    void trimmedArchiveShowsTheSameFrames()
    {
        const QString source = test::fixture("h264_25fps.mp4");
        // Forwards, and backwards at double speed, from one file.
        const std::vector<ClipData> clips {
            clip(1, "a", 0, 25, 6'000'000), clip(2, "a", 25, 10, 7'500'000, -2.0)};
        const QJsonObject root
            = document({fileItem("a", source)}, {timeline(1, clips)});
        ArchiveOptions options;
        options.selection.trim = true;
        options.selection.handleFrames = 5;
        const QString folder = m_dir.filePath("trimmed.dra");
        const ArchiveResult result = exportArchive(
            QJsonDocument(root).toJson(), m_dir.path(), "p", folder, options);
        QVERIFY2(result.status == Status::Ok, qPrintable(result.error));
        QCOMPARE(result.trimmedMedia, 1);
        QFile project(result.projectFile);
        QVERIFY(project.open(QIODevice::ReadOnly));
        const QJsonObject stored = QJsonDocument::fromJson(project.readAll()).object();
        const QString cut = QDir(folder).filePath(stored.value("mediaPool").toObject()
                .value("items").toArray().at(0).toObject().value("relativePath").toString());
        QVERIFY(QFileInfo(cut).size() < QFileInfo(source).size());
        TimelineData after;
        QString error;
        QVERIFY(serialization::timelineFromJson(
            stored.value("timelines").toArray().at(0).toObject(), after, &error));
        media::VideoDecoder a;
        media::VideoDecoder b;
        QVERIFY(a.open(source));
        QVERIFY(b.open(cut));
        for (size_t i = 0; i < clips.size(); ++i) {
            const ClipData& now = after.videoTracks[0].clips[i];
            for (int64_t f = clips[i].start; f < clips[i].end(); ++f)
                QVERIFY2(a.frameAt(clips[i].sourceTimeUsAt(f, kFps))
                        == b.frameAt(now.sourceTimeUsAt(f, kFps)),
                    qPrintable(QStringLiteral("frame %1").arg(f)));
        }
        // No staging folder stays behind.
        QVERIFY(QDir(m_dir.path()).entryList({"trimmed.dra.cut-*"}, QDir::Dirs).isEmpty());

        // Cancelled: neither the archive nor the staging folder.
        const QString cancelled = m_dir.filePath("cancelled.dra");
        const ArchiveResult stopped = exportArchive(QJsonDocument(root).toJson(), m_dir.path(),
            "p", cancelled, options, [](qint64, qint64) { return false; });
        QCOMPARE(stopped.status, Status::Cancelled);
        QVERIFY(QDir(m_dir.path()).entryList({"cancelled.dra*"}, QDir::Dirs).isEmpty());

#ifdef Q_OS_LINUX
        // A full disk (no file may grow past 64 KiB): a message, nothing half-made.
        std::signal(SIGXFSZ, SIG_IGN);
        rlimit old {};
        QCOMPARE(getrlimit(RLIMIT_FSIZE, &old), 0);
        rlimit small = old;
        small.rlim_cur = 64 * 1024;
        QCOMPARE(setrlimit(RLIMIT_FSIZE, &small), 0);
        const QString full = m_dir.filePath("full.dra");
        const ArchiveResult failed = exportArchive(
            QJsonDocument(root).toJson(), m_dir.path(), "p", full, options);
        QCOMPARE(setrlimit(RLIMIT_FSIZE, &old), 0);
        QCOMPARE(failed.status, Status::Failed);
        QVERIFY(!failed.error.isEmpty());
        QVERIFY(QDir(m_dir.path()).entryList({"full.dra*"}, QDir::Dirs).isEmpty());
        QVERIFY(QFileInfo(source).isFile());
#endif
    }
};

QTEST_MAIN(TestMediaSelection)
#include "test_mediaselection.moc"
