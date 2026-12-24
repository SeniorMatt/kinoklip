// SPDX-License-Identifier: GPL-3.0-or-later
// Spec 315: Shot Match on synthetic shots with a known cast and exposure difference and on
// different subjects, the colour chart solve with noise, and clip groups and Remote versions
// (render order on the CPU and the GPU, save and load, undo, pasting across timelines).
#include "RenderTestUtil.h"
#include "core/GradeGroups.h"
#include "core/Project.h"
#include "core/Serialization.h"
#include "core/Timeline.h"
#include "render/ColorMatch.h"
#include "render/Compositor.h"
#include "render/GradeEval.h"
#include "ui/color/ShotMatch.h"

#include <QPainter>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QUndoStack>

using namespace kk;
using namespace kk::test;
namespace colormatcher = kk::colormatch;
namespace go = kk::gradeops;
namespace gk = kk::gradekeys;

namespace {

/// A shot: a grey ramp, muted and clearer colours, black bars above and below.
QImage scene(const QList<QColor>& subject)
{
    QImage image(160, 100, QImage::Format_RGB32);
    image.fill(Qt::black);
    QPainter p(&image);
    for (int i = 0; i < 16; ++i) {
        const int v = 30 + i * 12;
        p.fillRect(i * 10, 10, 10, 40, QColor(v, v, v));
    }
    const int w = 160 / int(subject.size());
    for (int i = 0; i < subject.size(); ++i)
        p.fillRect(i * w, 50, w, 40, subject[i]);
    return image;
}

const QList<QColor> kStreet {{150, 120, 100}, {90, 110, 130}, {180, 150, 130}, {100, 100, 80},
    {200, 190, 170}, {60, 70, 90}, {130, 80, 70}, {120, 140, 120}};
const QList<QColor> kForest {{40, 100, 30}, {60, 130, 40}, {90, 150, 60}, {30, 80, 30},
    {70, 120, 30}, {100, 160, 70}, {50, 90, 40}, {80, 110, 50}};
const QList<QColor> kFace {{214, 164, 138}, {196, 145, 118}, {224, 178, 150}, {180, 128, 104},
    {208, 158, 130}, {230, 186, 160}, {170, 118, 96}, {200, 150, 124}};

/// Every channel through (x * gain + lift) ^ power.
QImage shot(const QImage& source, std::array<double, 3> gain, double power = 1.0, double lift = 0.0)
{
    QImage out = source.copy();
    for (int y = 10; y < 90; ++y) { // the bars stay black
        for (int x = 0; x < out.width(); ++x) {
            const QRgb c = out.pixel(x, y);
            const int in[3] = {qRed(c), qGreen(c), qBlue(c)};
            int v[3];
            for (int k = 0; k < 3; ++k) {
                const double f
                    = std::pow(std::max(0.0, in[k] / 255.0 * gain[size_t(k)] + lift), power);
                v[k] = int(std::lround(std::clamp(f, 0.0, 1.0) * 255.0));
            }
            out.setPixel(x, y, qRgb(v[0], v[1], v[2]));
        }
    }
    return out;
}

std::array<double, 3> labOf(const colormatcher::Rgb& encoded)
{
    colormatcher::Rgb linear;
    for (int k = 0; k < 3; ++k)
        linear[size_t(k)] = grademath::chartDecode(grademath::ChartGamma::SRgb, encoded[size_t(k)]);
    return colormatcher::labOfLinear(linear);
}

colormatcher::Rgb rgbAt(const QImage& image, int x, int y)
{
    const QRgb c = image.pixel(x, y);
    return {qRed(c) / 255.0f, qGreen(c) / 255.0f, qBlue(c) / 255.0f};
}

/// Mean Delta E between the pictures (between the bars).
double meanError(const QImage& a, const QImage& b)
{
    double sum = 0;
    int n = 0;
    for (int y = 12; y < 88; y += 3)
        for (int x = 2; x < a.width(); x += 3, ++n)
            sum += colormatcher::deltaE(labOf(rgbAt(a, x, y)), labOf(rgbAt(b, x, y)));
    return sum / n;
}

/// @p target with the match to @p reference applied, through a real corrector node.
QImage matched(const QImage& target, const QImage& reference, colormatcher::Correction* out = nullptr)
{
    std::vector<colormatcher::Rgb> t, r;
    colormatcher::addFrame(target, t);
    colormatcher::addFrame(reference, r);
    const colormatcher::Correction c = colormatcher::solve(t, r);
    if (out)
        *out = c;
    QImage image = target.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (!c.valid)
        return image;
    ClipGrade grade;
    colormatcher::write(c, *grade.node(go::initialize(grade)));
    render::applyGrade(grade, 0, image);
    return image;
}

ClipGrade oneNode(const QString& key, double value)
{
    ClipGrade g;
    const quint64 n = go::initialize(g);
    g.node(n)->params.setBase(key, value);
    return g;
}

ClipData solid(const QColor& color, int64_t start)
{
    ClipData c;
    c.kind = ClipKind::Solid;
    c.solidColor = color;
    c.start = start;
    c.duration = 20;
    return c;
}

/// Adds clips to the project's active timeline as one step; returns their ids.
QVector<quint64> addClips(Project& project, const QVector<ClipData>& clips)
{
    QVector<quint64> ids;
    project.beginEdit(QStringLiteral("Add Clips"));
    TimelineData& tl = project.timeline()->mutableData();
    tl.width = 64;
    tl.height = 36;
    for (const ClipData& c : clips)
        ids.append(editops::overwriteClip(tl, TrackRef {TrackType::Video, 0}, c));
    project.endEdit();
    return ids;
}

} // namespace

