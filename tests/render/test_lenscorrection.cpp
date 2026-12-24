// SPDX-License-Identifier: GPL-3.0-or-later
// Lens correction (spec 374): the profile reader, the documented lens models, the inverse,
// GPU against CPU, saving and that neutral settings change nothing.
#include "RenderTestUtil.h"

#include "core/EffectRegistry.h"
#include "core/LensDb.h"
#include "core/LensWarp.h"
#include "core/ParamKeys.h"
#include "core/Serialization.h"
#include "core/VideoEffectKeys.h"
#include "media/LensMetadata.h"
#include "render/Compositor.h"
#include "ui/common/Resources.h"

#include <QPainter>
#include <QTemporaryDir>

using namespace kk;
using namespace kk::render;
using namespace kk::test;
namespace k = kk::fxkeys;

namespace {

// A sensor of crop 1.5 and aspect 1.5: a 3000 x 2000 picture has its half short side (1000 px)
// as the unit of the distortion and TCA models and its half diagonal as that of vignetting.
const char* const kXml = R"(<lensdatabase version="2">
<mount><name>T</name><compat>U</compat></mount>
<camera><maker>Maker</maker><model>Body</model><mount>T</mount><cropfactor>1.5</cropfactor></camera>
<lens><maker>Maker</maker><model>PT 20mm f/2</model><mount>T</mount><cropfactor>1.5</cropfactor><calibration>
 <distortion model="ptlens" focal="20" a="0.01" b="-0.05" c="0.02"/>
 <tca model="poly3" focal="20" vr="1.002" vb="0.998" br="0.001" bb="-0.001"/>
 <vignetting model="pa" focal="20" aperture="2" distance="1000" k1="-0.4" k2="0.1" k3="0"/>
</calibration></lens>
<lens><maker>Maker</maker><model>Zoom 10-30mm f/4</model><mount>U</mount><cropfactor>1.5</cropfactor><calibration>
 <distortion model="poly3" focal="10" k1="-0.03"/>
 <distortion model="poly3" focal="30" k1="0.01"/>
</calibration></lens>
<lens><maker>Maker</maker><model>Fish 8mm</model><mount>T</mount><type>fisheye</type><cropfactor>1.5</cropfactor><calibration>
 <distortion model="poly3" focal="8" k1="0"/>
</calibration></lens>
</lensdatabase>)";

const QSizeF kContent(3000, 2000);

lens::Settings settingsOf(const lens::Database& db, const char* lensName)
{
    lens::Settings s;
    s.camera = db.camera(QStringLiteral("Maker|Body"));
    s.lens = db.lens(QStringLiteral("Maker|") + QLatin1String(lensName));
    s.autoScale = false;
    return s;
}

EffectInstance lensEffect(TimelineData& tl, const QString& camera, const QString& lensId)
{
    EffectInstance e = EffectRegistry::instance().createEffect(
        QLatin1String(fxid::LensCorrection), tl.allocateId());
    e.params.setStatic(k::LensCamera, camera);
    e.params.setStatic(k::LensModel, lensId);
    return e;
}

} // namespace

class TestLensCorrection : public QObject
{
    Q_OBJECT

    lens::Database m_db;
    std::unique_ptr<Compositor> m_gpu, m_cpu;
    QTemporaryDir m_dir;

