// SPDX-License-Identifier: GPL-3.0-or-later
// File > Import > Timeline for other editors' files (spec 346): FCPXML, .fcpxmld bundles,
// CMX3600 EDL, very large .otio files and Resolve project files.
#include "core/EditOps.h"
#include "core/EffectRegistry.h"
#include "core/VideoEffectKeys.h"
#include "core/ParamKeys.h"
#include "export/EdlExport.h"
#include "export/ImportTransitions.h"
#include "export/JsonStream.h"
#include "export/TimelineFile.h"

#include <QBuffer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

using namespace kk;

// The class is declared before the samples: moc cannot read raw strings with quotes and "//".
class TestTimelineFormats : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void fcpxml();
    void fcpxmlBundle();
    void brokenFiles();
    void edl();
    void edlMarkerList();
    void prunedJson();
    void prunedJsonChunkBorders();
    void transitionNames();
    void largeOtio();
    void resolveProject();
};

namespace {

otio::ImportOptions options(const QString& baseDir = QStringLiteral("/nowhere"))
{
    otio::ImportOptions o;
    o.baseDir = baseDir;
    o.fallbackName = QStringLiteral("Imported");
    o.defaultFps = Rational {25, 1};
    o.resolveMedia = [](const otio::MediaRef& ref) {
        return otio::ResolvedMedia {
            ref.path.isEmpty() ? ref.name : ref.path, ref.durationUs};
    };
    return o;
}

const char* kFcpxml = R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE fcpxml>
<fcpxml version="1.11">
 <resources>
  <format id="r1" frameDuration="100/2500s" width="1920" height="1080"/>
  <asset id="r2" name="a.mov" start="3600s" duration="60s" hasVideo="1" hasAudio="1" format="r1">
   <media-rep kind="original-media" src="file:///media/a.mov"/>
  </asset>
  <effect id="r5" name="Cross Dissolve"/>
  <effect id="r6" name="Basic Title"/>
  <effect id="r7" name="Gaussian Blur"/>
 </resources>
 <library><event name="E"><project name="My cut">
  <sequence format="r1" tcStart="3600s" duration="12s">
   <spine>
    <asset-clip ref="r2" name="one" offset="3600s" start="3601s" duration="4s">
     <adjust-crop mode="trim"><trim-rect left="10"/></adjust-crop>
     <adjust-transform position="10 20" scale="0.5 0.5" rotation="30"/>
     <adjust-blend amount="0.5"/>
     <adjust-volume amount="-6dB"/>
     <marker start="3602s" duration="1/25s" value="look" completed="0"/>
     <filter-video ref="r7"/>
    </asset-clip>
    <transition name="Cross Dissolve" offset="90088/25s" duration="1s"/>
    <asset-clip ref="r2" name="fast" offset="3604s" duration="4s" start="3600s">
     <timeMap>
      <timept time="3600s" value="3610s" interp="linear"/>
      <timept time="3604s" value="3618s" interp="linear"/>
     </timeMap>
     <adjust-transform>
      <param name="position"><keyframeAnimation>
       <keyframe time="3600s" value="0 0"/>
       <keyframe time="3601s" value="100 0" interp="ease"/>
      </keyframeAnimation></param>
     </adjust-transform>
    </asset-clip>
    <gap offset="3608s" duration="4s" start="0s">
     <title ref="r6" lane="1" offset="1s" duration="2s" name="T">
      <text><text-style ref="s1">Hello</text-style></text>
      <text-style-def id="s1"><text-style font="Inter" fontSize="90" fontColor="1 0 0 1"/></text-style-def>
     </title>
     <asset-clip ref="r2" lane="-1" offset="0s" duration="3s" start="3600s" srcEnable="audio"/>
    </gap>
   </spine>
  </sequence>
 </project></event></library>
</fcpxml>
)";

} // namespace

