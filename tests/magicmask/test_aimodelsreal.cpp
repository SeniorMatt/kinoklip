// SPDX-License-Identifier: GPL-3.0-or-later
// The REAL SAM 2.1 and LaMa models (specs 353, 354). Skipped unless they are in the app's model
// folder and KK_AI_FRAMES names a folder of PNG frames (f000.png, f001.png, ...).
// KK_AI_BOX=x,y,w,h outlines the subject on frame 0; KK_AI_OUT=<folder> receives the masks laid
// over the frames and the frames with the subject removed. The assertions are loose; the
// pictures are for people.
#include "app/AppInfo.h"
#include "magicmask/MagicMaskModels.h"
#include "magicmask/MaskPropagation.h"
#include "matting/ModelDownload.h"
#include "removal/FillMath.h"
#include "removal/FillModel.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QPainter>
#include <QTemporaryDir>
#include <QTest>

using namespace kk;

class TestAiModelsReal : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QLatin1String(appinfo::id));
        QCoreApplication::setApplicationName(QLatin1String(appinfo::name));
        if (qEnvironmentVariableIsEmpty("KK_AI_FRAMES"))
            QSKIP("KK_AI_FRAMES is not set");
        const QDir dir(qEnvironmentVariable("KK_AI_FRAMES"));
        const QStringList files = dir.entryList({QStringLiteral("f*.png")}, QDir::Files, QDir::Name);
        for (const QString& f : files)
            m_frames.append(QImage(dir.filePath(f)).convertToFormat(QImage::Format_RGB888));
        QVERIFY(!m_frames.isEmpty());
        m_out = qEnvironmentVariable("KK_AI_OUT");
        if (!m_out.isEmpty())
            QVERIFY(QDir().mkpath(m_out));
    }

    void sam2FollowsTheSubject()
    {
        if (!magicmask::sam2Installed())
            QSKIP("the SAM 2.1 models are not installed");
        QStringList paths;
        for (const matting::ModelInfo& m : magicmask::sam2Models())
            paths << matting::modelPath(m);
        QString why;
        const auto seg = magicmask::createSam2Segmenter(paths, &why);
        QVERIFY2(seg, qPrintable(why));
        magicmask::PromptSet prompts;
        const QStringList b = qEnvironmentVariable("KK_AI_BOX").split(QLatin1Char(','));
        QCOMPARE(b.size(), 4);
        prompts.box = QRect(b[0].toInt(), b[1].toInt(), b[2].toInt(), b[3].toInt());
        magicmask::PropagateOptions o;
        o.lastFrame = int(m_frames.size()) - 1;
        QElapsedTimer timer;
        timer.start();
        m_masks = magicmask::propagate(*seg, [&](int f) { return m_frames.value(f); }, prompts,
            magicmask::Direction::Forward, o);
        qInfo("SAM 2.1: %lld masks, %.2f s a frame", qlonglong(m_masks.size()),
            double(timer.elapsed()) / 1000.0 / double(m_frames.size()));
        QCOMPARE(m_masks.size(), m_frames.size());
        for (auto it = m_masks.cbegin(); it != m_masks.cend(); ++it) {
            QVERIFY(magicmask::coverage(it.value()) > 0.001);
            if (m_out.isEmpty())
                continue;
            QImage red(it.value().size(), QImage::Format_ARGB32);
            red.fill(QColor(255, 0, 0, 150));
            red.setAlphaChannel(scaled(it.value(), 150));
            QImage shown = m_frames[it.key()].convertToFormat(QImage::Format_RGB32);
            QPainter(&shown).drawImage(shown.rect(), red);
            shown.save(QStringLiteral("%1/mask%2.png").arg(m_out).arg(it.key(), 3, 10, QLatin1Char('0')));
        }
    }

    void lamaRemovesTheSubject()
    {
        if (m_masks.isEmpty())
            QSKIP("no masks");
        if (!matting::isInstalled(removal::fillModel()))
            QSKIP("the LaMa model is not installed");
        QString why;
        const auto painter
            = removal::createLamaInpainter(matting::modelPath(removal::fillModel()), &why);
        QVERIFY2(painter, qPrintable(why));
        QTemporaryDir work;
        int written = 0;
        removal::FillJobInput in;
        in.count = int(m_frames.size());
        in.frame = [&](int i) { return m_frames[i]; };
        in.hole = [&](int i, QSize size) {
            return removal::grownMask(m_masks.value(i).scaled(size), 6);
        };
        in.inpainter = painter.get();
        in.workDirectory = work.path();
        in.output = [&](int i, const QImage& fill) {
            ++written;
            QImage shown = m_frames[i].convertToFormat(QImage::Format_RGB32);
            QPainter(&shown).drawImage(shown.rect(), fill);
            return m_out.isEmpty()
                || shown.save(QStringLiteral("%1/fill%2.png").arg(m_out).arg(i, 3, 10, QLatin1Char('0')));
        };
        QElapsedTimer timer;
        timer.start();
        QVERIFY2(removal::fillSequence(in, &why), qPrintable(why));
        qInfo("AI fill: %.2f s a frame", double(timer.elapsed()) / 1000.0 / in.count);
        QCOMPARE(written, in.count);
    }

private:
    static QImage scaled(const QImage& mask, int most)
    {
        QImage out = mask.convertToFormat(QImage::Format_Grayscale8);
        for (int y = 0; y < out.height(); ++y) {
            uchar* line = out.scanLine(y);
            for (int x = 0; x < out.width(); ++x)
                line[x] = uchar(line[x] * most / 255);
        }
        return out;
    }

    QVector<QImage> m_frames;
    QMap<int, QImage> m_masks;
    QString m_out;
};

QTEST_MAIN(TestAiModelsReal)
#include "test_aimodelsreal.moc"