    /// A smooth picture with soft rings: every displacement changes it.
    TimelineData timeline()
    {
        TimelineData tl = emptyTimeline(320, 180);
        addClip(tl, TrackType::Video, 0, mediaClip(tl, QStringLiteral("p"), 0, 10));
        return tl;
    }
    QImage render(Compositor& c, const TimelineData& tl)
    {
        auto media = std::make_shared<MediaPathMap>();
        media->insert(QStringLiteral("p"), m_dir.filePath(QStringLiteral("p.png")));
        c.setMediaPaths(media);
        return c.renderImage(snap(tl), 0).convertToFormat(QImage::Format_ARGB32);
    }
    static double meanDifference(const QImage& a, const QImage& b)
    {
        double sum = 0;
        for (int y = 0; y < a.height(); ++y) {
            for (int x = 0; x < a.width(); ++x) {
                const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
                sum += std::abs(qRed(p) - qRed(q)) + std::abs(qGreen(p) - qGreen(q))
                    + std::abs(qBlue(p) - qBlue(q));
            }
        }
        return sum / (3.0 * a.width() * a.height());
    }

private slots:
    void initTestCase()
    {
        kk::initResources();
        m_db.parse(kXml);
        QImage p(320, 180, QImage::Format_RGB32);
        for (int y = 0; y < p.height(); ++y) {
            for (int x = 0; x < p.width(); ++x) {
                const double ring = 127 + 120 * std::sin(std::hypot(x - 160, y - 90) / 6.0);
                p.setPixel(x, y, qRgb(int(ring), x * 255 / 319, y * 255 / 179));
            }
        }
        QVERIFY(p.save(m_dir.filePath(QStringLiteral("p.png"))));
        m_gpu = std::make_unique<Compositor>();
        Compositor::Options cpu;
        cpu.forceCpu = true;
        m_cpu = std::make_unique<Compositor>(cpu);
    }
    void cleanupTestCase()
    {
        m_gpu.reset();
        m_cpu.reset();
    }

    void readsTheProfiles()
    {
        QCOMPARE(m_db.lenses().size(), 3);
        const lens::Camera* body = m_db.camera(QStringLiteral("Maker|Body"));
        QVERIFY(body);
        QCOMPARE(m_db.searchLenses(QStringLiteral("zoom"), body).size(), 1); // compatible mount
        QCOMPARE(m_db.searchLenses(QString(), body).size(), 3);
        const lens::Guess g = m_db.guess({QStringLiteral("MAKER"), QStringLiteral("Body"),
            QStringLiteral("Maker PT 20mm f/2"), 20, 2, 0});
        QVERIFY(g.camera && g.lens);
        QCOMPARE(g.lens->model, QStringLiteral("PT 20mm f/2"));
    }

    void shippedDatabase()
    {
        const lens::Database& db = lens::Database::instance();
        QVERIFY(db.cameras().size() > 500);
        QVERIFY(db.lenses().size() > 1000);
        const lens::Guess g = db.guess(
            {QStringLiteral("GoPro"), QStringLiteral("Hero11 Black"), {}, 0, 0, 0});
        QVERIFY(g.camera && g.lens);
        lens::Settings s;
        s.camera = g.camera;
        s.lens = g.lens;
        const lens::Warp w = lens::makeWarp(s, QSizeF(1920, 1080));
        QVERIFY(!w.identity);
        // Every point of the border reads inside the picture (auto scale).
        for (double x = -960; x <= 960; x += 96) {
            const QPointF at = w.source(QPointF(x, -540));
            QVERIFY(std::abs(at.x()) <= 961 && std::abs(at.y()) <= 541);
        }
    }

    void documentedModels()
    {
        lens::Settings s = settingsOf(m_db, "PT 20mm f/2");
        const lens::Warp w = lens::makeWarp(s, kContent);
        const double a = 0.01, b = -0.05, c = 0.02, d = 1 - a - b - c;
        for (double q : {100.0, 500.0, 900.0, 1500.0}) {
            const double n = q / 1000 / d;
            const double green = 1000 * n * (a * n * n * n + b * n * n + c * n + d);
            QVERIFY(std::abs(w.source(QPointF(q, 0), 1).x() - green) < 0.02);
            const double h = green / 1000;
            QVERIFY(std::abs(w.source(QPointF(q, 0), 0).x() - green * (1.002 + 0.001 * h * h)) < 0.02);
            QVERIFY(std::abs(w.source(QPointF(q, 0), 2).x() - green * (0.998 - 0.001 * h * h)) < 0.02);
            const double r = green / std::hypot(1500.0, 1000.0);
            const double f = 1 - 0.4 * r * r + 0.1 * r * r * r * r;
            QVERIFY(std::abs(w.gain(QPointF(q, 0)) - std::pow(f, -1 / 2.2)) < 1e-4);
        }
        // Half strength bends half as far.
        s.distortion = 0.5;
        s.chroma = s.vignetting = 0;
        const double full = w.source(QPointF(900, 0)).x();
        const double half = lens::makeWarp(s, kContent).source(QPointF(900, 0)).x();
        QVERIFY(std::abs(half - (900 + full) / 2) < 0.02);
    }