void TestTimelineFormats::fcpxml()
{
    const otio::TimelineImport r = timelinefile::readFcpxml(kFcpxml, options());
    QVERIFY2(r.ok, qPrintable(r.error));
    const TimelineData& t = r.timeline;
    QCOMPARE(t.name, QStringLiteral("My cut"));
    QCOMPARE(t.startTimecode, int64_t(3600 * 25));
    QCOMPARE(t.videoTracks.size(), size_t(2));
    const auto& v1 = t.videoTracks[0].clips;
    QCOMPARE(v1.size(), size_t(2));
    QCOMPARE(v1[0].start, int64_t(0));
    QCOMPARE(v1[0].duration, int64_t(100));
    QCOMPARE(v1[0].sourceInUs, int64_t(1000000));
    QCOMPARE(v1[0].mediaId, QStringLiteral("/media/a.mov"));
    QCOMPARE(v1[0].transform.value(keys::PosX, 0), 108.0);
    QCOMPARE(v1[0].transform.value(keys::PosY, 0), -216.0);
    QCOMPARE(v1[0].transform.value(keys::Rotation, 0), -30.0);
    QCOMPARE(v1[0].transform.value(keys::ZoomX, 0), 0.5);
    QCOMPARE(v1[0].transform.value(keys::Opacity, 0), 50.0);
    QCOMPARE(v1[0].transform.value(keys::CropL, 0), 108.0);
    QCOMPARE(v1[0].markers.size(), qsizetype(1));
    QCOMPARE(v1[0].markers[0].frame, int64_t(25));
    QCOMPARE(v1[0].markers[0].name, QStringLiteral("look"));
    // Speed, keyframes and the dissolve at the cut.
    QCOMPARE(v1[1].start, int64_t(100));
    QCOMPARE(v1[1].speed, 2.0);
    QCOMPARE(v1[1].sourceInUs, int64_t(10000000));
    QCOMPARE(v1[1].transform.value(keys::PosX, 25), 1080.0);
    QVERIFY(v1[1].transitionIn.has_value());
    QCOMPARE(v1[1].transitionIn->type, QStringLiteral("cross_dissolve"));
    QCOMPARE(v1[1].transitionIn->duration, int64_t(25));
    // The title over the gap.
    const auto& v2 = t.videoTracks[1].clips;
    QCOMPARE(v2.size(), size_t(1));
    QCOMPARE(v2[0].kind, ClipKind::Title);
    QCOMPARE(v2[0].start, int64_t(225));
    QCOMPARE(v2[0].title.staticValue(keys::Text).toString(), QStringLiteral("Hello"));
    // Linked sound on A1, the connected audio below it on A2.
    QCOMPARE(t.audioTracks.size(), size_t(2));
    QCOMPARE(t.audioTracks[0].clips[0].linkGroup, v1[0].linkGroup);
    QVERIFY(v1[0].linkGroup != 0);
    QCOMPARE(t.audioTracks[0].clips[0].audio.value(keys::VolumeDb, 0), -6.0);
    QCOMPARE(t.audioTracks[1].clips[0].start, int64_t(200));
    QCOMPARE(t.audioTracks[1].clips[0].duration, int64_t(75));
    // What did not come over is named.
    const QString report = r.skipped.join(QLatin1Char('\n'));
    QVERIFY2(report.contains(QStringLiteral("Gaussian Blur")), qPrintable(report));
    QVERIFY2(!report.contains(QStringLiteral("adjust")), qPrintable(report));
    QString problem;
    QVERIFY2(editops::checkInvariants(t, &problem), qPrintable(problem));
}