class TestColorMatch : public QObject
{
    Q_OBJECT
    std::unique_ptr<Compositor> m_gpu;
    std::unique_ptr<Compositor> m_cpu;

    static QImage render(Compositor& c, std::shared_ptr<const TimelineData> tl, int64_t frame)
    {
        RenderRequest rq;
        rq.timeline = std::move(tl);
        rq.frame = frame;
        rq.outputs = OutputImage;
        const RenderedFramePtr f = c.renderAsync(std::move(rq)).get();
        return f && f->ok ? f->image.convertToFormat(QImage::Format_ARGB32_Premultiplied)
                          : QImage();
    }

private slots:
    void initTestCase()
    {
        m_gpu = std::make_unique<Compositor>();
        Compositor::Options cpu;
        cpu.forceCpu = true;
        m_cpu = std::make_unique<Compositor>(cpu);
    }

    void castAndExposure_data()
    {
        QTest::addColumn<double>("r");
        QTest::addColumn<double>("g");
        QTest::addColumn<double>("b");
        QTest::addColumn<double>("power");
        QTest::addColumn<double>("lift");
        QTest::newRow("warm") << 1.15 << 1.0 << 0.85 << 1.0 << 0.0;
        QTest::newRow("cool and dark") << 0.68 << 0.75 << 0.86 << 1.0 << 0.0;
        QTest::newRow("green and bright") << 1.1 << 1.22 << 1.08 << 1.0 << 0.0;
        QTest::newRow("gamma") << 1.0 << 0.96 << 0.92 << 1.35 << 0.0;
        QTest::newRow("milky blacks") << 0.9 << 0.9 << 0.9 << 1.0 << 0.12;
    }

    void castAndExposure()
    {
        QFETCH(double, r);
        QFETCH(double, g);
        QFETCH(double, b);
        QFETCH(double, power);
        QFETCH(double, lift);
        const QImage reference = scene(kStreet);
        const QImage target = shot(reference, {r, g, b}, power, lift);
        const double before = meanError(target, reference);
        const double after = meanError(matched(target, reference), reference);
        qInfo("mean Delta E %.2f -> %.2f", before, after);
        QVERIFY(before > 3.0);
        QVERIFY2(after < 0.3 * before, qPrintable(QStringLiteral("%1 -> %2").arg(before).arg(after)));
    }

