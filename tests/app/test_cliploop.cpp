// SPDX-License-Identifier: GPL-3.0-or-later
// Loop on ordinary videos (issue #91): the linked sound loops with the picture, so the pair can
// be trimmed past the media, and the waveform repeats with it.
#include "../panels/PanelTestUtils.h"
#include "app/Theme.h"
#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "ui/common/Resources.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/timeline/TimelineController.h"
#include "ui/timeline/TimelineWidget.h"

#include <QCheckBox>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTest>
#include <QUndoStack>

using namespace kk;
using namespace kk::test;

class TestClipLoop : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_cliploop"));
        QSettings().clear();
        initResources();
        theme::apply(*qApp);
    }

    void aVideoWithSoundCanBeExtendedAndRepeats()
    {
        PanelFixture f;
        const quint64 v = f.addClip({TrackType::Video, 0}, 0, 50);
        const quint64 a = f.addClip({TrackType::Audio, 0}, 0, 50);
        f.project.beginEdit(QStringLiteral("setup"));
        MediaItem item;
        QTemporaryFile onDisk; // offline media has no waveform
        QVERIFY(onDisk.open());
        item.path = onDisk.fileName();
        item.name = QStringLiteral("a");
        item.info.valid = item.info.hasVideo = item.info.hasAudio = true;
        item.info.durationUs = 2'000'000;
        const QString media = f.project.mediaPool()->addItem(item);
        TimelineData& data = f.project.timeline()->mutableData();
        for (const quint64 id : {v, a}) {
            editops::clipById(data, id)->mediaId = media;
            editops::clipById(data, id)->sourceDurationUs = 2'000'000; // the 50 frames it has
        }
        editops::linkClips(data, {v, a});
        f.project.endEdit();

        InspectorPanel panel(f.ctx);
        f.selection.selectClip(v); // only the picture is selected
        auto* loop = panel.findChild<QCheckBox*>(QStringLiteral("ClipLoop"));
        QVERIFY(loop && loop->isEnabled());
        loop->click();
        QVERIFY(f.clip(v)->loop);
        QVERIFY(f.clip(a)->loop);

        f.project.beginEdit(QStringLiteral("trim"));
        TimelineData& edit = f.project.timeline()->mutableData();
        QCOMPARE(editops::trimTail(edit, v, 100, false), 100);
        QCOMPARE(editops::trimTail(edit, a, 100, false), 100);
        f.project.endEdit();
        // Past the media the first frames come again.
        QCOMPARE(f.clip(v)->sourceTimeUsAt(60, data.fps), int64_t(400'000));
        QCOMPARE(f.clip(a)->sourceTimeUsAt(110, data.fps), int64_t(400'000));

        // The waveform is asked for one round of the media at a time.
        TimelineController controller(f.ctx);
        TimelineWidget view(f.ctx, &controller);
        view.setThumbnailProvider({});
        QVector<double> starts;
        view.setWaveformProvider(
            [&](const QString&, double startUs, double, int n, float* peaks, float* rms) {
                starts.append(startUs);
                std::fill(peaks, peaks + n, 0.5f);
                std::fill(rms, rms + n, 0.25f);
                return true;
            });
        view.resize(1200, 500);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        view.zoomToFit();
        view.grab();
        QVERIFY(!starts.isEmpty());
        int rounds = 0;
        for (const double us : std::as_const(starts)) {
            QVERIFY2(us < 2'000'000.0, qPrintable(QString::number(us)));
            rounds += us < 1.0 ? 1 : 0;
        }
        QVERIFY(rounds >= 2);

        // Off again: both end where the media ends.
        loop->click();
        QCOMPARE(f.clip(v)->duration, 50);
        QCOMPARE(f.clip(a)->duration, 50);
    }
};

QTEST_MAIN(TestClipLoop)
#include "test_cliploop.moc"