void TestTimelineFormats::fcpxmlBundle()
{
    QTemporaryDir dir;
    const QString bundle = dir.filePath(QStringLiteral("Cut.fcpxmld"));
    QVERIFY(QDir().mkpath(bundle));
    QFile f(bundle + QStringLiteral("/Info.fcpxml"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(kFcpxml);
    f.close();
    for (const QString& path : {bundle, bundle + QLatin1Char('/'), f.fileName()}) {
        QVERIFY(timelinefile::isTimelineFile(path));
        const otio::TimelineImport r = timelinefile::read(path, options(QString()));
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.clipCount, 6);
    }
}

void TestTimelineFormats::brokenFiles()
{
    QVERIFY(!timelinefile::readFcpxml("<fcpxml><resources>", options()).ok);
    QVERIFY(!timelinefile::readFcpxml("<xmeml version=\"5\"/>", options()).ok);
    QVERIFY(!timelinefile::readEdl("hello\n", options()).ok);
}

void TestTimelineFormats::edl()
{
    const QByteArray text = "TITLE: Reel one\r\nFCM: NON-DROP FRAME\r\n\r\n"
        "001  TAPE1    B     C        01:00:00:00 01:00:04:00 01:00:00:00 01:00:04:00\n"
        "* FROM CLIP NAME: one.mov\n"
        "* LOC: 01:00:01:00 RED     fix this\n"
        "002  TAPE1    V     C        01:00:04:00 01:00:04:00 01:00:04:00 01:00:04:00\n"
        "002  TAPE2    V     D    025 02:00:10:00 02:00:14:00 01:00:04:00 01:00:08:00\n"
        "* FROM CLIP NAME: one.mov\n"
        "* TO CLIP NAME: two.mov\n"
        "003  TAPE3    V     C        00:00:00:00 00:00:08:00 01:00:08:00 01:00:12:00\n"
        "M2   TAPE3       050.0                00:00:00:00\n"
        "* FROM CLIP NAME: three.mov\n"
        "* ASC_SOP (1 1 1)(0 0 0)(1 1 1)\n";
    const otio::TimelineImport r = timelinefile::readEdl(text, options());
    QVERIFY2(r.ok, qPrintable(r.error));
    const TimelineData& t = r.timeline;
    QCOMPARE(t.name, QStringLiteral("Reel one"));
    QCOMPARE(t.startTimecode, int64_t(3600 * 25));
    const auto& v = t.videoTracks[0].clips;
    QCOMPARE(v.size(), size_t(3));
    QCOMPARE(v[0].sourceInUs, int64_t(0));
    QCOMPARE(v[0].mediaId, QStringLiteral("/nowhere/one.mov"));
    QCOMPARE(v[1].name, QStringLiteral("two.mov"));
    QCOMPARE(v[1].start, int64_t(100));
    QCOMPARE(v[1].sourceInUs, int64_t(10000000));
    QVERIFY(v[1].transitionIn.has_value());
    QCOMPARE(v[1].transitionIn->duration, int64_t(25));
    QCOMPARE(v[2].speed, 2.0);
    QCOMPARE(t.audioTracks[0].clips.size(), size_t(1));
    QCOMPARE(t.audioTracks[0].clips[0].linkGroup, v[0].linkGroup);
    QCOMPARE(t.markers.size(), size_t(1));
    QCOMPARE(t.markers[0].frame, int64_t(25));
    QCOMPARE(t.markers[0].name, QStringLiteral("fix this"));
    QVERIFY(r.skipped.join(QLatin1Char('\n')).contains(QStringLiteral("ASC CDL")));
}

void TestTimelineFormats::edlMarkerList()
{
    TimelineData data = makeDefaultTimeline(QStringLiteral("M"), Rational {25, 1});
    data.startTimecode = 3600 * 25;
    Marker m;
    m.frame = 50;
    m.name = QStringLiteral("chorus");
    data.markers.push_back(m);
    const otio::TimelineImport r
        = timelinefile::readEdl(edl::markersToEdl(data).toUtf8(), options());
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.clipCount, 0);
    QCOMPARE(r.timeline.markers.size(), size_t(1));
    QCOMPARE(r.timeline.markers[0].frame, int64_t(50));
    QCOMPARE(r.timeline.markers[0].name, QStringLiteral("chorus"));
}

void TestTimelineFormats::prunedJson()
{
    QByteArray json = R"({"a":[1,-2.5e1,true,null,NaN,Infinity,-Infinity],
        "metadata":{"big":{"x":["}{",2]},"kinoklip":{"k":1}},"s":"q\"\u00e9"})";
    QBuffer buffer(&json);
    QVERIFY(buffer.open(QIODevice::ReadOnly));
    QJsonValue value;
    QString error;
    QVERIFY2(readPrunedJson(buffer, &value, &error), qPrintable(error));
    const QJsonObject o = value.toObject();
    QCOMPARE(o.value(QLatin1String("a")).toArray().size(), 7);
    QCOMPARE(o.value(QLatin1String("s")).toString(), QString::fromUtf8("q\"é"));
    const QJsonObject meta = o.value(QLatin1String("metadata")).toObject();
    QVERIFY(!meta.contains(QLatin1String("big")));
    QCOMPARE(meta.value(QLatin1String("kinoklip")).toObject().value(QLatin1String("k")).toInt(), 1);
    QByteArray broken = R"({"a":{"b":1)";
    QBuffer bad(&broken);
    QVERIFY(bad.open(QIODevice::ReadOnly));
    QVERIFY(!readPrunedJson(bad, &value, &error));
}

