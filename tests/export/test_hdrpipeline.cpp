// SPDX-License-Identifier: GPL-3.0-or-later
// HDR timelines (spec 325): PQ and HLG ramps and BT.2020 colour bars through decode, render and
// encode on both backends, errors in 10-bit code values; no banding; mixed SDR and HDR clips;
// the SDR view; effects with values above reference white; real H.265, AV1 and ProRes files
// checked with ffprobe.
#include "../render/RenderTestUtil.h"
#include "core/EffectRegistry.h"
#include "core/Grade.h"
#include "export/ExportJob.h"
#include "export/HdrConvert.h"
#include "media/HdrToSdr.h"
#include "render/Compositor.h"

#include <QFile>
#include <QFloat16>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <set>

extern "C" {
#include <libavcodec/avcodec.h>
}

using namespace kk;
using namespace kk::test;
using kk::exporter::HdrTransfer;

namespace {

constexpr int kW = 320;
constexpr int kH = 180;
constexpr int kRampRows = 90;
constexpr int kBar = kW / 8;
/// Bars: white, yellow, cyan, green, magenta, red, blue, black (R, G, B on/off).
constexpr int kBars[8][3]
    = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, {1, 0, 1}, {1, 0, 0}, {0, 0, 1}, {0, 0, 0}};

double barLevel(bool pq)
{
    return pq ? 0.58 : 0.75; // about 203 nits in both (BT.2408)
}

int rampCode(bool pq, int x)
{
    const int top = pq ? 723 : 940; // PQ 1000 nits; HLG peak
    return 64 + int(std::lround(double(x) * (top - 64) / (kW - 1)));
}

/// The source signal (0..1, BT.2020) at a pixel.
std::array<double, 3> sourceSignal(bool pq, int x, int y)
{
    if (y < kRampRows) {
        const double v = (rampCode(pq, x) - 64) / 876.0;
        return {v, v, v};
    }
    const int* bar = kBars[x / kBar];
    const double l = barLevel(pq);
    return {bar[0] * l, bar[1] * l, bar[2] * l};
}

/// Pixels compared: every ramp column, the middle of every bar.
std::vector<QPoint> samples()
{
    std::vector<QPoint> out;
    for (int x = 1; x < kW - 1; ++x)
        out.push_back({x, kRampRows / 2});
    for (int b = 0; b < 8; ++b)
        out.push_back({b * kBar + kBar / 2, kRampRows + (kH - kRampRows) / 2});
    return out;
}

/// BT.2100 EOTF / inverse OETF + OOTF, written out here so the test does not lean on the code
/// under test: linear BT.2020 display light, 1.0 = 203 nits.
std::array<double, 3> linearLight(bool pq, const std::array<double, 3>& s)
{
    std::array<double, 3> l {};
    if (pq) {
        for (int i = 0; i < 3; ++i) {
            const double p = std::pow(s[size_t(i)], 1.0 / (2523.0 / 4096 * 128));
            l[size_t(i)] = 10000.0
                * std::pow(std::max(p - 3424.0 / 4096, 0.0)
                          / (2413.0 / 4096 * 32 - 2392.0 / 4096 * 32 * p),
                    16384.0 / 2610)
                / 203.0;
        }
        return l;
    }
    for (int i = 0; i < 3; ++i) {
        const double e = s[size_t(i)];
        l[size_t(i)] = e <= 0.5 ? e * e / 3.0
                                : (std::exp((e - 0.55991073) / 0.17883277) + 0.28466892) / 12.0;
    }
    const double ys = 0.2627 * l[0] + 0.6780 * l[1] + 0.0593 * l[2];
    for (double& v : l)
        v *= ys > 0 ? std::pow(ys, 0.2) * 1000.0 / 203.0 : 0.0;
    return l;
}

/// Linear BT.2020 light of a working pixel.
std::array<double, 3> workingLight(const QImage& image, QPoint at)
{
    const auto* p = reinterpret_cast<const qfloat16*>(image.constScanLine(at.y())) + at.x() * 4;
    const double r = media::extendedSrgbDecode(p[0]);
    const double g = media::extendedSrgbDecode(p[1]);
    const double b = media::extendedSrgbDecode(p[2]);
    return {0.6274039 * r + 0.3292830 * g + 0.0433131 * b,
        0.0690973 * r + 0.9195404 * g + 0.0113623 * b,
        0.0163914 * r + 0.0880133 * g + 0.8955953 * b};
}

