// SPDX-License-Identifier: GPL-3.0-or-later
// Builds the projects the user guide's screenshots are taken from (scripts/guide_screenshots.py):
//   KK_GUIDE_MEDIA=<dir with interview.mp4, broll.mp4, texture.mp4, music.wav, greenscreen.mp4,
//                   background.mp4, presenter.mp4, presenter-cold.mp4, luts/warm-look.cube>
//                   (the script generates them with ffmpeg and Python)
//   KK_GUIDE_DIR=<out dir>            writes edit.kkproj, greenscreen-raw.kkproj,
//                                     greenscreen.kkproj, greenscreen-matte.kkproj, music.kkproj,
//                                     fade, freeze, pip, vertical, blur, subtitles, keyframes,
//                                     compositing and the Color page's color, color-graded,
//                                     color-qualifier and color-lut.kkproj, and the
//                                     readme's readme-edit, readme-compositing and
//                                     readme-color.kkproj (scripts/readme_screenshots.py)
// Without KK_GUIDE_MEDIA the edit project uses stand-in solids and the media projects are
// skipped; every project is checked (invariants, save and load round trip) either way.
// Also checks the screenshot geometry sidecar (src/app/ScreenshotGeometry) the script draws from.
#include "TimelineTestUtils.h"
#include "app/ScreenshotGeometry.h"
#include "core/CompOps.h"
#include "core/Composition.h"
#include "core/Grade.h"
#include "core/Mask.h"
#include "core/NodeRegistry.h"
#include "core/RetimeOps.h"
#include "core/Subtitles.h"
#include "core/TitlePresets.h"
#include "core/VideoEffectKeys.h"
#include "ui/timeline/TimelinePanel.h"
#include "ui/timeline/TimelineWidget.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>

using namespace kk;
using namespace kk::test;

namespace {

/// Media clip of @p item on video track @p vTrack (plus linked audio on @p aTrack when the
/// file has sound and @p aTrack >= 0). Returns the video clip id (or the audio one).
quint64 place(
    TimelineData& d, const MediaItem& item, int64_t start, int64_t duration, int vTrack, int aTrack)
{
    ClipData c;
    c.kind = ClipKind::Media;
    c.mediaId = item.id;
    c.name = item.name;
    c.start = start;
    c.duration = duration;
    c.sourceDurationUs = item.info.durationUs;
    QVector<editops::PlacedClip> placed;
    if (vTrack >= 0 && item.info.hasVideo)
        placed.append({TrackRef {TrackType::Video, vTrack}, c});
    if (aTrack >= 0 && item.info.hasAudio)
        placed.append({TrackRef {TrackType::Audio, aTrack}, c});
    const QVector<quint64> ids = editops::overwriteClips(d, placed);
    if (ids.size() > 1)
        editops::linkClips(d, ids);
    return ids.isEmpty() ? 0 : ids.front();
}

const MediaItem* itemNamed(const Project& project, const QString& baseName)
{
    for (const MediaItem& item : project.mediaPool()->items()) {
        if (QFileInfo(item.path).completeBaseName() == baseName)
            return &item;
    }
    return nullptr;
}

/// The guide's demo timelines keep V1, V2, A1 and A2 (new timelines start with V1 / A1 only,
/// spec 25.14), so the screenshots stay as they are.
void withGuideTracks(TimelineData& d)
{
    while (d.videoTracks.size() < 2)
        editops::addTrack(d, TrackType::Video);
    while (d.audioTracks.size() < 2)
        editops::addTrack(d, TrackType::Audio);
}

/// The clips of the readme's film (scripts/readme_screenshots.py makes them).
QStringList conferenceClips()
{
    return {QStringLiteral("arch-bridge.mp4"), QStringLiteral("venue-exterior.mp4"),
        QStringLiteral("venue-entrance.mp4"), QStringLiteral("lecture-hall.mp4"),
        QStringLiteral("info-desk.mp4"), QStringLiteral("sticker-table.mp4"),
        QStringLiteral("photographer.mp4"), QStringLiteral("wooden-steps.mp4"),
        QStringLiteral("group-photo.mp4")};
}

/// The film's look: cool shadows, warm highlights and a little more contrast.
ClipGrade filmLook()
{
    namespace gk = gradekeys;
    ClipGrade g;
    ParamSet& p = g.node(gradeops::initialize(g))->params;
    p.setBase(gk::LiftR, -0.015);
    p.setBase(gk::LiftB, 0.015);
    p.setBase(gk::GainR, 1.06);
    p.setBase(gk::GainB, 0.94);
    p.setBase(gk::GainY, 1.06);
    p.setBase(gk::Contrast, 1.12);
    p.setBase(gk::Saturation, 1.12);
    return g;
}

} // namespace

