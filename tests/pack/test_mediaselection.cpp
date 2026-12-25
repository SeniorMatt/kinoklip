// SPDX-License-Identifier: GPL-3.0-or-later
// test_mediaselection — "only used media" and "trim used media" (spec 378): which media a
// project document needs, cutting files without recoding (the same pictures at the same
// timeline places), cancelling and a full disk.
#include "core/Serialization.h"
#include "core/TimelineData.h"
#include "export/MediaTransfer.h"
#include "media/MediaInfo.h"
#include "media/StreamTrim.h"
#include "media/VideoDecoder.h"
#include "pack/MediaSelection.h"
#include "pack/ProjectArchive.h"
#include "pack/ProjectPackage.h"

#include "../media/MediaTestUtil.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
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
        QString source = test::fixture(name.toLatin1().constData());
        if (name.startsWith("vfr")) {
            // The fixture has one key frame: the same pictures and times with one every 10.
            const QString keyed = m_dir.filePath("vfr_keys.mp4");
            QCOMPARE(QProcess::execute(QStringLiteral("ffmpeg"),
                         {"-v", "error", "-y", "-i", source, "-c:v", "libx264", "-preset",
                             "veryfast", "-g", "10", "-fps_mode", "passthrough", keyed}),
                0);
            source = keyed;
        }
        const QString cut = m_dir.filePath(QStringLiteral("cut_") + name);
        const media::TrimResult r = media::trimFile(source, cut, from, to);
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

    // A subclip and its file: an archive and Media Management cut to what is used, the
    // limits move with the cut and the clips show the same frames.
    void trimmedSubclipsShowTheSameFrames_data()
    {
        QTest::addColumn<bool>("archive");
        QTest::newRow("archive") << true;
        QTest::newRow("media management") << false;
    }

    void trimmedSubclipsShowTheSameFrames()
    {
        QFETCH(bool, archive);
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("src"));
        const QString source = dir.filePath("src/clip.mp4");
        QVERIFY(QFile::copy(test::fixture("h264_25fps.mp4"), source));
        QJsonObject sub = fileItem("s", source);
        sub.insert(QStringLiteral("subInUs"), 5'000'000);
        sub.insert(QStringLiteral("subOutUs"), 9'000'000);
        ClipData used = clip(1, "s", 0, 25, 6'000'000);
        used.sourceStartUs = 5'000'000;
        used.sourceDurationUs = 9'000'000;
        const QJsonObject root = document({fileItem("a", source), sub}, {timeline(1, {used})});
        const QByteArray json = QJsonDocument(root).toJson();

        SelectionOptions selection;
        selection.usedOnly = true;
        selection.trim = true;
        selection.handleFrames = 5;
        QJsonObject stored;
        QString cut;
        if (archive) {
            ArchiveOptions options;
            options.selection = selection;
            const ArchiveResult result = exportArchive(
                json, dir.path(), "p", dir.filePath("p.dra"), options);
            QVERIFY2(result.status == Status::Ok, qPrintable(result.error));
            QCOMPARE(result.trimmedMedia, 1);
            QFile project(result.projectFile);
            QVERIFY(project.open(QIODevice::ReadOnly));
            stored = QJsonDocument::fromJson(project.readAll()).object();
            cut = QDir(dir.filePath("p.dra")).filePath(stored.value("mediaPool").toObject()
                    .value("items").toArray().at(0).toObject().value("relativePath").toString());
        } else {
            transfer::Options options;
            options.relink = true;
            options.selection = selection;
            options.folder = dir.filePath("moved");
            const transfer::Result result = transfer::run(json, dir.path(), options);
            QVERIFY2(result.status == Status::Ok, qPrintable(result.error));
            stored = QJsonDocument::fromJson(result.json).object();
            cut = stored.value("mediaPool").toObject().value("items").toArray().at(0)
                      .toObject().value("path").toString();
            if (QFileInfo(cut).isRelative())
                cut = dir.filePath(cut);
        }
        const QJsonArray items = stored.value("mediaPool").toObject().value("items").toArray();
        const QJsonObject kept = items.at(0).toObject();
        QCOMPARE(kept.value("id").toString(), QStringLiteral("s")); // the unused file is gone
        QVERIFY(QFileInfo(cut).size() < QFileInfo(source).size());
        TimelineData after;
        QString error;
        QVERIFY(serialization::timelineFromJson(
            stored.value("timelines").toArray().at(0).toObject(), after, &error));
        const ClipData& now = after.videoTracks[0].clips[0];
        const qint64 offset = used.sourceInUs - now.sourceInUs;
        QVERIFY(offset > 0);
        QCOMPARE(now.sourceStartUs, std::max<qint64>(0, 5'000'000 - offset));
        QVERIFY(now.sourceDurationUs <= 9'000'000 - offset);
        QCOMPARE(kept.value("subInUs").toInteger(), now.sourceStartUs);
        QVERIFY(kept.value("subOutUs").toInteger() > now.sourceInUs);
        media::VideoDecoder a;
        media::VideoDecoder b;
        QVERIFY(a.open(source));
        QVERIFY2(b.open(cut), qPrintable(cut));
        for (int64_t f = 0; f < 25; ++f)
            QVERIFY2(a.frameAt(used.sourceTimeUsAt(f, kFps))
                    == b.frameAt(now.sourceTimeUsAt(f, kFps)),
                qPrintable(QStringLiteral("frame %1").arg(f)));
    }

    void singleFileHoldsImageSequences()
    {
        const QDir dir(m_dir.filePath("seq"));
        QVERIFY(dir.mkpath("."));
        for (int i = 1; i <= 4; ++i) {
            QImage frame(64, 48, QImage::Format_RGB32);
            frame.fill(qRgb(i * 40, 0, 0));
            QVERIFY(frame.save(dir.filePath(QStringLiteral("f_%1.png").arg(i, 3, 10, QLatin1Char('0')))));
        }
        const QString pattern = dir.filePath("f_%03d.png") + QStringLiteral("#fps=30");
        const QJsonObject root
            = document({fileItem("s", pattern), fileItem("a", test::fixture("h264_25fps.mp4"))},
                {timeline(1, {clip(1, "s", 0, 3, 0)})});
        const QString project = m_dir.filePath("seq.kkproj");
        QFile out(project);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(QJsonDocument(root).toJson());
        out.close();

        SelectionOptions options;
        options.usedOnly = true;
        const QString packed = m_dir.filePath("seq.kinoklip");
        const PackResult result = packProject(project, packed, {}, options);
        QVERIFY2(result.status == Status::Ok, qPrintable(result.error));
        QCOMPARE(result.removedMedia, 1);
        QVERIFY(result.skipped.isEmpty());

        const auto embedded = [&]() {
            const auto package = ProjectPackage::open(packed, false, nullptr);
            const QJsonObject doc = QJsonDocument::fromJson(package->document()).object();
            return doc.value("mediaPool").toObject().value("items").toArray()
                .at(0).toObject().value("path").toString();
        };
        const QString inside = embedded();
        QVERIFY(inside.startsWith(packed + QLatin1Char('/')));
        QVERIFY(inside.endsWith("f_%03d.png#fps=30"));
        QCOMPARE(int(sequenceFiles(inside).size()), 4);
        media::VideoDecoder decoder;
        QString error;
        QVERIFY2(decoder.open(inside, &error), qPrintable(error));
        QCOMPARE(qRed(decoder.frameAt(0).pixel(10, 10)), 40);

        // Compact keeps every frame; Verify finds nothing wrong.
        QCOMPARE(compactProject(packed).status, Status::Ok);
        QCOMPARE(int(sequenceFiles(embedded()).size()), 4);
        const VerifyResult verified = verifyContainer(packed);
        QVERIFY2(verified.ok, qPrintable(verified.problems.join(QLatin1Char('\n'))));
        QVERIFY(verified.notes.isEmpty());

        // Unpack and archive write the frames out again.
        const UnpackResult unpacked = unpackProject(packed, m_dir.filePath("unpacked"));
        QVERIFY2(unpacked.status == Status::Ok, qPrintable(unpacked.error));
        QCOMPARE(unpacked.extracted, 4);
    }

    void mediaManagementCopiesMovesAndTranscodes()
    {
        const QDir dir(m_dir.filePath("manage"));
        QVERIFY(dir.mkpath("src"));
        const QString source = dir.filePath("src/clip.mp4");
        const QString other = dir.filePath("src/unused.mp4");
        QVERIFY(QFile::copy(test::fixture("h264_25fps.mp4"), source));
        QVERIFY(QFile::copy(test::fixture("h264_25fps.mp4"), other));
        const QJsonObject root = document({fileItem("a", source), fileItem("u", other)},
            {timeline(1, {clip(1, "a", 0, 25, 6'000'000)})});
        const QByteArray json = QJsonDocument(root).toJson();
        const auto item = [](const QByteArray& doc, int i) {
            return QJsonDocument::fromJson(doc).object().value("mediaPool").toObject()
                .value("items").toArray().at(i).toObject().value("path").toString();
        };
        const auto bytes = [](const QString& path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };

        // Copy all, not relinked: the originals and the document stay.
        transfer::Options options;
        options.relink = false;
        options.folder = dir.filePath("copy");
        QCOMPARE(int(transfer::plan(json, dir.path(), options).items.size()), 2);
        transfer::Result r = transfer::run(json, dir.path(), options);
        QVERIFY2(r.status == Status::Ok, qPrintable(r.error));
        QVERIFY(r.json.isEmpty());
        QCOMPARE(bytes(dir.filePath("copy/clip.mp4")), bytes(source));
        QCOMPARE(int(r.written.size()), 2);

        // A second run never overwrites.
        r = transfer::run(json, dir.path(), options);
        QCOMPARE(r.status, Status::Ok);
        QVERIFY(QFileInfo(dir.filePath("copy/clip 2.mp4")).isFile());

        // Used only and trimmed, relinked.
        options.relink = true;
        options.selection.usedOnly = true;
        options.selection.trim = true;
        options.folder = dir.filePath("trim");
        r = transfer::run(json, dir.path(), options);
        QVERIFY2(r.status == Status::Ok, qPrintable(r.error));
        QCOMPARE(int(r.written.size()), 1);
        QVERIFY(r.bytesAfter < r.bytes);
        QCOMPARE(item(r.json, 0), dir.filePath("trim/clip.mp4"));
        QCOMPARE(item(r.json, 1), other);

        // Cancelled: nothing is left, not even the folder.
        options.folder = dir.filePath("cancelled");
        r = transfer::run(json, dir.path(), options, [](qint64, qint64) { return false; });
        QCOMPARE(r.status, Status::Cancelled);
        QVERIFY(!QFileInfo::exists(dir.filePath("cancelled")));

        // Transcode the used part: the picture at the clip's first frame stays.
        options.action = transfer::Action::Transcode;
        options.folder = dir.filePath("transcode");
        r = transfer::run(json, dir.path(), options);
        QVERIFY2(r.status == Status::Ok, qPrintable(r.error));
        const QString mov = dir.filePath("transcode/clip.mov");
        QCOMPARE(item(r.json, 0), mov);
        TimelineData after;
        QString error;
        QVERIFY(serialization::timelineFromJson(QJsonDocument::fromJson(r.json).object()
                .value("timelines").toArray().at(0).toObject(), after, &error));
        media::VideoDecoder decoder;
        QVERIFY(decoder.open(mov));
        QCOMPARE(test::readFrameIndex(decoder.frameAt(
                     after.videoTracks[0].clips[0].sourceInUs)),
            150);

        // Move: verified, then the sources go; unused media stays with "used only".
        const QByteArray original = bytes(source);
        options.action = transfer::Action::Move;
        options.folder = dir.filePath("moved");
        r = transfer::run(json, dir.path(), options);
        QVERIFY2(r.status == Status::Ok, qPrintable(r.error));
        QVERIFY(QFileInfo(source).isFile()); // until the caller has saved the new paths
        transfer::removeOriginals(r);
        QVERIFY(!QFileInfo::exists(source));
        QCOMPARE(r.removed, QStringList {source});
        QVERIFY(QFileInfo(other).isFile());
        QCOMPARE(bytes(dir.filePath("moved/clip.mp4")), original);
        QCOMPARE(item(r.json, 0), dir.filePath("moved/clip.mp4"));
    }

    void moveNeverLosesAFile()
    {
        const QDir dir(m_dir.filePath("safety"));
        QVERIFY(dir.mkpath("a"));
        QVERIFY(dir.mkpath("b"));
        QVERIFY(dir.mkpath("target"));
        const auto make = [&dir](const QString& name, char tag) {
            const QString path = dir.filePath(name);
            QFile::copy(test::fixture("h264_25fps.mp4"), path);
            QFile f(path);
            f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            if (f.open(QIODevice::Append))
                f.write(&tag, 1); // every file differs
            return path;
        };
        const auto bytes = [](const QString& path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        const QString shared = make("a/shared.mp4", 'a'); // two items
        const QString first = make("a/clip.mp4", 'b'); // two files of one name
        const QString second = make("b/clip.mp4", 'c');
        const QString inside = make("target/inside.mp4", 'd'); // already where it goes
        const QString locked = make("a/locked.mp4", 'e'); // read-only
        const QString used = make("a/used.mp4", 'f'); // another project has it too
        QVERIFY(QFile::setPermissions(locked, QFileDevice::ReadOwner));
        const QString otherProject = dir.filePath("Holiday.kkproj");
        {
            QFile f(otherProject);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QJsonDocument(document({fileItem("x", used)}, {})).toJson());
        }
        const QStringList sources {shared, shared, first, second, inside, locked, used};
        QJsonArray items;
        for (int i = 0; i < sources.size(); ++i)
            items.append(fileItem(QStringLiteral("m%1").arg(i), sources.at(i)));
        const QByteArray json = QJsonDocument(document(items, {})).toJson();
        QHash<QString, QByteArray> contents;
        for (const QString& s : sources)
            contents.insert(s, bytes(s));

        transfer::Options options;
        options.action = transfer::Action::Move;
        options.folder = dir.filePath("target");
        options.otherProjects = {otherProject};
        transfer::Result r = transfer::run(json, dir.path(), options);
        QVERIFY2(r.status == Status::Ok, qPrintable(r.error));
        // Every item shows its own content, before and after the originals go.
        const auto check = [&] {
            const QJsonArray moved = QJsonDocument::fromJson(r.json).object()
                                         .value("mediaPool").toObject().value("items").toArray();
            for (int i = 0; i < sources.size(); ++i) {
                const QString path = moved.at(i).toObject().value("path").toString();
                QCOMPARE(bytes(path), contents.value(sources.at(i)));
            }
            QCOMPARE(moved.at(0).toObject().value("path"), moved.at(1).toObject().value("path"));
            QCOMPARE(moved.at(4).toObject().value("path").toString(), inside);
        };
        check();
        for (const QString& s : sources)
            QVERIFY(QFileInfo(s).isFile());
        QVERIFY(!QFileInfo::exists(dir.filePath("target/inside 2.mp4")));
        transfer::removeOriginals(r);
        check();
        QVERIFY(!QFileInfo::exists(shared));
        QVERIFY(!QFileInfo::exists(first));
        QVERIFY(!QFileInfo::exists(second));
        QCOMPARE(bytes(inside), contents.value(inside));
        QCOMPARE(bytes(locked), contents.value(locked));
        QCOMPARE(bytes(used), contents.value(used));
        QVERIFY(r.notes.join(QLatin1Char(' ')).contains("Holiday"));

        // A file changed after its copy was verified, or whose copy went, stays.
        const QString changed = make("a/changed.mp4", 'g');
        const QString lost = make("a/lost.mp4", 'h');
        const QByteArray two = QJsonDocument(
            document({fileItem("c", changed), fileItem("l", lost)}, {})).toJson();
        r = transfer::run(two, dir.path(), options);
        QCOMPARE(r.status, Status::Ok);
        QFile grown(changed);
        QVERIFY(grown.open(QIODevice::Append));
        grown.write("more");
        grown.close();
        QVERIFY(QFile::remove(dir.filePath("target/lost.mp4")));
        transfer::removeOriginals(r);
        QVERIFY(QFileInfo(changed).isFile());
        QVERIFY(QFileInfo(lost).isFile());
        QVERIFY(r.removed.isEmpty());
        QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
};

QTEST_MAIN(TestMediaSelection)
#include "test_mediaselection.moc"