double peakValue(const QImage& image)
{
    double peak = 0;
    for (int y = 0; y < image.height(); ++y) {
        const auto* p = reinterpret_cast<const qfloat16*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x, p += 4) {
            for (int c = 0; c < 3; ++c) {
                if (!std::isfinite(float(p[c])))
                    return -1;
                peak = std::max(peak, double(float(p[c])));
            }
        }
    }
    return peak;
}

QJsonObject probeVideo(const QString& path)
{
    QProcess p;
    p.start(QStringLiteral("ffprobe"),
        {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-select_streams"),
            QStringLiteral("v:0"), QStringLiteral("-show_streams"), QStringLiteral("-show_frames"),
            QStringLiteral("-read_intervals"), QStringLiteral("%+#1"), QStringLiteral("-of"),
            QStringLiteral("json"), path});
    if (!p.waitForFinished(60000) || p.exitCode() != 0)
        return {};
    const QJsonObject o = QJsonDocument::fromJson(p.readAllStandardOutput()).object();
    QJsonObject stream = o.value(QStringLiteral("streams")).toArray().at(0).toObject();
    QJsonArray side = stream.value(QStringLiteral("side_data_list")).toArray();
    const QJsonArray frameSide = o.value(QStringLiteral("frames")).toArray().at(0).toObject()
                                     .value(QStringLiteral("side_data_list")).toArray();
    for (const QJsonValue& v : frameSide)
        side.append(v);
    stream[QStringLiteral("side")] = side;
    return stream;
}

QJsonObject sideData(const QJsonObject& stream, const QString& type)
{
    for (const QJsonValue& v : stream.value(QStringLiteral("side")).toArray()) {
        if (v.toObject().value(QStringLiteral("side_data_type")).toString() == type)
            return v.toObject();
    }
    return {};
}

} // namespace

class TestHdrPipeline : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::shared_ptr<MediaPathMap> m_media = std::make_shared<MediaPathMap>();

    /// A lossless 10-bit BT.2020 file with exactly the codes of sourceSignal().
    bool writeSource(bool pq)
    {
        QByteArray raw;
        std::vector<uint16_t> y(kW * kH), u(kW * kH / 4), v(kW * kH / 4);
        for (int row = 0; row < kH; ++row) {
            for (int x = 0; x < kW; ++x) {
                const auto s = sourceSignal(pq, x, row);
                const double luma = 0.2627 * s[0] + 0.6780 * s[1] + 0.0593 * s[2];
                y[size_t(row * kW + x)] = uint16_t(std::lround(64 + 876 * luma));
                if (row % 2 == 0 && x % 2 == 0) {
                    const size_t c = size_t(row / 2 * kW / 2 + x / 2);
                    u[c] = uint16_t(std::lround(512 + 896 * (s[2] - luma) / 1.8814));
                    v[c] = uint16_t(std::lround(512 + 896 * (s[0] - luma) / 1.4746));
                }
            }
        }
        const QString name = pq ? QStringLiteral("pq") : QStringLiteral("hlg");
        QFile f(m_dir.filePath(name + QStringLiteral(".yuv")));
        if (!f.open(QIODevice::WriteOnly))
            return false;
        for (int frame = 0; frame < 25; ++frame) {
            for (const auto* plane : {&y, &u, &v})
                f.write(reinterpret_cast<const char*>(plane->data()), qint64(plane->size() * 2));
        }
        f.close();
        const QString out = m_dir.filePath(name + QStringLiteral(".mkv"));
        const QString tags = QStringLiteral("setparams=color_primaries=bt2020:color_trc=%1:"
                                            "colorspace=bt2020nc:range=tv")
                                 .arg(pq ? QStringLiteral("smpte2084")
                                         : QStringLiteral("arib-std-b67"));
        const int code = QProcess::execute(QStringLiteral("ffmpeg"),
            {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"),
                QStringLiteral("rawvideo"), QStringLiteral("-pix_fmt"),
                QStringLiteral("yuv420p10le"), QStringLiteral("-s"), QStringLiteral("320x180"),
                QStringLiteral("-r"), QStringLiteral("25"), QStringLiteral("-i"), f.fileName(),
                QStringLiteral("-vf"), tags, QStringLiteral("-c:v"), QStringLiteral("ffv1"), out});
        m_media->insert(name, out);
        return code == 0;
    }

    TimelineData hdrTimeline(const QString& media)
    {
        TimelineData tl = emptyTimeline(kW, kH);
        tl.hdr = true;
        addClip(tl, TrackType::Video, 0, mediaClip(tl, media, 0, 25, 0, 1'000'000));
        return tl;
    }

    QImage render(Compositor& compositor, const TimelineData& tl, int frame, bool hdrOutput)
    {
        RenderRequest rq {std::make_shared<const TimelineData>(tl), m_media, frame, {},
            Quality::Full, OutputImage};
        rq.hdrOutput = hdrOutput;
        const auto f = compositor.renderAsync(std::move(rq)).get();
        return f && f->ok ? f->image : QImage();
    }

    static std::unique_ptr<Compositor> backend(bool cpu)
    {
        if (cpu)
            qputenv("KINOKLIP_RENDER", "cpu");
        auto c = std::make_unique<Compositor>();
        qunsetenv("KINOKLIP_RENDER");
        return c;
    }

    static void rows()
    {
        QTest::addColumn<bool>("cpu");
        QTest::addColumn<bool>("pq");
        QTest::newRow("gl pq") << false << true;
        QTest::newRow("gl hlg") << false << false;
        QTest::newRow("cpu pq") << true << true;
        QTest::newRow("cpu hlg") << true << false;
    }