    void interpolatesBetweenFocalLengths()
    {
        lens::Distortion d;
        const lens::Lens* zoom = m_db.lens(QStringLiteral("Maker|Zoom 10-30mm f/4"));
        QVERIFY(lens::interpolate(*zoom, 1.5, 20, &d, nullptr));
        // term · focal is linear between two points.
        QVERIFY(std::abs(d.k[0] - (-0.03 * 10 + 0.01 * 30) / 2 / 20) < 1e-12);
        QVERIFY(lens::interpolate(*zoom, 1.5, 10, &d, nullptr));
        QCOMPARE(d.k[0], -0.03);
    }

    void straightensFisheye()
    {
        lens::Settings s = settingsOf(m_db, "Fish 8mm");
        const lens::Warp w = lens::makeWarp(s, kContent);
        const double f = 8 / (std::hypot(36.0, 24.0) / 1.5) * std::hypot(3000.0, 2000.0); // px
        for (double q : {200.0, 1000.0, 1700.0})
            QVERIFY(std::abs(w.source(QPointF(q, 0)).x() - f * std::atan(q / f)) < 0.05);
        s.rectilinear = false;
        QVERIFY(lens::makeWarp(s, kContent).identity);
    }

    void inverseUndoesTheCorrection_data()
    {
        QTest::addColumn<QByteArray>("lensName");
        QTest::addColumn<double>("manual");
        QTest::newRow("ptlens") << QByteArray("PT 20mm f/2") << 0.0;
        QTest::newRow("fisheye") << QByteArray("Fish 8mm") << 0.0;
        QTest::newRow("manual barrel") << QByteArray() << 0.8;
        QTest::newRow("manual pincushion") << QByteArray() << -0.8;
    }
    void inverseUndoesTheCorrection()
    {
        QFETCH(QByteArray, lensName);
        QFETCH(double, manual);
        lens::Settings s = settingsOf(m_db, lensName.constData());
        s.manual = manual;
        s.vignetting = 0;
        s.autoScale = false;
        const lens::Warp forward = lens::makeWarp(s, kContent);
        s.addDistortion = true;
        const lens::Warp back = lens::makeWarp(s, kContent);
        QVERIFY(!forward.identity);
        for (int c = 0; c < 3; ++c) {
            for (const QPointF p : {QPointF(30, 20), QPointF(400, -300), QPointF(-800, 500),
                     QPointF(1000, 700)}) {
                const QPointF photo = forward.source(p, c);
                const QPointF again = back.source(photo, c);
                QVERIFY2(std::hypot(again.x() - p.x(), again.y() - p.y()) < 0.1,
                    qPrintable(QStringLiteral("%1 %2 -> %3 %4").arg(p.x()).arg(p.y()).arg(again.x()).arg(again.y())));
            }
        }
    }

