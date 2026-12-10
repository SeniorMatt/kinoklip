// SPDX-License-Identifier: GPL-3.0-or-later
// Animated caption styles drawn (spec section 258): every style shows different pixels at two
// times inside a cue, a style None caption does not move, and the viewer, an export render and
// the CPU raster agree.
#include "RenderTestUtil.h"
#include "core/CaptionAnimation.h"
#include "core/Subtitles.h"
#include "render/CaptionRenderer.h"
#include "render/Compositor.h"

using namespace kk;
using namespace kk::test;
using namespace kk::render;
namespace sub = kk::subtitles;

namespace {

constexpr int kStart = 10; ///< the caption starts at frame 10 and lasts 50 frames (2 s)
constexpr int kLength = 50;

TimelineData captioned(const QString& style, const QString& text = QStringLiteral("one two three four"))
{
    TimelineData tl = emptyTimeline(320, 180);
    TrackData st = sub::makeSubtitleTrack();
    st.id = tl.allocateId();
    st.subtitleStyle.setBase(keys::Size, 30);
    st.subtitleStyle.setStatic(keys::Shadow, false);
    st.subtitleStyle.setStatic(sub::AnimStyle, style);
    st.subtitleStyle.setStatic(sub::AnimColor, QColor(255, 0, 0));
    ClipData caption = sub::makeCaption(text, kStart, kLength);
    caption.id = tl.allocateId();
    st.clips.push_back(caption);
    tl.subtitleTracks.push_back(st);
    return tl;
}

QRect brightBox(const QImage& image, int threshold = 200)
{
    QRect box;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (qGray(image.pixel(x, y)) > threshold)
                box |= QRect(x, y, 1, 1);
    return box;
}

/// Pixels that are clearly red (the highlight colour of these tests) and their bounding box.
QRect redBox(const QImage& image, int* count = nullptr)
{
    QRect box;
    int n = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const QRgb p = image.pixel(x, y);
            if (qRed(p) > 200 && qGreen(p) < 80 && qBlue(p) < 80) {
                box |= QRect(x, y, 1, 1);
                ++n;
            }
        }
    if (count)
        *count = n;
    return box;
}

double meanDifference(const QImage& a, const QImage& b)
{
    if (a.size() != b.size())
        return 255;
    double sum = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y);
            const QRgb q = b.pixel(x, y);
            sum += std::abs(qRed(p) - qRed(q)) + std::abs(qGreen(p) - qGreen(q))
                + std::abs(qBlue(p) - qBlue(q));
        }
    return sum / (3.0 * a.width() * a.height());
}

} // namespace

class TestCaptionAnim : public QObject
{
    Q_OBJECT

    std::unique_ptr<Compositor> m_gpu;
    std::unique_ptr<Compositor> m_cpu;

