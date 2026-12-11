// SPDX-License-Identifier: GPL-3.0-or-later
// Magic Mask with the REAL MobileSAM models (spec 279). Skipped unless both ONNX files are in the
// app's model folder and KK_MM_FRAMES names a folder of PNG frames (f000.png, f001.png, ...).
// KK_MM_DOWNLOAD=1 first fetches missing models the way the app does (ModelDownload: pinned URL,
// size and SHA-256 check). KK_MM_OUT=<folder> receives the masks and overlays to look at.
// KK_MM_POINT=x,y (positive click on frame 0) and KK_MM_BOX=x,y,w,h. The assertions are loose
// (the subject is found, the refined outline stays inside the plain one's neighbourhood); the
// pictures are for people.
#include "app/AppInfo.h"
#include "magicmask/MagicMaskModels.h"
#include "magicmask/MaskPropagation.h"
#include "matting/ModelDownload.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QPainter>
#include <QTest>

using namespace kk::magicmask;

namespace {

QImage overlay(const QImage& rgb, const QImage& mask)
{
    QImage out = rgb.convertToFormat(QImage::Format_RGB888);
    for (int y = 0; y < out.height(); ++y) {
        uchar* d = out.scanLine(y);
        const uchar* m = mask.constScanLine(y);
        for (int x = 0; x < out.width(); ++x) {
            const double a = m[x] / 255.0;
            d[3 * x] = uchar(d[3 * x] * (1 - 0.6 * a) + 255 * 0.6 * a);
            d[3 * x + 1] = uchar(d[3 * x + 1] * (1 - 0.6 * a));
            d[3 * x + 2] = uchar(d[3 * x + 2] * (1 - 0.6 * a));
        }
    }
    return out;
}

/// The picture cut out over mid grey by the mask, to see halos and lost thin parts.
QImage cutout(const QImage& rgb, const QImage& mask)
{
    QImage out = rgb.convertToFormat(QImage::Format_RGB888);
    for (int y = 0; y < out.height(); ++y) {
        uchar* d = out.scanLine(y);
        const uchar* m = mask.constScanLine(y);
        for (int x = 0; x < out.width(); ++x) {
            const double a = m[x] / 255.0;
            for (int c = 0; c < 3; ++c)
                d[3 * x + c] = uchar(d[3 * x + c] * a + 0 * (1 - a));
        }
    }
    return out;
}

} // namespace