// Every way of cutting a document into reads gives the same result, and a cut or a wrong
// character is told apart.
void TestTimelineFormats::prunedJsonChunkBorders()
{
    const QByteArray text = "\xef\xbb\xbf {\"k\\\"ey\" : \"a\\\\\\\"b\\u00e9\\ud83d\\ude00\\n\",\n"
                            "\"n\":[-12.5e+2,true,false,null,nan,NaN,Infinity,-Infinity,\"\",{},[]],"
                            "\"metadata\":{\"other\":{\"s\":\"}]\\\"{\",\"v\":[NaN,-1.5]},"
                            "\"kinoklip\":{\"k\":1}}} \n";
    const auto read = [](QByteArray json, qsizetype chunk, QJsonValue* out, QString* error) {
        QBuffer buffer(&json);
        return buffer.open(QIODevice::ReadOnly) && readPrunedJson(buffer, out, error, chunk);
    };
    QJsonValue whole;
    QString error;
    QVERIFY2(read(text, 1 << 20, &whole, &error), qPrintable(error));
    QCOMPARE(whole.toObject().value(QLatin1String("k\"ey")).toString(),
        QString::fromUtf8("a\\\"b\xc3\xa9\xf0\x9f\x98\x80\n"));
    QCOMPARE(whole.toObject().value(QLatin1String("n")).toArray().size(), 11);
    for (qsizetype chunk = 1; chunk <= text.size(); ++chunk) {
        QJsonValue value;
        QVERIFY2(read(text, chunk, &value, &error),
            qPrintable(QStringLiteral("chunk %1: %2").arg(chunk).arg(error)));
        QCOMPARE(value, whole);
    }
    // Cut anywhere before the last brace: "too early", at the length of what is there.
    const qsizetype closed = text.lastIndexOf('}') + 1;
    for (qsizetype length = 4; length < closed; ++length) {
        for (const qsizetype chunk : {qsizetype(1), qsizetype(7), qsizetype(1 << 20)}) {
            QJsonValue value;
            error.clear();
            QVERIFY2(!read(text.left(length), chunk, &value, &error),
                qPrintable(QString::number(length)));
            QVERIFY2(error.contains(QStringLiteral("too early, at byte %1:").arg(length)),
                qPrintable(QStringLiteral("cut at %1: %2").arg(length).arg(error)));
        }
    }
    // A wrong character is named with its place.
    const struct
    {
        const char* json;
        const char* said;
    } kWrong[] = {{"{\"a\":1 \"b\":2}", "'\"' at byte 7"}, {"{\"a\":1,}", "'}' at byte 7"},
        {"{\"a\" 1}", "'1' at byte 5"}, {"[1 2]", "'2' at byte 3"}, {"[tru1]", "'1' at byte 4"},
        {"{\"a\":1}x", "'x' at byte 7"}, {"[\"\\q\"]", "'q' at byte 3"}};
    for (const auto& wrong : kWrong) {
        for (qsizetype chunk = 1; chunk < 8; ++chunk) {
            QJsonValue value;
            error.clear();
            QVERIFY(!read(wrong.json, chunk, &value, &error));
            QVERIFY2(error.endsWith(QLatin1String(wrong.said)), qPrintable(error));
        }
    }
    QJsonValue value;
    QVERIFY(!read(QByteArray("[1,\0\0", 5), 2, &value, &error));
    QVERIFY2(error.endsWith(QLatin1String("0x00 at byte 3")), qPrintable(error));
}