    void backendRows()
    {
        QTest::addColumn<bool>("useGpu");
        QTest::newRow("gpu") << true;
        QTest::newRow("cpu") << false;
    }
    Compositor* backend()
    {
        QFETCH(bool, useGpu);
        if (useGpu && !m_gpu->isGpu())
            return nullptr;
        return useGpu ? m_gpu.get() : m_cpu.get();
    }

private slots:
    void initTestCase()
    {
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

    /// Every animated style looks different early and late in the cue; None does not change.
    void everyStyleMovesInsideACue_data()
    {
        QTest::addColumn<bool>("useGpu");
        QTest::addColumn<QString>("style");
        for (const char* backendName : {"gpu", "cpu"})
            for (const QString& id : sub::captionAnimIds())
                QTest::newRow(qPrintable(QString::fromLatin1(backendName) + QLatin1Char('-') + id))
                    << (backendName[0] == 'g') << id;
    }
    void everyStyleMovesInsideACue()
    {
        QFETCH(bool, useGpu);
        QFETCH(QString, style);
        Compositor* c = useGpu ? m_gpu.get() : m_cpu.get();
        if (useGpu && !c->isGpu())
            QSKIP("no OpenGL");
        const TimelineData tl = captioned(style);
        const QImage early = c->renderImage(snap(tl), kStart + 8);
        const QImage late = c->renderImage(snap(tl), kStart + 40);
        QVERIFY2(!brightBox(early, 60).isEmpty() || !redBox(early).isEmpty() || style == QLatin1String("wordByWord") || style == QLatin1String("typewriter"),
            qPrintable(style));
        QVERIFY2(!brightBox(late, 60).isEmpty(), qPrintable(style));
        if (style == QLatin1String("none"))
            QCOMPARE(meanDifference(early, late), 0.0);
        else
            QVERIFY2(meanDifference(early, late) > 0.05, qPrintable(style));
    }

    void wordHighlightColoursTheSpokenWord()
    {
        const TimelineData tl = captioned(QStringLiteral("wordHighlight"));
        Compositor* c = m_cpu.get();
        int first = 0;
        int last = 0;
        const QRect a = redBox(c->renderImage(snap(tl), kStart + 3), &first);
        const QRect b = redBox(c->renderImage(snap(tl), kStart + 45), &last);
        QVERIFY(first > 20 && last > 20);
        QVERIFY2(b.center().x() > a.center().x() + 40,
            qPrintable(QStringLiteral("%1 -> %2").arg(a.center().x()).arg(b.center().x())));
        // The rest of the line keeps the text colour.
        QVERIFY(!brightBox(c->renderImage(snap(tl), kStart + 3), 200).isEmpty());
    }

    void wordHighlightBoxPutsAColourBehindTheWord()
    {
        TimelineData tl = captioned(QStringLiteral("wordHighlight"));
        tl.subtitleTracks[0].subtitleStyle.setStatic(sub::AnimBox, true);
        int plain = 0;
        int boxed = 0;
        (void)redBox(m_cpu->renderImage(snap(captioned(QStringLiteral("wordHighlight"))), kStart + 3), &plain);
        (void)redBox(m_cpu->renderImage(snap(tl), kStart + 3), &boxed);
        QVERIFY2(boxed > plain * 3, qPrintable(QStringLiteral("%1 vs %2").arg(boxed).arg(plain)));
    }

    void wordByWordAndTypewriterGrow()
    {
        for (const QString& style : {QStringLiteral("wordByWord"), QStringLiteral("typewriter")}) {
            const TimelineData tl = captioned(style);
            const QRect early = brightBox(m_cpu->renderImage(snap(tl), kStart + 14));
            const QRect late = brightBox(m_cpu->renderImage(snap(tl), kStart + 48));
            QVERIFY2(!early.isEmpty(), qPrintable(style));
            QVERIFY2(late.width() > early.width() + 40, qPrintable(style));
            // Hidden letters keep their place: the block's left edge does not move.
            QVERIFY2(std::abs(late.left() - early.left()) < 6, qPrintable(style));
        }
    }

    void popInOvershootsThenSettles()
    {
        const TimelineData tl = captioned(QStringLiteral("popIn"));
        const QRect mid = brightBox(m_cpu->renderImage(snap(tl), kStart + 4), 60); // near the peak
        const QRect done = brightBox(m_cpu->renderImage(snap(tl), kStart + 30), 60);
        QVERIFY(!mid.isEmpty() && !done.isEmpty());
        QVERIFY2(mid.width() > done.width(), qPrintable(QStringLiteral("%1 vs %2").arg(mid.width()).arg(done.width())));
        // Settled: the same as the plain caption.
        QVERIFY(meanDifference(m_cpu->renderImage(snap(tl), kStart + 30),
                    m_cpu->renderImage(snap(captioned(QStringLiteral("none"))), kStart + 30))
            < 0.2);
    }

    void karaokeFillSweepsAcrossTheWords()
    {
        const TimelineData tl = captioned(QStringLiteral("karaokeFill"));
        int a = 0;
        int b = 0;
        int c = 0;
        const QRect r1 = redBox(m_cpu->renderImage(snap(tl), kStart + 8), &a);
        const QRect r2 = redBox(m_cpu->renderImage(snap(tl), kStart + 25), &b);
        const QRect r3 = redBox(m_cpu->renderImage(snap(tl), kStart + 49), &c);
        QVERIFY(a > 10);
        QVERIFY(b > a && c > b);
        QVERIFY(r2.right() > r1.right() && r3.right() > r2.right());
        QCOMPARE(r1.left(), r3.left()); // the fill starts at the left end of the line
    }

    void wordTimesFromTheCaptionDriveTheStyle()
    {
        TimelineData tl = captioned(QStringLiteral("wordHighlight"));
        // The transcription says the last word comes early.
        tl.subtitleTracks[0].clips[0].title.setStatic(
            sub::WordTimes, QStringLiteral("0-100 100-200 200-300 300-400"));
        const QRect late = redBox(m_cpu->renderImage(snap(tl), kStart + 20));
        const TimelineData spread = captioned(QStringLiteral("wordHighlight"));
        const QRect even = redBox(m_cpu->renderImage(snap(spread), kStart + 20));
        QVERIFY(late.center().x() > even.center().x() + 30);
    }

    void rechunkingShowsShortLines()
    {
        TimelineData tl = captioned(QStringLiteral("wordByWord"), QStringLiteral("one two three four five six seven eight"));
        auto& style = tl.subtitleTracks[0].subtitleStyle;
        style.setBase(sub::WordsPerLine, 2);
        style.setBase(sub::MaxLines, 1);
        const QImage first = m_cpu->renderImage(snap(tl), kStart + 45); // end of chunk 1 of 4
        const QImage last = m_cpu->renderImage(snap(tl), kStart + 49);
        // Two words per chunk: a short line.
        QVERIFY(brightBox(last).width() < 200);
        QVERIFY(meanDifference(first, last) > 0.0);
        // Compare with the long line: wider.
        TimelineData plain = captioned(QStringLiteral("none"), QStringLiteral("one two three four five six seven eight"));
        QVERIFY(brightBox(m_cpu->renderImage(snap(plain), kStart + 30)).width() > 250);
    }

    /// The viewer and the export render use the same resolver: same pictures, and the CPU
    /// raster agrees with the GPU one.
    void exportMatchesTheViewer_data() { backendRows(); }
    void exportMatchesTheViewer()
    {
        Compositor* c = backend();
        if (!c)
            QSKIP("no OpenGL");
        for (const QString& style : {QStringLiteral("wordHighlight"), QStringLiteral("popIn"),
                 QStringLiteral("bounce"), QStringLiteral("karaokeFill")}) {
            const TimelineData tl = captioned(style);
            for (const int frame : {kStart + 5, kStart + 30}) {
                const QImage viewer = c->renderImage(snap(tl), frame);
                RenderRequest rq;
                rq.timeline = snap(tl);
                rq.frame = frame;
                rq.outputs = OutputImage;
                rq.subtitles = true; // burn in
                const RenderedFramePtr exported = c->renderAsync(rq).get();
                QVERIFY(exported && exported->ok);
                QCOMPARE(exported->image, viewer);
            }
            const TimelineData t2 = tl;
            if (m_gpu->isGpu()) {
                const double d = meanDifference(m_gpu->renderImage(snap(t2), kStart + 30),
                    m_cpu->renderImage(snap(t2), kStart + 30));
                QVERIFY2(d < 3.0, qPrintable(style + QLatin1Char(' ') + QString::number(d)));
            }
        }
    }

    void theSameFrameTwiceIsIdentical()
    {
        const TimelineData tl = captioned(QStringLiteral("bounce"));
        QCOMPARE(m_cpu->renderImage(snap(tl), kStart + 6), m_cpu->renderImage(snap(tl), kStart + 6));
    }

    void ownStyleOverridesTheTrackStyle()
    {
        TimelineData tl = captioned(QStringLiteral("none"));
        ClipData& caption = tl.subtitleTracks[0].clips[0];
        caption.title.setStatic(sub::AnimStyle, QStringLiteral("karaokeFill"));
        const QImage ignored = m_cpu->renderImage(snap(tl), kStart + 25);
        QCOMPARE(redBox(ignored), QRect());
        caption.title.setStatic(sub::OwnStyle, true);
        caption.title.setStatic(sub::AnimColor, QColor(255, 0, 0));
        QVERIFY(!redBox(m_cpu->renderImage(snap(tl), kStart + 25)).isEmpty());
    }
};

int main(int argc, char** argv)
{
    return kk::test::glTestMain<TestCaptionAnim>(argc, argv);
}
#include "test_captionanim.moc"
