// SPDX-License-Identifier: GPL-3.0-or-later
// The Color page's Motion Effects (ClipGrade::motion): saved with the grade, and drawn as effects
// in front of the clip's own effects in the render snapshot only.
#include "CoreTestUtils.h"
#include "core/EffectRegistry.h"
#include "core/GradeMotion.h"
#include "core/Serialization.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"

#include <QTest>

using namespace kk;
using namespace kk::test;

class TestGradeMotion : public QObject
{
    Q_OBJECT
private slots:
    void defaultsChangeNothing()
    {
        MotionEffects m;
        QVERIFY(m.isDefault());
        quint64 next = 100;
        QVERIFY(grademotion::effectsOf(m, [&] { return next++; }).isEmpty());
        QVERIFY(!serialization::gradeToJson(ClipGrade {}).contains(QLatin1String("motion")));
    }

    void savedWithTheGrade()
    {
        ClipGrade g;
        g.motion.temporalFrames = 2;
        g.motion.temporalBetter = true;
        g.motion.temporalThreshold = 55;
        g.motion.spatialThreshold = 30;
        g.motion.spatialRadius = 3;
        g.motion.spatialBetter = true;
        g.motion.blurShutter = 180;
        const ClipGrade back = serialization::gradeFromJson(serialization::gradeToJson(g));
        QCOMPARE(back.motion, g.motion);
        // A clip with only Motion Effects (no nodes) is still saved.
        TimelineData tl = kk::test::timeline();
        ClipData c = mediaClip(0, 40);
        c.grade = g;
        editops::overwriteClip(tl, kV1, c);
        TimelineData loaded;
        QString error;
        QVERIFY2(serialization::timelineFromJson(serialization::timelineToJson(tl), loaded, &error),
            qPrintable(error));
        QCOMPARE(loaded.track(kV1)->clips.front().grade.motion, g.motion);
    }

    void effectsInDrawingOrder()
    {
        MotionEffects m;
        m.temporalFrames = 1;
        m.spatialThreshold = 30;
        m.spatialBetter = true; // two passes
        m.blurShutter = 90;
        quint64 next = 100;
        const QVector<EffectInstance> fx = grademotion::effectsOf(m, [&] { return next++; });
        QCOMPARE(fx.size(), 4);
        QCOMPARE(fx[0].type, QString::fromLatin1(fxid::TemporalNoiseReduction));
        QCOMPARE(fx[1].type, QString::fromLatin1(fxid::NoiseReduction));
        QCOMPARE(fx[2].type, QString::fromLatin1(fxid::NoiseReduction));
        QCOMPARE(fx[3].type, QString::fromLatin1(fxid::TemporalMotionBlur));
        QCOMPARE(fx[0].params.value(fxkeys::Threshold, 0, -1), 40.0);
    }

    void onlyTheRenderSnapshotGetsTheEffects()
    {
        Timeline timeline;
        TimelineData& d = timeline.mutableData();
        d = kk::test::timeline();
        ClipData c = mediaClip(0, 40);
        c.effects.append(EffectRegistry::instance().createEffect(QLatin1String(fxid::BoxBlur), 7));
        c.grade.motion.temporalFrames = 1;
        const quint64 id = editops::overwriteClip(d, kV1, c);
        const auto snapshot = timeline.snapshot();
        const ClipData* drawn = editops::clipById(*snapshot, id);
        QVERIFY(drawn);
        QCOMPARE(drawn->effects.size(), 2); // temporal NR first, then the clip's own
        QCOMPARE(drawn->effects[0].type, QString::fromLatin1(fxid::TemporalNoiseReduction));
        QCOMPARE(drawn->effects[1].type, QString::fromLatin1(fxid::BoxBlur));
        QCOMPARE(editops::clipById(timeline.data(), id)->effects.size(), 1); // the edit keeps its own
    }
};

QTEST_GUILESS_MAIN(TestGradeMotion)
#include "test_grademotion.moc"