class TestMagicMaskReal : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QLatin1String(kk::appinfo::id));
        QCoreApplication::setApplicationName(QLatin1String(kk::appinfo::name));
        if (qEnvironmentVariableIsEmpty("KK_MM_FRAMES"))
            QSKIP("KK_MM_FRAMES is not set");
        if (qEnvironmentVariableIntValue("KK_MM_DOWNLOAD") != 0) {
            for (const auto* model : {&encoderModel(), &decoderModel()}) {
                if (kk::matting::isInstalled(*model))
                    continue;
                kk::matting::ModelDownload dl(*model);
                QEventLoop loop;
                bool ok = false;
                QString msg;
                connect(&dl, &kk::matting::ModelDownload::finished, &loop, [&](bool o, const QString& m) {
                    ok = o;
                    msg = m;
                    loop.quit();
                });
                dl.start();
                loop.exec();
                QVERIFY2(ok, qPrintable(msg));
            }
        }
        if (!modelsInstalled())
            QSKIP("the MobileSAM models are not installed");
        if (!runtimeCompiledIn())
            QSKIP("no ONNX Runtime in this build");
    }

    void realModelFindsTheSubject()
    {
        const QDir frames(qEnvironmentVariable("KK_MM_FRAMES"));
        const QString outDir = qEnvironmentVariable("KK_MM_OUT");
        if (!outDir.isEmpty())
            QDir().mkpath(outDir);
        const QStringList files = frames.entryList({QStringLiteral("f*.png")}, QDir::Files, QDir::Name);
        QVERIFY(!files.isEmpty());
        QVector<QImage> imgs;
        for (const QString& f : files)
            imgs.append(QImage(frames.filePath(f)).convertToFormat(QImage::Format_RGB888));
        const QSize size = imgs.first().size();

        QString why;
        auto seg = createSamSegmenter(kk::matting::modelPath(encoderModel()),
            kk::matting::modelPath(decoderModel()), &why);
        QVERIFY2(seg, qPrintable(why));

        PromptSet prompts;
        const QStringList pt = qEnvironmentVariable("KK_MM_POINT", QStringLiteral("500,500")).split(',');
        prompts.points.append({QPoint(pt[0].toInt(), pt[1].toInt()), true});
        if (qEnvironmentVariableIsSet("KK_MM_NEG")) {
            const QStringList n = qEnvironmentVariable("KK_MM_NEG").split(',');
            prompts.points.append({QPoint(n[0].toInt(), n[1].toInt()), false});
        }
        if (qEnvironmentVariableIsSet("KK_MM_BOX")) {
            const QStringList b = qEnvironmentVariable("KK_MM_BOX").split(',');
            prompts.box = QRect(b[0].toInt(), b[1].toInt(), b[2].toInt(), b[3].toInt());
        }

        QMap<int, QImage> plain, refined;
        for (int pass = 0; pass < 2; ++pass) {
            PropagateOptions o;
            o.startFrame = 0;
            o.firstFrame = 0;
            o.lastFrame = int(imgs.size()) - 1;
            if (pass == 1) {
                o.refineRadius = kRefineRadiusFor(std::max(size.width(), size.height()));
                o.refineEps = qEnvironmentVariableIsSet("KK_MM_EPS") ? qEnvironmentVariable("KK_MM_EPS").toFloat() : kRefineEps;
            }
            auto& dst = pass == 0 ? plain : refined;
            o.onMask = [&](int f, const QImage& m) { dst.insert(f, m); };
            const auto src = [&](int f) { return f < imgs.size() ? imgs[f] : QImage(); };
            (void)propagate(*seg, src, prompts, Direction::Forward, o);
        }
        QVERIFY(refined.contains(0) && plain.contains(0));
        for (auto it = refined.cbegin(); it != refined.cend(); ++it) {
            const int f = it.key();
            const double cr = coverage(it.value()), cp = coverage(plain.value(f));
            qInfo("frame %d: coverage plain %.4f refined %.4f iou %.4f", f, cp, cr,
                maskIou(plain.value(f), it.value()));
            QVERIFY(cr > 0.01);
            QVERIFY(maskIou(plain.value(f), it.value()) > 0.75);
            {
                // No halo: nothing of the refined mask beyond the band the guided filter may move.
                const int r = kRefineRadiusFor(std::max(size.width(), size.height()));
                int stray = 0;
                const QImage& m = it.value();
                for (int y = 0; y < m.height(); ++y)
                    for (int x = 0; x < m.width(); ++x)
                        if (m.constScanLine(y)[x] > 8) {
                            bool near = false;
                            for (int yy = std::max(0, y - 2 * r); yy <= std::min(m.height() - 1, y + 2 * r) && !near; yy += 2)
                                for (int xx = std::max(0, x - 2 * r); xx <= std::min(m.width() - 1, x + 2 * r); xx += 2)
                                    if (m.constScanLine(yy)[xx] > 200) {
                                        near = true;
                                        break;
                                    }
                            if (!near)
                                ++stray;
                        }
                qInfo("frame %d: stray pixels away from the subject: %d", f, stray);
            }
            if (!outDir.isEmpty()) {
                const QString n = QStringLiteral("%1/%2").arg(outDir).arg(f, 3, 10, QLatin1Char('0'));
                it.value().save(n + QStringLiteral("_refined.png"));
                plain.value(f).save(n + QStringLiteral("_plain.png"));
                overlay(imgs[f], it.value()).save(n + QStringLiteral("_overlay_refined.png"));
                overlay(imgs[f], plain.value(f)).save(n + QStringLiteral("_overlay_plain.png"));
                cutout(imgs[f], it.value()).save(n + QStringLiteral("_cut_refined.png"));
                cutout(imgs[f], plain.value(f)).save(n + QStringLiteral("_cut_plain.png"));
            }
        }
    }
};

QTEST_MAIN(TestMagicMaskReal)
#include "test_magicmaskreal.moc"