class TestGuideDemo : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { initTimelineTestCase("test_guidedemo"); }

    void editProject()
    {
        Project project;
        QVERIFY(buildDemoTimeline(project, mediaDir()) > 10);
        project.setName(QStringLiteral("My First Video"));
        saveAndCheck(project, QStringLiteral("edit.kkproj"));
    }

    void greenScreenProjects_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QString>("view"); // empty = no key on the clip
        QTest::newRow("raw") << QStringLiteral("greenscreen-raw.kkproj") << QString();
        QTest::newRow("keyed") << QStringLiteral("greenscreen.kkproj") << fxchoice::Final;
        QTest::newRow("matte") << QStringLiteral("greenscreen-matte.kkproj") << fxchoice::Matte;
    }

    void greenScreenProjects()
    {
        QFETCH(QString, file);
        QFETCH(QString, view);
        Project project;
        if (!importAll(project, {"background.mp4", "greenscreen.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no background.mp4 / greenscreen.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Green Screen");
        while (d.videoTracks.size() < 2)
            editops::addTrack(d, TrackType::Video);
        const int64_t length = 10 * 24;
        place(d, *itemNamed(project, QStringLiteral("background")), 0, length, 0, 0);
        const quint64 fg
            = place(d, *itemNamed(project, QStringLiteral("greenscreen")), 0, length, 1, -1);
        if (!view.isEmpty()) {
            ClipData* c = editops::clipById(d, fg);
            QVERIFY(c);
            EffectInstance key = EffectRegistry::instance().createEffect(
                QLatin1String(fxid::ChromaKey), d.allocateId());
            key.params.setStatic(fxkeys::View, view);
            c->effects.append(key);
        }
        project.endEdit();
        project.timeline()->setPlayhead(length / 2);
        project.setName(QStringLiteral("Green Screen Test"));
        saveAndCheck(project, file);
    }

    void musicProject()
    {
        Project project;
        if (!importAll(project, {"interview.mp4", "music.wav"}))
            QSKIP("KK_GUIDE_MEDIA has no interview.mp4 / music.wav");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("With Music");
        d.audioTracks[1].name = QStringLiteral("Music");
        const int64_t fps = 24; // a new project's frame rate
        place(d, *itemNamed(project, QStringLiteral("interview")), 0, 12 * fps, 0, 0);
        const quint64 music
            = place(d, *itemNamed(project, QStringLiteral("music")), 0, 12 * fps, -1, 1);
        ClipData* m = editops::clipById(d, music);
        QVERIFY(m);
        m->fadeInFrames = 2 * fps;
        m->fadeOutFrames = 3 * fps;
        m->audio.setBase(keys::VolumeDb, -8);
        d.audioTracks[1].height = 90; // room for the level line and fade handles
        d.audioTracks[0].height = 70;
        project.endEdit();
        project.timeline()->setPlayhead(6 * fps);
        project.setName(QStringLiteral("Music Video"));
        saveAndCheck(project, QStringLiteral("music.kkproj"));
    }

    /// Fade to black: a fade in at the start of the first clip, a fade out at the end of the
    /// last one, the playhead in the fade out.
    void fadeProject()
    {
        Project project;
        if (!importAll(project, {"interview.mp4", "broll.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no interview.mp4 / broll.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Fades");
        const int64_t fps = 24; // a new project's frame rate
        const quint64 first
            = place(d, *itemNamed(project, QStringLiteral("interview")), 0, 8 * fps, 0, 0);
        const quint64 last
            = place(d, *itemNamed(project, QStringLiteral("broll")), 8 * fps, 8 * fps, 0, 0);
        for (const quint64 part : editops::withLinkedClips(d, {first})) {
            ClipData* c = editops::clipById(d, part);
            QVERIFY(c);
            c->fadeInFrames = fps * 3 / 2;
        }
        for (const quint64 part : editops::withLinkedClips(d, {last})) {
            ClipData* c = editops::clipById(d, part);
            QVERIFY(c);
            c->fadeOutFrames = 2 * fps;
        }
        d.videoTracks[0].height = 80;
        project.endEdit();
        project.timeline()->setPlayhead(15 * fps);
        project.setName(QStringLiteral("Fade to Black"));
        saveAndCheck(project, QStringLiteral("fade.kkproj"));
    }

    /// Freeze frame: a two-second freeze inside a clip (retime controls).
    void freezeProject()
    {
        Project project;
        if (!importAll(project, {"presenter.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no presenter.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Freeze");
        const int64_t fps = 24; // a new project's frame rate
        const quint64 id
            = place(d, *itemNamed(project, QStringLiteral("presenter")), 0, 8 * fps, 0, -1);
        QVERIFY(retimeops::insertFreeze(d, id, 3 * fps, 2 * fps));
        d.videoTracks[0].height = 80;
        project.endEdit();
        project.timeline()->setPlayhead(4 * fps);
        project.setName(QStringLiteral("Freeze Frame"));
        saveAndCheck(project, QStringLiteral("freeze.kkproj"));
    }

    /// Picture-in-picture: B-roll on V2 made smaller, cropped and moved to the top right.
    void pipProject()
    {
        Project project;
        if (!importAll(project, {"presenter.mp4", "broll.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no presenter.mp4 / broll.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Picture in Picture");
        while (d.videoTracks.size() < 2)
            editops::addTrack(d, TrackType::Video);
        const int64_t fps = 24; // a new project's frame rate
        place(d, *itemNamed(project, QStringLiteral("presenter")), 0, 10 * fps, 0, 0);
        const quint64 small
            = place(d, *itemNamed(project, QStringLiteral("broll")), 0, 10 * fps, 1, -1);
        ClipData* c = editops::clipById(d, small);
        QVERIFY(c);
        c->transform.setBase(keys::ZoomX, 0.35);
        c->transform.setBase(keys::ZoomY, 0.35);
        c->transform.setBase(keys::PosX, 580);
        c->transform.setBase(keys::PosY, -300);
        c->transform.setBase(keys::CropL, 120);
        c->transform.setBase(keys::CropR, 120);
        project.endEdit();
        project.timeline()->setPlayhead(5 * fps);
        project.setName(QStringLiteral("Picture in Picture"));
        saveAndCheck(project, QStringLiteral("pip.kkproj"));
    }

    /// A vertical (9:16) project: the landscape presenter clip zoomed to fill the height.
    void verticalProject()
    {
        Project project;
        if (!importAll(project, {"presenter.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no presenter.mp4");
        ProjectSettings settings = project.settings();
        settings.width = 1080;
        settings.height = 1920;
        project.setSettings(settings);
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Vertical");
        QCOMPARE(d.width, 1080);
        const int64_t fps = 24; // a new project's frame rate
        const quint64 id
            = place(d, *itemNamed(project, QStringLiteral("presenter")), 0, 10 * fps, 0, 0);
        ClipData* c = editops::clipById(d, id);
        QVERIFY(c);
        // Scaled to fit, a 16:9 picture is 1080 x 607.5 here; 3.16 fills the 1920 lines.
        c->transform.setBase(keys::ZoomX, 3.16);
        c->transform.setBase(keys::ZoomY, 3.16);
        project.endEdit();
        project.timeline()->setPlayhead(5 * fps);
        project.setName(QStringLiteral("Vertical Video"));
        saveAndCheck(project, QStringLiteral("vertical.kkproj"));
    }

    /// Hide a face: an adjustment clip on V2 with Mosaic and an ellipse mask over the head.
    void blurProject()
    {
        Project project;
        if (!importAll(project, {"presenter.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no presenter.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Hide a Face");
        while (d.videoTracks.size() < 2)
            editops::addTrack(d, TrackType::Video);
        const int64_t fps = 24; // a new project's frame rate
        place(d, *itemNamed(project, QStringLiteral("presenter")), 0, 10 * fps, 0, 0);
        ClipData adj;
        adj.kind = ClipKind::Adjustment;
        adj.name = QStringLiteral("Adjustment Clip");
        adj.start = 0;
        adj.duration = 10 * fps;
        EffectInstance mosaic
            = EffectRegistry::instance().createEffect(QStringLiteral("mosaic"), d.allocateId());
        mosaic.params.setBase(QStringLiteral("blockSize"), 40);
        adj.effects.append(mosaic);
        MaskData mask = makeMask(MaskShape::Ellipse, d.allocateId(), QSizeF(420, 440));
        mask.params.setBase(maskkeys::PosY, -140);
        mask.params.setBase(maskkeys::FeatherOut, 20);
        adj.masks.append(mask);
        editops::overwriteClip(d, TrackRef {TrackType::Video, 1}, adj);
        project.endEdit();
        project.timeline()->setPlayhead(5 * fps);
        project.setName(QStringLiteral("Hide a Face"));
        saveAndCheck(project, QStringLiteral("blur.kkproj"));
    }

    /// Subtitles: three captions on ST1 over two clips.
    void subtitlesProject()
    {
        Project project;
        if (!importAll(project, {"presenter.mp4", "broll.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no presenter.mp4 / broll.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("With Subtitles");
        const int64_t fps = 24; // a new project's frame rate
        place(d, *itemNamed(project, QStringLiteral("presenter")), 0, 9 * fps, 0, 0);
        place(d, *itemNamed(project, QStringLiteral("broll")), 9 * fps, 5 * fps, 0, 0);
        editops::addTrack(d, TrackType::Subtitle);
        const std::pair<const char*, int64_t> lines[] = {
            {"Welcome to our little film.", 1 * fps},
            {"Today we try something new.", 5 * fps},
            {"Here is how it went.", 9 * fps},
        };
        for (const auto& [text, start] : lines)
            editops::overwriteClip(d, TrackRef {TrackType::Subtitle, 0},
                subtitles::makeCaption(QString::fromUtf8(text), start, 3 * fps));
        project.endEdit();
        project.timeline()->setPlayhead(6 * fps);
        project.setName(QStringLiteral("Subtitles"));
        saveAndCheck(project, QStringLiteral("subtitles.kkproj"));
    }

    /// Keyframes: a slow zoom in (Zoom 1.0 -> 1.4), the playhead on the last key.
    void keyframesProject()
    {
        Project project;
        if (!importAll(project, {"presenter.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no presenter.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Slow Zoom");
        const int64_t fps = 24; // a new project's frame rate
        const int64_t length = 8 * fps;
        const quint64 id
            = place(d, *itemNamed(project, QStringLiteral("presenter")), 0, length, 0, 0);
        ClipData* c = editops::clipById(d, id);
        QVERIFY(c);
        for (const QString& key : {keys::ZoomX, keys::ZoomY}) {
            AnimatedValue& zoom = c->transform.animated(key, 1.0);
            zoom.setKey(0, 1.0);
            zoom.setKey(length - fps, 1.4);
        }
        d.videoTracks[0].height = 80;
        project.endEdit();
        project.timeline()->setPlayhead(length - fps);
        project.setName(QStringLiteral("Keyframes"));
        saveAndCheck(project, QStringLiteral("keyframes.kkproj"));
    }

    /// Compositing page: a Text node merged over the clip (MediaIn1 -> Merge1 <- Text1).
    void compositingProject()
    {
        Project project;
        if (!importAll(project, {"presenter.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no presenter.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Compositing");
        const int64_t fps = 24; // a new project's frame rate
        const quint64 id
            = place(d, *itemNamed(project, QStringLiteral("presenter")), 0, 10 * fps, 0, 0);
        ClipData* c = editops::clipById(d, id);
        QVERIFY(c);
        Composition comp = compops::defaultComposition();
        const compops::AddResult text
            = compops::addNodeAfter(comp, nodetypes::Text, comp.mediaOutId);
        QVERIFY(text.node && text.merge);
        CompNode* t = comp.node(text.node);
        t->params.setStatic(nodekeys::Text, QStringLiteral("Our Summer Trip"));
        t->params.setBase(nodekeys::FontSize, 120);
        t->params.setStatic(nodekeys::Bold, true);
        t->params.setBase(nodekeys::OutlineWidth, 4);
        t->params.setBase(nodekeys::CenterY, 0.18);
        c->composition = comp;
        project.endEdit();
        project.timeline()->setPlayhead(5 * fps);
        project.setName(QStringLiteral("Compositing"));
        saveAndCheck(project, QStringLiteral("compositing.kkproj"));
    }

    void colorProjects_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<int>("stage"); // 0 ungraded, 1 basic grade, 2 + qualifier / window, 3 LUT
        QTest::newRow("ungraded") << QStringLiteral("color.kkproj") << 0;
        QTest::newRow("graded") << QStringLiteral("color-graded.kkproj") << 1;
        QTest::newRow("qualifier") << QStringLiteral("color-qualifier.kkproj") << 2;
        QTest::newRow("lut") << QStringLiteral("color-lut.kkproj") << 3;
    }

    /// Color page: a dark, cold shot of the presenter twice with B-roll between them (clips
    /// 01 - 03). Stage 1 warms and brightens clip 01 (Gain, Temp); stage 2 adds node 02 (the
    /// blue shirt qualified and turned red) and node 03 (a circle window brightening the
    /// face); stage 3 adds node 02 with the demo LUT after the basic grade.
    void colorProjects()
    {
        QFETCH(QString, file);
        QFETCH(int, stage);
        Project project;
        if (!importAll(project, {"presenter-cold.mp4", "broll.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no presenter-cold.mp4 / broll.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        d.name = QStringLiteral("Interview");
        const int64_t fps = 24; // a new project's frame rate
        const MediaItem& cold = *itemNamed(project, QStringLiteral("presenter-cold"));
        const quint64 first = place(d, cold, 0, 5 * fps, 0, 0);
        place(d, *itemNamed(project, QStringLiteral("broll")), 5 * fps, 4 * fps, 0, 0);
        place(d, cold, 9 * fps, 5 * fps, 0, 0);
        project.endEdit();
        namespace gk = gradekeys;
        namespace wk = gradewindowkeys;
        ClipGrade g;
        if (stage >= 1) {
            const quint64 n1 = gradeops::initialize(g);
            ParamSet& p = g.node(n1)->params;
            p.setBase(gk::GainY, 1.3);
            p.setBase(gk::GammaY, 0.03);
            p.setBase(gk::LiftY, -0.02);
            p.setBase(gk::Temperature, 0.8);
            p.setBase(gk::Tint, 0.04);
            if (stage == 2) {
                const quint64 n2 = gradeops::addSerialNode(g, n1);
                GradeQualifier& q = g.node(n2)->qualifier;
                q.enabled = true;
                q.hueCenter = 0.62; // the blue shirt
                q.hueWidth = 0.1;
                q.hueSoft = 0.04;
                q.satLow = 0.35;
                q.satHigh = 1.0;
                q.lumLow = 0.05;
                q.lumHigh = 0.8;
                g.node(n2)->params.setBase(gk::Hue, 140);
                g.node(n2)->params.setBase(gk::Saturation, 1.2);
                const quint64 n3 = gradeops::addSerialNode(g, n2);
                const quint64 w = gradeops::addWindow(g, n3, GradeWindowShape::Circle);
                QVERIFY(w);
                GradeWindow* win = nullptr;
                for (GradeWindow& candidate : g.node(n3)->windows) {
                    if (candidate.id == w)
                        win = &candidate;
                }
                QVERIFY(win);
                win->params.setBase(wk::CenterX, 0.5);
                win->params.setBase(wk::CenterY, 0.37);
                win->params.setBase(wk::Width, 0.2);
                win->params.setBase(wk::Height, 0.33);
                win->params.setBase(wk::SoftOut, 0.05);
                g.node(n3)->params.setBase(gk::GammaY, 0.06);
            }
            if (stage == 3) {
                const QString lut
                    = QDir(mediaDir()).filePath(QStringLiteral("luts/warm-look.cube"));
                if (!QFileInfo::exists(lut))
                    QSKIP("KK_GUIDE_MEDIA has no luts/warm-look.cube");
                g.node(gradeops::addSerialNode(g, n1))->lutPath = lut;
            }
        }
        if (!g.isEmpty())
            QVERIFY(
                project.setClipGrade(project.activeTimelineUid(), first, g, QStringLiteral("G")));
        project.timeline()->setPlayhead(2 * fps);
        project.setName(QStringLiteral("Interview"));
        saveAndCheck(project, file);
    }

    /// The readme's Edit (also Media, Cut, Audio and Deliver) project: a 36 s film about a Linux
    /// conference. V1 tells the story, V2 holds the cutaways, V3 the titles; the talk's sound
    /// (speech-like) is on A1 and music with fades on A2. Every picture has the same film look.
    /// scripts/readme_screenshots.py makes the clips from photos of GUADEC 2017.
    void readmeEditProject()
    {
        Project project;
        if (!importAll(project, conferenceClips() << QStringLiteral("music.wav")))
            QSKIP("KK_GUIDE_MEDIA has no demo clips (scripts/readme_screenshots.py makes them)");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        d.name = QStringLiteral("Aftermovie");
        while (d.videoTracks.size() < 3)
            editops::addTrack(d, TrackType::Video);
        withGuideTracks(d);
        d.videoTracks[0].name = QStringLiteral("Story");
        d.videoTracks[1].name = QStringLiteral("Cutaways");
        d.videoTracks[2].name = QStringLiteral("Titles");
        d.audioTracks[0].name = QStringLiteral("Talk");
        d.audioTracks[1].name = QStringLiteral("Music");
        const double fps = 24; // a new project's frame rate
        auto frames = [&](double seconds) { return int64_t(std::llround(seconds * fps)); };
        QVector<quint64> pictures;
        // A clip from second @p source of @p name, at second @p start for @p length seconds.
        auto at = [&](const char* name, double start, double length, double source, int vTrack,
                      int aTrack) {
            const quint64 id = place(d, *itemNamed(project, QLatin1String(name)), frames(start),
                frames(length), vTrack, aTrack);
            for (const quint64 part : editops::withLinkedClips(d, {id})) {
                if (ClipData* c = editops::clipById(d, part))
                    c->sourceInUs = int64_t(source * 1e6);
            }
            if (vTrack >= 0)
                pictures.append(id);
            return id;
        };
        at("arch-bridge", 0, 4.5, 1, 0, -1);
        at("venue-exterior", 4.5, 3, 1, 0, -1);
        const quint64 entrance = at("venue-entrance", 7.5, 2.5, 1, 0, -1);
        at("lecture-hall", 10, 8.5, 2, 0, 0);
        at("wooden-steps", 18.5, 3, 1, 0, -1);
        at("lecture-hall", 21.5, 5.5, 13, 0, 0);
        const quint64 group = at("group-photo", 27, 9, 0.5, 0, -1);
        for (const quint64 id : {entrance, group}) {
            ClipData* c = editops::clipById(d, id);
            QVERIFY(c);
            c->transitionIn
                = EffectRegistry::instance().createTransition(QStringLiteral("cross_dissolve"), 18);
        }
        at("info-desk", 8.75, 2.25, 1, 1, -1);
        at("sticker-table", 14, 2.5, 1, 1, -1);
        at("photographer", 16.5, 2.75, 1, 1, -1);
        at("sticker-table", 23.5, 2, 5, 1, -1);
        auto title = [&](const QString& preset, const QString& name, const QString& text,
                         double start, double length, double size, double tracking) {
            ClipData c;
            c.kind = ClipKind::Title;
            c.generator = preset;
            c.title = EffectRegistry::instance().defaultParams(preset);
            c.title.setStatic(keys::Text, text);
            c.title.setStatic(keys::Font, QStringLiteral("Open Sans"));
            c.title.setStatic(keys::Bold, true);
            c.title.setBase(keys::Size, size);
            c.title.setBase(keys::Tracking, tracking);
            c.name = name;
            c.start = frames(start);
            c.duration = frames(length);
            c.fadeInFrames = c.fadeOutFrames = 10;
            editops::overwriteClip(d, TrackRef {TrackType::Video, 2}, c);
        };
        title(titles::Text, QStringLiteral("Opening title"), QStringLiteral("MANCHESTER"), 0.75, 3.25,
            120, 30);
        title(titles::LeftLowerThird, QStringLiteral("Lower third"),
            QStringLiteral("Day one\nOpening talks"), 10.75, 3, 44, 2);
        title(titles::Text, QStringLiteral("End title"), QStringLiteral("SEE YOU NEXT YEAR"), 31, 4.5,
            96, 25);
        ClipData* m = editops::clipById(d, at("music", 0, 36, 0, -1, 1));
        QVERIFY(m);
        m->fadeInFrames = frames(1);
        m->fadeOutFrames = frames(4);
        // The music makes room for the talk and comes back for the ending.
        AnimatedValue& volume = m->audio.animated(keys::VolumeDb, -6);
        const QVector<QPair<double, double>> points {
            {9.25, -6}, {10.25, -18}, {26, -18}, {27.25, -5}};
        for (const auto& [second, db] : points)
            volume.setKey(frames(second), db);
        d.videoTracks[0].height = 70;
        d.audioTracks[0].height = 70;
        d.audioTracks[1].height = 70;
        d.markers.append(Marker {frames(10), QStringLiteral("Talks"), QColor(0x4c, 0x9b, 0xe8)});
        d.markers.append(Marker {frames(27), QStringLiteral("Ending"), QColor(0x5b, 0xb9, 0x74)});
        project.endEdit();
        for (const quint64 id : std::as_const(pictures)) {
            QVERIFY(project.setClipGrade(
                project.activeTimelineUid(), id, filmLook(), QStringLiteral("Film look")));
        }
        project.timeline()->setPlayhead(frames(12.5));
        project.setName(QStringLiteral("Conference Film"));
        saveAndCheck(project, QStringLiteral("readme-edit.kkproj"));
    }

    /// The readme's Compositing page: the film's opening title as solid 3D letters in front of the
    /// bridge (MediaIn1). The picture is graded by a Color Corrector and Color Curves. Text3D, an
    /// Ambient and a Directional Light and a moving Camera3D meet in Merge3D; Renderer3D draws
    /// the scene over the picture, and a Letterbox makes the 2.39:1 bars. The left viewer shows the
    /// 3D scene from outside, the right one the result.
    void readmeCompositingProject()
    {
        Project project;
        if (!importAll(project, {"arch-bridge.mp4"}))
            QSKIP("KK_GUIDE_MEDIA has no arch-bridge.mp4");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        withGuideTracks(d);
        d.name = QStringLiteral("Opening Title");
        const int64_t fps = 24; // a new project's frame rate
        const quint64 id
            = place(d, *itemNamed(project, QStringLiteral("arch-bridge")), 0, 8 * fps, 0, -1);
        ClipData* c = editops::clipById(d, id);
        QVERIFY(c);
        constexpr double sx = 4.2; // about the node editor's spacing (CompOps.cpp kStepX, kStepY)
        constexpr double sy = 1.4;
        Composition comp = compops::defaultComposition();
        const quint64 in1 = comp.nodes.front().id;
        auto add = [&](const QString& type, double col, double row) {
            return compops::addNode(comp, type, QPointF(col * sx, row * sy));
        };
        comp.node(in1)->position = QPointF(0, 0);
        const quint64 cc = add(nodetypes::ColorCorrector, 1, 0);
        const quint64 curves = add(nodetypes::ColorCurves, 2, 0);
        const quint64 text = add(nodetypes::Text3D, 1, 1.2);
        const quint64 sun = add(nodetypes::DirectionalLight, 1, 2.2);
        const quint64 sky = add(nodetypes::AmbientLight, 1, 3.2);
        const quint64 camera = add(nodetypes::Camera3D, 2, 3.2);
        const quint64 scene = add(nodetypes::Merge3D, 2, 1.7);
        const quint64 render = add(nodetypes::Renderer3D, 3, 1.7);
        const quint64 over = add(nodetypes::Merge, 4, 0);
        const quint64 bars = add(nodetypes::Letterbox, 5, 0);
        QVERIFY(cc && curves && text && sun && sky && camera && scene && render && over && bars);
        comp.node(comp.mediaOutId)->position = QPointF(6 * sx, 0);
        const struct
        {
            quint64 from, to;
            QString port;
        } links[] = {{in1, cc, nodeports::Input}, {cc, curves, nodeports::Input},
            {curves, over, nodeports::Background}, {text, scene, nodeports::Scene1},
            {sun, scene, nodeports::Scene2}, {sky, scene, nodeports::Scene3},
            {camera, scene, nodeports::Scene4}, {scene, render, nodeports::Input},
            {render, over, nodeports::Foreground}, {over, bars, nodeports::Input},
            {bars, comp.mediaOutId, nodeports::Input}};
        for (const auto& link : links)
            QVERIFY(compops::connect(comp, link.from, 0, link.to, link.port)
                == compops::ConnectError::None);
        // The grade: a brighter picture, blue in the shadows, a warm sky.
        ParamSet& g = comp.node(cc)->params;
        g.setBase(nodekeys::Gain, 1.2);
        g.setBase(nodekeys::Saturation, 1.25);
        ParamSet& cv = comp.node(curves)->params;
        cv.setStatic(nodekeys::CurveLuma, QStringLiteral("0,0 0.25,0.2 0.75,0.82 1,1"));
        cv.setStatic(nodekeys::CurveRed, QStringLiteral("0,0 0.3,0.27 0.7,0.75 1,1"));
        cv.setStatic(nodekeys::CurveBlue, QStringLiteral("0,0.04 0.3,0.33 0.7,0.66 1,0.92"));
        ParamSet& t = comp.node(text)->params;
        t.setStatic(nodekeys::Text, QStringLiteral("MANCHESTER"));
        t.setStatic(nodekeys::Font, QStringLiteral("Open Sans"));
        t.setStatic(nodekeys::Bold, true);
        t.setBase(nodekeys::FontSize, 185);
        t.setBase(nodekeys::TextTracking, 4);
        t.setStatic(nodekeys::Color, QColor(250, 246, 238));
        t.setBase(nodekeys::ExtrudeDepth, 0.09);
        t.setBase(nodekeys::BevelDepth, 0.004);
        t.setBase(nodekeys::BevelWidth, 0.004);
        t.setStatic(nodekeys::SeparateColors, true);
        t.setStatic(nodekeys::BevelColor, QColor(255, 255, 255));
        t.setStatic(nodekeys::SideColor, QColor(232, 122, 58));
        t.setStatic(nodekeys::BackColor, QColor(120, 60, 30));
        t.setBase(nodekeys::TranslateY, -0.1);
        t.setBase(nodekeys::RotateY, 24);
        ParamSet& l = comp.node(sun)->params;
        l.setBase(nodekeys::RotateX, -30);
        l.setBase(nodekeys::RotateY, 20);
        l.setBase(nodekeys::Intensity, 0.8);
        comp.node(sky)->params.setBase(nodekeys::Intensity, 0.4);
        // The camera moves in slowly and a little to the side.
        ParamSet& cam = comp.node(camera)->params;
        AnimatedValue& z = cam.animated(nodekeys::TranslateZ, 1.6);
        z.setKey(0, 1.75, Interp::EaseInOut);
        z.setKey(8 * fps - 1, 1.35, Interp::EaseInOut);
        AnimatedValue& x = cam.animated(nodekeys::TranslateX, 0);
        x.setKey(0, -0.15, Interp::EaseInOut);
        x.setKey(8 * fps - 1, 0.1, Interp::EaseInOut);
        comp.node(bars)->params.setBase(nodekeys::TargetAspect, 2.39);
        compops::setViewerNodes(comp, scene, 0);
        comp.viewCentre = QPointF(3 * sx, 1.4 * sy);
        comp.viewZoom = 1.0;
        c->composition = comp;
        project.endEdit();
        project.timeline()->setPlayhead(5 * fps);
        project.setName(QStringLiteral("Opening Title"));
        saveAndCheck(project, QStringLiteral("readme-compositing.kkproj"));
    }

    /// The readme's Color page: the lecture hall with the film look, its blue-green walls picked
    /// with the qualifier and made richer, and a soft vignette (an inverted circle window) that
    /// leads to the screen, between the film's other clips.
    void readmeColorProject()
    {
        Project project;
        if (!importAll(project, conferenceClips()))
            QSKIP("KK_GUIDE_MEDIA has no demo clips (scripts/readme_screenshots.py makes them)");
        project.beginEdit(QStringLiteral("Demo"));
        TimelineData& d = project.timeline()->mutableData();
        d.name = QStringLiteral("Grade");
        const int64_t fps = 24; // a new project's frame rate
        const char* const order[] = {"lecture-hall", "arch-bridge", "venue-exterior",
            "venue-entrance", "sticker-table", "photographer", "wooden-steps", "group-photo"};
        QVector<quint64> ids;
        for (const char* name : order) {
            ids.append(place(d, *itemNamed(project, QLatin1String(name)), int64_t(ids.size()) * 4 * fps,
                4 * fps, 0, -1));
        }
        project.endEdit();
        namespace gk = gradekeys;
        namespace wk = gradewindowkeys;
        for (const quint64 id : std::as_const(ids)) {
            QVERIFY(project.setClipGrade(
                project.activeTimelineUid(), id, filmLook(), QStringLiteral("Film look")));
        }
        ClipGrade g = filmLook();
        const quint64 n1 = g.nodes.front().id;
        const quint64 n2 = gradeops::addSerialNode(g, n1);
        GradeQualifier& q = g.node(n2)->qualifier;
        q.enabled = true;
        q.hueCenter = 0.5; // the walls
        q.hueWidth = 0.12;
        q.hueSoft = 0.05;
        q.satLow = 0.3;
        q.satHigh = 1.0;
        q.lumLow = 0.02;
        q.lumHigh = 0.6;
        g.node(n2)->params.setBase(gk::Saturation, 1.25);
        const quint64 n3 = gradeops::addSerialNode(g, n2);
        const quint64 w = gradeops::addWindow(g, n3, GradeWindowShape::Circle);
        QVERIFY(w);
        for (GradeWindow& win : g.node(n3)->windows) {
            if (win.id != w)
                continue;
            win.invert = true; // a vignette: darken outside the circle
            win.params.setBase(wk::CenterX, 0.46);
            win.params.setBase(wk::CenterY, 0.5);
            win.params.setBase(wk::Width, 0.75);
            win.params.setBase(wk::Height, 0.95);
            win.params.setBase(wk::SoftOut, 0.25);
        }
        g.node(n3)->params.setBase(gk::GainY, 0.75);
        QVERIFY(project.setClipGrade(
            project.activeTimelineUid(), ids.front(), g, QStringLiteral("Grade")));
        project.timeline()->setPlayhead(2 * fps);
        project.setName(QStringLiteral("Conference Film"));
        saveAndCheck(project, QStringLiteral("readme-color.kkproj"));
    }

    /// The sidecar lists named widgets, tool bar buttons by action id, clips, transitions and
    /// the playhead, in the panel's own coordinates.
    void geometrySidecar()
    {
        TimelineFixture f;
        buildDemoTimeline(f.project); // stand-in solids: add the transition the media gets
        f.project.beginEdit(QStringLiteral("Transition"));
        f.data().videoTracks[0].clips[1].transitionIn
            = EffectRegistry::instance().createTransition(QStringLiteral("cross_dissolve"), 25);
        f.project.endEdit();
        TimelinePanel panel(f.ctx);
        panel.resize(1600, 520);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        panel.timelineWidget()->zoomToFit();
        QTest::qWait(20);
        const QString path = m_tmp.filePath(QStringLiteral("geometry.json"));
        QVERIFY(
            writeScreenshotGeometry(&panel, path, {}, &f.view(), f.project.timeline()->playhead()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject doc = QJsonDocument::fromJson(file.readAll()).object();
        QCOMPARE(doc.value(QStringLiteral("width")).toInt(), 1600);
        auto find = [&](const QString& key, const QString& value) {
            for (const QJsonValue v : doc.value(QStringLiteral("entries")).toArray()) {
                if (v.toObject().value(key).toVariant().toString() == value)
                    return v.toObject();
            }
            return QJsonObject();
        };
        auto rectOf = [](const QJsonObject& o) {
            const QJsonArray r = o.value(QStringLiteral("rect")).toArray();
            return QRect(r[0].toInt(), r[1].toInt(), r[2].toInt(), r[3].toInt());
        };
        const QRect inside(0, 0, 1600, 520);
        const QJsonObject blade = find(QStringLiteral("action"), QStringLiteral("tool.blade"));
        QVERIFY(!blade.isEmpty());
        QVERIFY(inside.contains(rectOf(blade)));
        const QJsonObject slider
            = find(QStringLiteral("name"), QStringLiteral("TimelineZoomSlider"));
        QVERIFY(!slider.isEmpty());
        // V1's first clip starts at frame 0, right of the track headers; the transition at the
        // head of V1's second clip is centred on the cut between the two.
        QJsonObject first, second, transition, playhead;
        for (const QJsonValue v : doc.value(QStringLiteral("entries")).toArray()) {
            const QJsonObject o = v.toObject();
            const QString kind = o.value(QStringLiteral("kind")).toString();
            const bool v1 = o.value(QStringLiteral("track")).toString() == QLatin1String("V1");
            const int index = o.value(QStringLiteral("index")).toInt();
            if (kind == QLatin1String("clip") && v1 && index == 0)
                first = o;
            if (kind == QLatin1String("clip") && v1 && index == 1)
                second = o;
            if (kind == QLatin1String("transition") && v1 && index == 1)
                transition = o;
            if (kind == QLatin1String("playhead"))
                playhead = o;
        }
        QVERIFY(
            !first.isEmpty() && !second.isEmpty() && !transition.isEmpty() && !playhead.isEmpty());
        QCOMPARE(
            first.value(QStringLiteral("text")).toString(), f.view().videoTracks[0].clips[0].name);
        QVERIFY(rectOf(first).left() >= timelinemetrics::kHeaderWidth - 1);
        const int cut = rectOf(second).left();
        QVERIFY(rectOf(transition).left() < cut && rectOf(transition).right() > cut);
        QVERIFY(rectOf(playhead).width() == 1 && inside.contains(rectOf(playhead)));
    }

private:
    QTemporaryDir m_tmp;

    static QString mediaDir() { return qEnvironmentVariable("KK_GUIDE_MEDIA"); }

    /// Imports @p names from KK_GUIDE_MEDIA; false if one is missing.
    static bool importAll(Project& project, std::initializer_list<const char*> names)
    {
        QStringList list;
        for (const char* name : names)
            list << QString::fromLatin1(name);
        return importAll(project, list);
    }

    static bool importAll(Project& project, const QStringList& names)
    {
        const QString dir = mediaDir();
        if (dir.isEmpty())
            return false;
        QStringList paths;
        for (const QString& name : names) {
            const QString path = QDir(dir).filePath(name);
            if (!QFileInfo::exists(path))
                return false;
            paths << path;
        }
        return project.importMedia(paths).importedIds.size() == paths.size();
    }

    /// Checks @p project, saves it into KK_GUIDE_DIR (else a temporary folder) and loads it back.
    void saveAndCheck(Project& project, const QString& file)
    {
        QString why;
        QVERIFY2(editops::checkInvariants(project.timeline()->data(), &why), qPrintable(why));
        QString dir = qEnvironmentVariable("KK_GUIDE_DIR");
        if (dir.isEmpty())
            dir = m_tmp.path();
        QVERIFY(QDir().mkpath(dir));
        const QString path = QDir(dir).filePath(file);
        QVERIFY2(project.save(path, &why), qPrintable(why));
        Project loaded;
        QVERIFY2(loaded.load(path, &why), qPrintable(why));
        QCOMPARE(loaded.timeline()->data().videoTracks.size(),
            project.timeline()->data().videoTracks.size());
        QCOMPARE(loaded.timeline()->data().duration(), project.timeline()->data().duration());
    }
};

QTEST_MAIN(TestGuideDemo)
#include "test_guidedemo.moc"