    void neverWorseForTheSameShot()
    {
        const QImage reference = scene(kStreet);
        QVERIFY(meanError(matched(reference, reference), reference) < 0.7);
    }

    void anotherSubjectDoesNotTint()
    {
        // The same light on both: the forest must not turn the face green (or magenta).
        const QImage face = scene(kFace);
        const QImage forest = scene(kForest);
        colormatcher::Correction c;
        const QImage out = matched(face, forest, &c);
        double worst = 0;
        for (int x = 5; x < 160; x += 20) {
            const auto a = labOf(rgbAt(face, x, 70)), b = labOf(rgbAt(out, x, 70));
            const double hue = std::atan2(b[2], b[1]) - std::atan2(a[2], a[1]);
            worst = std::max(worst, std::fabs(hue) * 180.0 / 3.14159265);
        }
        QVERIFY2(worst < 8.0, qPrintable(QString::number(worst)));
        QVERIFY(c.saturation <= 1.3f && c.saturation >= 0.75f);
        for (const float gain : c.gain)
            QVERIFY(gain > 0.7f && gain < 1.45f);
    }

    void tooLittleToJudge()
    {
        QImage black(64, 36, QImage::Format_RGB32);
        black.fill(Qt::black);
        colormatcher::Correction c;
        matched(black, scene(kStreet), &c);
        QVERIFY(!c.valid);
    }

    void chartWithNoise()
    {
        // The chart as a camera with another white balance, mixed channels and less exposure
        // saw it, with noise.
        const double camera[9] = {0.62, 0.08, 0.02, 0.05, 0.55, 0.04, 0.0, 0.07, 0.42};
        QImage picture(320, 200, QImage::Format_RGB32);
        picture.fill(QColor(40, 40, 40));
        QRandomGenerator random(7);
        for (int y = 20; y < 180; ++y) {
            for (int x = 40; x < 280; ++x) {
                const int patch = ((y - 20) / 40) * 6 + (x - 40) / 40;
                const colormatcher::Rgb ref = colormatcher::referenceLinear(patch);
                int v[3];
                for (int k = 0; k < 3; ++k) {
                    const double l = camera[k * 3] * ref[0] + camera[k * 3 + 1] * ref[1]
                        + camera[k * 3 + 2] * ref[2];
                    const float e = grademath::chartEncode(
                        grademath::ChartGamma::Gamma24, float(std::max(0.0, l)));
                    v[k] = std::clamp(int(std::lround(e * 255)) + random.bounded(-4, 5), 0, 255);
                }
                picture.setPixel(x, y, qRgb(v[0], v[1], v[2]));
            }
        }
        const colormatcher::Quad quad {QPointF(40 / 320.0, 0.1), QPointF(280 / 320.0, 0.1),
            QPointF(280 / 320.0, 0.9), QPointF(40 / 320.0, 0.9)};
        const auto g24 = grademath::ChartGamma::Gamma24;
        const colormatcher::ChartSolve s = colormatcher::solveChart(colormatcher::samplePatches(picture, quad), g24, g24);
        QVERIFY(s.valid);
        double before = 0, after = 0;
        for (int i = 0; i < colormatcher::kPatches; ++i) {
            before += s.errorBefore[size_t(i)] / colormatcher::kPatches;
            after += s.errorAfter[size_t(i)] / colormatcher::kPatches;
        }
        qInfo("chart mean Delta E %.2f -> %.2f, exposure %.2f", before, after, s.exposure);
        QVERIFY(after < 2.0 && after < 0.3 * before);
        QVERIFY(s.exposure > 0.3);
        // The node does what the solve says.
        ClipGrade grade;
        colormatcher::write(s, g24, g24, *grade.node(go::initialize(grade)));
        QImage out = picture.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        render::applyGrade(grade, 0, out);
        const auto patches = colormatcher::samplePatches(out, quad);
        for (int i = 0; i < colormatcher::kPatches; ++i)
            for (int k = 0; k < 3; ++k)
                QVERIFY(std::fabs(patches[size_t(i)][size_t(k)]
                            - std::clamp(s.after[size_t(i)][size_t(k)], 0.0f, 1.0f))
                    < 0.03f);
    }

