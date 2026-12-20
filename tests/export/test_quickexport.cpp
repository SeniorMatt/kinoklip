// SPDX-License-Identifier: GPL-3.0-or-later
// Quick Export: dialog defaults, the render job takes the chosen preset, and File > Quick Export
// is disabled while the timeline is empty.
#include "../panels/PanelTestUtils.h"
#include "../render/RenderTestUtil.h"
#include "core/EditOps.h"
#include "export/ExportPresets.h"
#include "export/RenderQueue.h"
#include "ui/common/Resources.h"
#include "ui/deliver/QuickExport.h"

#include <QAction>
#include <QComboBox>
#include <QLineEdit>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace kk;
using namespace kk::test;

class TestQuickExport : public QObject
{
    Q_OBJECT

    static void addSolid(PanelFixture& fx)
    {
        fx.project.beginEdit(QStringLiteral("Clip"));
        TimelineData& tl = fx.project.timeline()->mutableData();
        tl.width = 320;
        tl.height = 180;
        tl.fps = {25, 1};
        addClip(tl, TrackType::Video, 0, solidClip(tl, Qt::red, 0, 10));
        fx.project.endEdit();
    }

private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        initResources();
    }

    void dialogDefaults()
    {
        QSettings().remove(QStringLiteral("paths/lastExportDir"));
        PanelFixture fx;
        addSolid(fx);
        RenderQueue queue;
        QuickExportDialog dialog(fx.ctx, queue);
        auto* preset = dialog.findChild<QComboBox*>(QStringLiteral("QuickExportPreset"));
        auto* name = dialog.findChild<QLineEdit*>(QStringLiteral("QuickExportName"));
        auto* folder = dialog.findChild<QLineEdit*>(QStringLiteral("QuickExportFolder"));
        QVERIFY(preset && name && folder);
        QVERIFY(preset->count() >= 3);
        QCOMPARE(preset->itemData(0).toString(), QStringLiteral("youtube_1080p"));
        QVERIFY(!name->text().isEmpty());
        QVERIFY(!folder->text().isEmpty());
        QCOMPARE(dialog.request().presetId, QStringLiteral("youtube_1080p"));
    }

    void jobUsesChosenPreset()
    {
        PanelFixture fx;
        addSolid(fx);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RenderQueue queue;
        QString error;
        const quint64 id = startQuickExport(fx.ctx, queue,
            {QStringLiteral("h265_mp4"), QStringLiteral("clip"), dir.path()}, &error);
        QVERIFY2(id != 0, qPrintable(error));
        const RenderQueue::Job* job = queue.job(id);
        QVERIFY(job);
        ExportSettings expected;
        QVERIFY(ExportPresets().apply(QStringLiteral("h265_mp4"), expected));
        QCOMPARE(job->settings.video.codec, expected.video.codec);
        QCOMPARE(job->settings.container, expected.container);
        QCOMPARE(job->settings.outputPath, dir.filePath(QStringLiteral("clip.mp4")));
        queue.cancel(id);
    }

    void refusesAnEmptyTimelineAndBadInput()
    {
        PanelFixture fx;
        RenderQueue queue;
        QString error;
        QCOMPARE(startQuickExport(fx.ctx, queue,
                     {QStringLiteral("youtube_1080p"), QStringLiteral("x"), QDir::tempPath()}, &error),
            quint64(0));
        QVERIFY(!error.isEmpty());
        addSolid(fx);
        QCOMPARE(startQuickExport(fx.ctx, queue,
                     {QStringLiteral("no_such_preset"), QStringLiteral("x"), QDir::tempPath()}),
            quint64(0));
        QCOMPARE(startQuickExport(fx.ctx, queue,
                     {QStringLiteral("youtube_1080p"), QString(), QDir::tempPath()}),
            quint64(0));
    }

    void actionIsDisabledWithoutATimeline()
    {
        PanelFixture fx;
        QWidget window;
        RenderQueue queue;
        connectQuickExport(fx.ctx, &window, [&queue] { return &queue; });
        QAction* action = fx.actions.action(QStringLiteral("file.quick_export"));
        QVERIFY(action);
        QVERIFY(!action->isEnabled());
        addSolid(fx);
        QVERIFY(action->isEnabled());
    }
};

QTEST_MAIN(TestQuickExport)
#include "test_quickexport.moc"