// The names other editors use for transitions Kinoklip has (spec 369).
void TestTimelineFormats::transitionNames()
{
    using timelinefile::transitionByName;
    // Every video transition is found by its English name.
    for (const EffectDescriptor& d : EffectRegistry::instance().all()) {
        if (d.category != EffectCategory::Transition || d.id == QLatin1String("fusion_composition")
            || d.id == QLatin1String(fxid::DctlTransition))
            continue;
        const auto found = transitionByName(d.name);
        QVERIFY2(found && found->type == d.id, qPrintable(d.name));
    }
    // The list of the report.
    for (const char* name : {"Barn Door", "Box", "Center Wipe", "Clock Wipe", "Diamond Iris",
             "Edge Wipe", "Hexagon Iris", "Oval Iris", "Push", "Slide", "Square Iris",
             "Triangle Iris", "Triangle Left"}) {
        const auto found = transitionByName(QLatin1String(name));
        QVERIFY2(found && EffectRegistry::instance().find(found->type), name);
    }
    QVERIFY(!transitionByName(QStringLiteral("Page Peel")));
    QCOMPARE(transitionByName(QStringLiteral("Push Up"))->settings.value(QStringLiteral("direction"))
                 .toString(),
        QStringLiteral("up"));
    QCOMPARE(transitionByName(QStringLiteral("Slide Left"))->type, QStringLiteral("slide_left"));

    // FCPXML, with settings from the file.
    QByteArray xml(kFcpxml);
    xml.replace(R"(<transition name="Cross Dissolve" offset="90088/25s" duration="1s"/>)",
        R"(<transition name="Edge Wipe" offset="90088/25s" duration="1s"><filter-video ref="r5">)"
        R"(<param name="Direction" value="Up"/><param name="Border" value="12"/>)"
        R"(<param name="Softness" value="500"/></filter-video></transition>)");
    const otio::TimelineImport f = timelinefile::readFcpxml(xml, options());
    QVERIFY2(f.ok, qPrintable(f.error));
    QVERIFY(f.timeline.videoTracks[0].clips[1].transitionIn.has_value());
    const TransitionData wipe = *f.timeline.videoTracks[0].clips[1].transitionIn;
    QCOMPARE(wipe.type, QStringLiteral("wipe"));
    QCOMPARE(wipe.params.staticValue(QStringLiteral("direction")).toString(), QStringLiteral("up"));
    QCOMPARE(wipe.params.value(QStringLiteral("border"), 0, -1.0), 12.0);
    QCOMPARE(wipe.params.value(QStringLiteral("softness"), 0, -1.0), 100.0);
    QVERIFY(!f.skipped.join(QLatin1Char('\n')).contains(QStringLiteral("cross dissolve")));

    // EDL wipe patterns: a known one, and one Kinoklip has no shape for.
    const auto edl = [](const char* pattern) {
        const QByteArray text = QByteArray("001  TAPE1    V     C        01:00:00:00 "
                                           "01:00:04:00 01:00:00:00 01:00:04:00\n"
                                           "002  TAPE1    V     C        01:00:04:00 "
                                           "01:00:04:00 01:00:04:00 01:00:04:00\n"
                                           "002  TAPE2    V     ")
            + pattern + " 025 02:00:10:00 02:00:14:00 01:00:04:00 01:00:08:00\n";
        return timelinefile::readEdl(text, options());
    };
    const otio::TimelineImport clock = edl("W202");
    QCOMPARE(clock.timeline.videoTracks[0].clips[1].transitionIn->type,
        QStringLiteral("clock_wipe"));
    QCOMPARE(clock.timeline.videoTracks[0].clips[1].transitionIn->params.value(
                 QStringLiteral("angle"), 0, -1.0),
        90.0);
    const otio::TimelineImport unknown = edl("W305");
    QCOMPARE(unknown.timeline.videoTracks[0].clips[1].transitionIn->type, QStringLiteral("wipe"));
    QVERIFY(unknown.skipped.join(QLatin1Char('\n')).contains(QStringLiteral("W305")));
}

// A file like Resolve's for a large project: beyond what QJsonDocument can hold.
void TestTimelineFormats::largeOtio()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("large.otio"));
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(R"({"OTIO_SCHEMA":"Timeline.1","name":"big","tracks":{"OTIO_SCHEMA":"Stack.1",)"
            R"("children":[{"OTIO_SCHEMA":"Track.1","kind":"Video","children":[)");
    // Many small numbers: what takes the most room once parsed.
    QByteArray blob = "[0";
    while (blob.size() < 100000)
        blob += ",1.5";
    blob += ']';
    constexpr int kClips = 2000;
    for (int i = 0; i < kClips; ++i) {
        if (i)
            f.write(",");
        f.write(R"({"OTIO_SCHEMA":"Clip.1","name":"c","metadata":{"Resolve_OTIO":)");
        f.write(blob);
        f.write(R"(},"source_range":{"OTIO_SCHEMA":"TimeRange.1",)"
                R"("start_time":{"OTIO_SCHEMA":"RationalTime.1","rate":25,"value":0},)"
                R"("duration":{"OTIO_SCHEMA":"RationalTime.1","rate":25,"value":10}}})");
    }
    f.write("]}]}}");
    f.close();
    QVERIFY(f.size() > 190 * 1000 * 1000);
    QElapsedTimer timer;
    timer.start();
    const otio::TimelineImport r = timelinefile::read(path, options(dir.path()));
    qInfo() << "read" << f.size() / 1000000 << "MB in" << timer.elapsed() << "ms";
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.clipCount, kClips);
}

void TestTimelineFormats::resolveProject()
{
    const otio::TimelineImport r
        = timelinefile::read(QStringLiteral("/x/film.drp"), options());
    QVERIFY(!r.ok);
    QCOMPARE(r.error, timelinefile::resolveProjectMessage());
    QVERIFY(r.error.contains(QStringLiteral("FCPXML")));
}

QTEST_GUILESS_MAIN(TestTimelineFormats)

#include "test_timelineformats.moc"