    void perspectiveGrid()
    {
        const colormatcher::Quad q {QPointF(0.1, 0.1), QPointF(0.8, 0.2), QPointF(0.7, 0.9),
            QPointF(0.2, 0.7)};
        const double uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        for (int i = 0; i < 4; ++i)
            QVERIFY(QLineF(colormatcher::gridPoint(q, uv[i][0], uv[i][1]), q[size_t(i)]).length() < 1e-9);
    }

    void shotMatchOfClips()
    {
        Project project;
        const QVector<quint64> ids = addClips(project,
            {solid(QColor(128, 128, 128), 0), solid(QColor(150, 118, 96), 20),
                solid(QColor(90, 90, 110), 40)});
        const quint64 uid = project.activeTimelineUid();
        const auto renderFn = [this](std::shared_ptr<const TimelineData> tl, int64_t frame) {
            return render(*m_cpu, std::move(tl), frame);
        };
        // Cancel: nothing changes.
        const int steps = project.undoStack()->index();
        auto result = shotmatch::run(project, uid, ids[0], {ids[1], ids[2]}, renderFn,
            [](int done, int) { return done < 7; });
        QVERIFY(result.cancelled);
        QCOMPARE(project.undoStack()->index(), steps);
        result = shotmatch::run(project, uid, ids[0], {ids[1], ids[2]}, renderFn);
        QCOMPARE(result.matched, 2);
        QCOMPARE(project.undoStack()->index(), steps + 1); // one step for all
        for (const int64_t frame : {25, 45}) {
            const QImage out = render(*m_cpu, project.timeline()->snapshot(), frame);
            const Px p = px(out, 32, 18);
            QVERIFY2(near(p, 128, 128, 128, 255, 6), describe(p).constData());
        }
        const int nodes = int(project.clipGrade(uid, ids[1]).nodes.size());
        shotmatch::run(project, uid, ids[0], {ids[1]}, renderFn); // replaces its node
        QCOMPARE(int(project.clipGrade(uid, ids[1]).nodes.size()), nodes);
        project.undoStack()->setIndex(steps);
        QVERIFY(project.clipGrade(uid, ids[1]).isEmpty());
    }