    void gpuEqualsCpu_data()
    {
        QTest::addColumn<bool>("clipSlider");
        QTest::newRow("profile") << false;
        QTest::newRow("clip distortion") << true;
    }
    void gpuEqualsCpu()
    {
        QFETCH(bool, clipSlider);
        const QImage plain = render(*m_cpu, timeline());
        TimelineData tl = timeline();
        ClipData& clip = tl.videoTracks[0].clips[0];
        if (clipSlider) {
            clip.transform.setBase(keys::LensDistortion, 0.7);
        } else {
            const lens::Guess g = lens::Database::instance().guess(
                {QStringLiteral("GoPro"), QStringLiteral("Hero11 Black"), {}, 0, 0, 0});
            QVERIFY(g.lens);
            clip.effects.append(lensEffect(tl, g.camera->id(), g.lens->id()));
        }
        const QImage cpu = render(*m_cpu, tl);
        QVERIFY(meanDifference(cpu, plain) > 3);
        if (!m_gpu->isGpu())
            QSKIP("no OpenGL");
        const QImage gpu = render(*m_gpu, tl);
        QVERIFY2(meanDifference(gpu, cpu) < 2.0, QByteArray::number(meanDifference(gpu, cpu)));
    }

    void neutralChangesNothing()
    {
        for (Compositor* c : {m_cpu.get(), m_gpu.get()}) {
            const QImage plain = render(*c, timeline());
            TimelineData tl = timeline();
            tl.videoTracks[0].clips[0].transform.setBase(keys::LensDistortion, 0.0);
            tl.videoTracks[0].clips[0].effects.append(lensEffect(tl, {}, {}));
            const lens::Database& db = lens::Database::instance();
            const lens::Lens* any = db.searchLenses(QStringLiteral("HERO11"), nullptr).value(0);
            QVERIFY(any);
            EffectInstance off = lensEffect(tl, {}, any->id());
            for (const QString& key : {k::DistortionStrength, k::VignettingStrength, k::ChromaStrength})
                off.params.setBase(key, 0);
            off.params.setStatic(k::Rectilinear, false);
            tl.videoTracks[0].clips[0].effects.append(off);
            QCOMPARE(render(*c, tl), plain);
        }
    }

    void savesAndLoads()
    {
        TimelineData tl = timeline();
        ClipData clip = tl.videoTracks[0].clips[0];
        clip.transform.setBase(keys::LensDistortion, -0.25);
        EffectInstance e = lensEffect(tl, QStringLiteral("Maker|Body"), QStringLiteral("Maker|Fish 8mm"));
        e.params.setStatic(k::LensDirection, fxchoice::LensAdd);
        e.params.setBase(k::LensFocal, 8);
        clip.effects.append(e);
        const ClipData back = serialization::clipFromJson(serialization::clipToJson(clip));
        QCOMPARE(back.transform.value(keys::LensDistortion, 0), -0.25);
        QCOMPARE(back.effects.size(), 1);
        const lens::Settings s = lens::settingsFrom(back.effects[0].params, 0, m_db);
        QVERIFY(s.camera && s.lens && s.addDistortion);
        QCOMPARE(s.focal, 8.0);
    }

    void readsExif()
    {
        // A little-endian TIFF: Make and, in the EXIF directory, the focal length 50/2.
        QByteArray t("II\x2a\x00\x08\x00\x00\x00", 8);
        auto u16 = [&t](quint16 v) { t.append(char(v & 0xff)).append(char(v >> 8)); };
        auto u32 = [&](quint32 v) {
            u16(quint16(v & 0xffff));
            u16(quint16(v >> 16));
        };
        u16(2);
        u16(0x010f), u16(2), u32(6), u32(38); // Make at 38
        u16(0x8769), u16(4), u32(1), u32(44); // EXIF directory at 44
        u32(0);
        t.append("Canon\0", 6);
        u16(1);
        u16(0x920a), u16(5), u32(1), u32(62);
        u32(0);
        u32(50), u32(2);
        const lens::FileMeta m = media::parseExif(t);
        QCOMPARE(m.make, QStringLiteral("Canon"));
        QCOMPARE(m.focal, 25.0);
        QCOMPARE(media::parseExif(t.left(20)).focal, 0.0);
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestLensCorrection>(argc, argv);
}

#include "test_lenscorrection.moc"