private Q_SLOTS:
    void initTestCase()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()
            || QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty())
            QSKIP("ffmpeg / ffprobe not installed");
        QVERIFY(writeSource(true));
        QVERIFY(writeSource(false));
    }

    void decodeRenderEncode_data() { rows(); }
    void decodeRenderEncode()
    {
        QFETCH(bool, cpu);
        QFETCH(bool, pq);
        auto compositor = backend(cpu);
        const QImage image = render(*compositor,
            hdrTimeline(pq ? QStringLiteral("pq") : QStringLiteral("hlg")), 5, true);
        QCOMPARE(image.format(), QImage::Format_RGBA16FPx4_Premultiplied);

        // Decode + render: working light against the source, as PQ code values.
        double renderError = 0;
        for (const QPoint at : samples()) {
            const auto want = linearLight(pq, sourceSignal(pq, at.x(), at.y()));
            const auto got = workingLight(image, at);
            for (int c = 0; c < 3; ++c) {
                const double a = exporter::pqEncode(want[size_t(c)] * 203.0) * 876;
                const double b = exporter::pqEncode(std::max(got[size_t(c)], 0.0) * 203.0) * 876;
                renderError = std::max(renderError, std::abs(a - b));
            }
        }
        // Encode: the conversion the encoder gets, against the source signal.
        const exporter::SdrToHdr convert(pq ? HdrTransfer::Pq : HdrTransfer::Hlg, true);
        std::vector<uint16_t> rgb(kW * 3);
        double encodeError = 0;
        for (const QPoint at : samples()) {
            convert.convertWorkingRow(
                reinterpret_cast<const uint16_t*>(image.constScanLine(at.y())), rgb.data(), kW);
            const auto want = sourceSignal(pq, at.x(), at.y());
            for (int c = 0; c < 3; ++c) {
                const double got = rgb[size_t(at.x() * 3 + c)] / 65535.0 * 876;
                // Bar channels at zero: PQ and HLG are very steep there, a code is nothing.
                if (want[size_t(c)] > 0.05)
                    encodeError = std::max(encodeError, std::abs(want[size_t(c)] * 876 - got));
            }
        }
        std::set<float> levels;
        const auto* ramp = reinterpret_cast<const qfloat16*>(image.constScanLine(10));
        for (int x = 0; x < kW; ++x)
            levels.insert(float(ramp[x * 4]));
        qInfo("HDR %s %s: render error %.2f PQ codes, encode error %.2f codes, %d ramp levels",
            cpu ? "cpu" : "gl", pq ? "pq" : "hlg", renderError, encodeError, int(levels.size()));
        QVERIFY2(renderError <= (cpu ? 4.0 : 2.0), qPrintable(QString::number(renderError)));
        QVERIFY2(encodeError <= (cpu ? 4.0 : 2.0), qPrintable(QString::number(encodeError)));
        // No banding: an 8-bit step would leave at most 256 levels.
        QVERIFY2(levels.size() >= 300, qPrintable(QString::number(levels.size())));
    }

    void mixedTimeline_data() { rows(); }
    void mixedTimeline()
    {
        QFETCH(bool, cpu);
        QFETCH(bool, pq);
        auto compositor = backend(cpu);
        TimelineData tl = hdrTimeline(pq ? QStringLiteral("pq") : QStringLiteral("hlg"));
        ClipData white = solidClip(tl, Qt::white, 25, 25);
        white.transitionIn = TransitionData {QStringLiteral("cross_dissolve"), 10, {}};
        addClip(tl, TrackType::Video, 0, white);
        // Graphic white is 203 nits (BT.2408).
        const QImage solid = render(*compositor, tl, 40, true);
        QVERIFY(!solid.isNull());
        QVERIFY(std::abs(workingLight(solid, {100, 100})[1] * 203.0 - 203.0) < 1.0);
        // Half way through the dissolve the ramp's highlight is between the two.
        const QImage mid = render(*compositor, tl, 25, true);
        const QImage hdr = render(*compositor, tl, 5, true);
        const QPoint at(kW - 8, 10);
        const double a = workingLight(hdr, at)[1];
        const double b = workingLight(mid, at)[1];
        QVERIFY2(b > 1.2 && b < a, qPrintable(QStringLiteral("%1 %2").arg(a).arg(b)));
    }

    void sdrViewGlMatchesCpu()
    {
        auto gl = backend(false);
        auto cpu = backend(true);
        for (const QString& media : {QStringLiteral("pq"), QStringLiteral("hlg")}) {
            const TimelineData tl = hdrTimeline(media);
            const QImage a = render(*gl, tl, 5, false);
            const QImage b = render(*cpu, tl, 5, false);
            QCOMPARE(a.size(), b.size());
            int worst = 0;
            for (const QPoint at : samples()) {
                const QRgb p = a.pixel(at), q = b.pixel(at);
                worst = std::max({worst, std::abs(qRed(p) - qRed(q)),
                    std::abs(qGreen(p) - qGreen(q)), std::abs(qBlue(p) - qBlue(q))});
            }
            qInfo("HDR SDR view %s: GL vs CPU worst %d / 255", qPrintable(media), worst);
            QVERIFY(worst <= 3);
            // Tone mapped, not clipped: the top of the ramp still rises.
            QVERIFY(qGreen(a.pixel(kW - 3, 10)) > qGreen(a.pixel(kW - 60, 10)));
        }
    }

    void gradeKeepsHighlights_data()
    {
        QTest::addColumn<bool>("cpu");
        QTest::newRow("gl") << false;
        QTest::newRow("cpu") << true;
    }
    void gradeKeepsHighlights()
    {
        QFETCH(bool, cpu);
        auto compositor = backend(cpu);
        TimelineData tl = hdrTimeline(QStringLiteral("pq"));
        const double plain = peakValue(render(*compositor, tl, 5, true));
        ClipData& clip = tl.videoTracks[0].clips[0];
        const quint64 n = gradeops::initialize(clip.grade);
        clip.grade.node(n)->params.setBase(gradekeys::Contrast, 1.2);
        const double graded = peakValue(render(*compositor, tl, 5, true));
        QVERIFY2(plain > 1.9 && graded > plain,
            qPrintable(QStringLiteral("%1 %2").arg(plain).arg(graded)));
    }

    /// Every video effect on an HDR picture: finite results; the log lists which clip at white.
    void effectsOnHdr()
    {
        auto compositor = backend(false);
        const EffectRegistry& fx = EffectRegistry::instance();
        QStringList clamping, keeping;
        for (const EffectDescriptor* d : fx.byCategory(EffectCategory::VideoEffect)) {
            TimelineData tl = hdrTimeline(QStringLiteral("pq"));
            tl.videoTracks[0].clips[0].effects.push_back(fx.createEffect(d->id, tl.allocateId()));
            const double peak = peakValue(render(*compositor, tl, 5, true));
            QVERIFY2(peak >= 0, qPrintable(d->id + QStringLiteral(": not finite or no picture")));
            (peak > 1.05 ? keeping : clamping) << d->id;
        }
        qInfo().noquote() << "HDREFFECTS keep:" << keeping.join(QLatin1Char(' '));
        qInfo().noquote() << "HDREFFECTS clamp:" << clamping.join(QLatin1Char(' '));
        for (const char* id : {"brightness_contrast", "saturation", "sharpen"})
            QVERIFY2(keeping.contains(QLatin1String(id)), id);
    }

    void files_data()
    {
        QTest::addColumn<QString>("codec");
        QTest::addColumn<QString>("container");
        QTest::addColumn<bool>("pq");
        for (const bool pq : {true, false}) {
            const char* t = pq ? "pq" : "hlg";
            QTest::addRow("hevc %s", t) << "hevc" << "mp4" << pq;
            QTest::addRow("av1 %s", t) << "av1" << "mp4" << pq;
            QTest::addRow("prores %s", t) << "prores" << "mov" << pq;
        }
    }
    void files()
    {
        QFETCH(QString, codec);
        QFETCH(QString, container);
        QFETCH(bool, pq);
        if (codec == QLatin1String("av1") && !avcodec_find_encoder_by_name("libsvtav1")
            && !avcodec_find_encoder_by_name("libaom-av1"))
            QSKIP("no AV1 encoder in this FFmpeg build");
        auto compositor = backend(false);
        ExportSettings s;
        s.container = container;
        s.video.codec = codec;
        s.video.colorSpace = ColorSpaceTag::Rec2020;
        s.video.gamma = pq ? GammaTag::Pq : GammaTag::Hlg;
        s.video.quality = 8;
        s.normalize();
        s.audio.enabled = false;
        s.outputPath = m_dir.filePath(codec + (pq ? QLatin1String("pq.") : QLatin1String("hlg."))
            + container);
        ExportJob job(s, std::make_shared<const TimelineData>(
                             hdrTimeline(pq ? QStringLiteral("pq") : QStringLiteral("hlg"))),
            m_media);
        job.setCompositor(compositor.get());
        const ExportResult r = job.run();
        QVERIFY2(r.ok, qPrintable(r.error));

        const QJsonObject v = probeVideo(s.outputPath);
        QCOMPARE(v.value(QStringLiteral("color_primaries")).toString(), QStringLiteral("bt2020"));
        QCOMPARE(v.value(QStringLiteral("color_space")).toString(), QStringLiteral("bt2020nc"));
        QCOMPARE(v.value(QStringLiteral("color_transfer")).toString(),
            pq ? QStringLiteral("smpte2084") : QStringLiteral("arib-std-b67"));
        QVERIFY(v.value(QStringLiteral("pix_fmt")).toString().contains(QLatin1String("10")));
        if (pq) {
            QVERIFY(!sideData(v, QStringLiteral("Mastering display metadata")).isEmpty());
            const QJsonObject light = sideData(v, QStringLiteral("Content light level metadata"));
            const int cll = light.value(QStringLiteral("max_content")).toInt();
            const int fall = light.value(QStringLiteral("max_average")).toInt();
            qInfo("HDR %s measured MaxCLL %d MaxFALL %d", qPrintable(codec), cll, fall);
            QVERIFY2(std::abs(cll - 1000) <= 20, qPrintable(QString::number(cll)));
            QVERIFY2(fall > 100 && fall < 400, qPrintable(QString::number(fall)));
        }

        // The luma of the ramp read back from the file, in code values.
        const QString raw = m_dir.filePath(QStringLiteral("back.yuv"));
        QCOMPARE(QProcess::execute(QStringLiteral("ffmpeg"),
                     {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"),
                         QStringLiteral("-i"), s.outputPath, QStringLiteral("-frames:v"),
                         QStringLiteral("1"), QStringLiteral("-pix_fmt"),
                         QStringLiteral("gray10le"), QStringLiteral("-f"),
                         QStringLiteral("rawvideo"), raw}),
            0);
        QFile f(raw);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray bytes = f.readAll();
        QCOMPARE(bytes.size(), qsizetype(kW * kH * 2));
        // gray10le from a limited-range file is expanded to full range.
        const auto* y = reinterpret_cast<const uint16_t*>(bytes.constData());
        double worst = 0;
        std::set<uint16_t> levels;
        for (int x = 4; x < kW - 4; ++x) {
            const uint16_t got = y[20 * kW + x];
            levels.insert(got);
            worst = std::max(worst, std::abs(got * 876.0 / 1023.0 + 64 - rampCode(pq, x)));
        }
        qInfo("HDR file %s %s: ramp error %.1f codes, %d levels", qPrintable(codec),
            pq ? "pq" : "hlg", worst, int(levels.size()));
        QVERIFY2(worst <= 6, qPrintable(QString::number(worst)));
        QVERIFY(levels.size() >= 200);
    }
};

int main(int argc, char** argv)
{
    return glTestMain<TestHdrPipeline>(argc, argv);
}

#include "test_hdrpipeline.moc"