    void groupsRenderInOrderAndTravel()
    {
        Project project;
        const QVector<quint64> ids = addClips(
            project, {solid(QColor(100, 100, 100), 0), solid(QColor(100, 100, 100), 20)});
        const quint64 uid = project.activeTimelineUid();
        const quint64 group = project.addGradeGroup(uid, {ids[0]});
        QVERIFY(group != 0);
        QCOMPARE(project.gradeGroups().size(), 1);
        QCOMPARE(project.gradeGroups()[0].name, QStringLiteral("Group 1"));
        QVERIFY(project.setGroupGrade(group, false, oneNode(gk::OffsetY, 0.2), "Pre"));
        QVERIFY(project.setClipGrade(uid, ids[0], oneNode(gk::GainY, 0.5), "Clip"));
        QVERIFY(project.setGroupGrade(group, true, oneNode(gk::OffsetY, 0.1), "Post"));
        // (100 / 255 + 0.2) * 0.5 + 0.1 = 0.396 = 101; any other order differs.
        const QImage cpu = render(*m_cpu, project.timeline()->snapshot(), 5);
        const Px p = px(cpu, 32, 18);
        QVERIFY2(near(p, 101, 101, 101, 255, 2), describe(p).constData());
        QVERIFY(near(px(render(*m_cpu, project.timeline()->snapshot(), 25), 32, 18), 100, 100,
            100, 255, 1)); // not in the group
        if (m_gpu->isGpu()) {
            const Px q = px(render(*m_gpu, project.timeline()->snapshot(), 5), 32, 18);
            QVERIFY2(near(q, p.r, p.g, p.b, p.a, 2), describe(q).constData());
        }
        // Save and load.
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("groups.kkproj"));
        QString error;
        QVERIFY2(project.save(path, &error), qPrintable(error));
        Project loaded;
        QVERIFY2(loaded.load(path, &error), qPrintable(error));
        QCOMPARE(loaded.gradeGroups(), project.gradeGroups());
        QCOMPARE(px(render(*m_cpu, loaded.timeline()->snapshot(), 5), 32, 18).r, p.r);
        // A clip pasted into a new timeline finds its group there.
        const ClipData copy = *editops::clipById(project.timeline()->data(), ids[0]);
        const quint64 other = project.createTimeline(QStringLiteral("Other"));
        QVERIFY(other != 0);
        project.setActiveTimeline(other);
        ClipData pasted = copy;
        pasted.id = 0;
        const QVector<quint64> there = addClips(project, {pasted});
        QCOMPARE(editops::clipById(project.timeline()->data(), there[0])->group, group);
        QCOMPARE(px(render(*m_cpu, project.timeline()->snapshot(), 5), 32, 18).r, p.r);
        // Rename and dissolve reach every timeline; undo brings both back.
        QVERIFY(project.renameGradeGroup(group, QStringLiteral("Night")));
        QCOMPARE(project.timelineData(uid)->gradeGroups[0].name, QStringLiteral("Night"));
        QVERIFY(project.dissolveGradeGroup(group));
        QVERIFY(project.gradeGroups().isEmpty());
        QCOMPARE(editops::clipById(*project.timelineData(uid), ids[0])->group, quint64(0));
        project.undoStack()->undo();
        QCOMPARE(project.timelineData(uid)->gradeGroups.size(), 1);
        QCOMPARE(editops::clipById(*project.timelineData(uid), ids[0])->group, group);
    }

    void remoteVersions()
    {
        Project project;
        ClipData a;
        a.kind = ClipKind::Media;
        a.mediaId = QStringLiteral("media-1");
        a.duration = 20;
        ClipData b = a;
        b.start = 20;
        const QVector<quint64> ids = addClips(project, {a, b});
        const quint64 uid = project.activeTimelineUid();
        const ClipGrade local = oneNode(gk::Saturation, 0.5);
        const ClipGrade shared = oneNode(gk::Saturation, 1.5);
        QVERIFY(project.setClipGrade(uid, ids[1], local, "b"));
        QVERIFY(project.setClipGrade(uid, ids[0], shared, "a"));
        QVERIFY(project.setClipRemoteGrade(uid, ids[0], true));
        QVERIFY(project.setClipRemoteGrade(uid, ids[1], true)); // takes the shared one
        QCOMPARE(project.clipGrade(uid, ids[1]), shared);
        const int steps = project.undoStack()->index();
        const ClipGrade edited = oneNode(gk::Saturation, 0.2);
        QVERIFY(project.setClipGrade(uid, ids[1], edited, "edit"));
        QCOMPARE(project.clipGrade(uid, ids[0]), edited);
        QCOMPARE(project.undoStack()->index(), steps + 1);
        project.undoStack()->undo();
        QCOMPARE(project.clipGrade(uid, ids[0]), shared);
        QVERIFY(project.setClipRemoteGrade(uid, ids[1], false));
        QCOMPARE(project.clipGrade(uid, ids[1]), local);
        QCOMPARE(project.clipGrade(uid, ids[0]), shared);
    }
};

int main(int argc, char** argv) { return kk::test::glTestMain<TestColorMatch>(argc, argv); }
#include "test_colormatch.moc"
