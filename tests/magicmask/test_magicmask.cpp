// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of Magic Mask's logic (spec 226) with a stand-in segmenter, so no model is needed: the
// prompts made from a mask, a mask following a moving square forwards and backwards, stopping
// when the subject leaves, cancel, the model catalogue and the download host rules.
#include "magicmask/MagicMaskModels.h"
#include "magicmask/MaskPropagation.h"
#include "magicmask/Sam2Memory.h"
#include "matting/MatteMath.h"

#include <QPainter>
#include <cmath>
#include <QTest>

using namespace kk::magicmask;
using kk::magicmask::kRefineEps;
using kk::magicmask::kRefineRadius;

namespace {

constexpr int kW = 160, kH = 90, kSide = 24;

/// A grey picture with a red square whose left edge is at 10 + 4 * frame (gone after frame 25).
QImage frameWithSquare(int frame)
{
    QImage i(kW, kH, QImage::Format_RGB888);
    i.fill(QColor(90, 90, 90));
    const int x = 10 + 4 * frame;
    if (x + kSide <= kW) {
        QPainter p(&i);
        p.fillRect(QRect(x, 30, kSide, kSide), QColor(220, 20, 20));
    }
    return i;
}

/// Selects the pixels that have the colour under the first positive point.
class ColourSegmenter final : public MaskSegmenter
{
public:
    bool setImage(const QImage& rgb) override
    {
        m_image = rgb;
        ++images;
        return !rgb.isNull();
    }
    QImage mask(const PromptSet& prompts, const QImage& prior) override
    {
        if (prompts.points.isEmpty())
            return {};
        if (!prior.isNull())
            ++hints;
        const QColor c = m_image.pixelColor(prompts.points.first().pos);
        if (c == QColor(90, 90, 90)) // the background is never the subject
        {
            QImage none(m_image.size(), QImage::Format_Grayscale8);
            none.fill(0);
            return none;
        }
        QImage m(m_image.size(), QImage::Format_Grayscale8);
        m.fill(0);
        for (int y = 0; y < m.height(); ++y)
            for (int x = 0; x < m.width(); ++x)
                if (m_image.pixelColor(x, y) == c)
                    m.scanLine(y)[x] = 255;
        return m;
    }
    int images = 0, hints = 0;

private:
    QImage m_image;
};

/// Like ColourSegmenter, but with a hint it answers a 3 x 3 blob (a model that drifts); asked
/// with the box alone it finds the whole subject.
class DriftingSegmenter final : public MaskSegmenter
{
public:
    bool setImage(const QImage& rgb) override
    {
        m_image = rgb;
        return !rgb.isNull();
    }
    QImage mask(const PromptSet& prompts, const QImage& prior) override
    {
        QImage m(m_image.size(), QImage::Format_Grayscale8);
        m.fill(0);
        if (!prior.isNull() && !prompts.points.isEmpty()) {
            ++drifted;
            for (int y = 40; y < 43; ++y)
                for (int x = 20; x < 23; ++x)
                    m.scanLine(y)[x] = 255;
            return m;
        }
        ++recovered;
        if (prompts.box.isNull() && prompts.points.isEmpty())
            return m;
        // (A real model finds the subject near the box; the stand-in looks at the whole picture.)
        for (int y = 0; y < m.height(); ++y)
            for (int x = 0; x < m.width(); ++x)
                if (m_image.pixelColor(x, y) == QColor(220, 20, 20))
                    m.scanLine(y)[x] = 255;
        return m;
    }
    int drifted = 0, recovered = 0;

private:
    QImage m_image;
};

QImage truth(int frame)
{
    QImage m(kW, kH, QImage::Format_Grayscale8);
    m.fill(0);
    const int x = 10 + 4 * frame;
    for (int yy = 30; yy < 30 + kSide; ++yy)
        for (int xx = x; xx < x + kSide && xx < kW; ++xx)
            m.scanLine(yy)[xx] = 255;
    return m;
}

/// A stand-in with a memory: it follows the red square by itself once outlined.
class MemorySegmenter final : public MaskSegmenter
{
public:
    bool setImage(const QImage& rgb) override
    {
        m_image = rgb;
        return !rgb.isNull();
    }
    QImage mask(const PromptSet&, const QImage&) override
    {
        ++asked;
        return red();
    }
    bool remember() override { return true; }
    QImage follow() override
    {
        ++followed;
        return red();
    }
    int asked = 0, followed = 0;

private:
    QImage red() const
    {
        QImage m(m_image.size(), QImage::Format_Grayscale8);
        for (int y = 0; y < m.height(); ++y)
            for (int x = 0; x < m.width(); ++x) {
                const QColor c = m_image.pixelColor(x, y);
                m.scanLine(y)[x] = c.red() > 150 && c.green() < 90 ? 255 : 0;
            }
        return m;
    }
    QImage m_image;
};

} // namespace

class TestMagicMask : public QObject
{
    Q_OBJECT
private slots:
    void promptsFromMaskFindBoxAndInnerPoint()
    {
        const PromptSet p = promptsFromMask(truth(5), 0);
        QCOMPARE(p.box, QRect(30, 30, kSide, kSide));
        QCOMPARE(p.points.size(), 1);
        QVERIFY(QRect(30, 30, kSide, kSide).contains(p.points[0].pos));
        // Deep inside, not at the edge.
        QVERIFY(QRect(36, 36, 12, 12).contains(p.points[0].pos));
        QVERIFY(promptsFromMask(QImage()).isEmpty());
        QImage empty(kW, kH, QImage::Format_Grayscale8);
        empty.fill(0);
        QVERIFY(promptsFromMask(empty).isEmpty());
    }

    void iouAndCoverage()
    {
        QCOMPARE(maskIou(truth(0), truth(0)), 1.0);
        QCOMPARE(maskIou(truth(0), truth(20)), 0.0);
        QVERIFY(maskIou(truth(0), truth(1)) > 0.7);
        QCOMPARE(coverage(truth(0)), double(kSide * kSide) / (kW * kH));
        QCOMPARE(coverage(QImage()), 0.0);
    }

    void followsTheSquareForwards()
    {
        ColourSegmenter seg;
        PromptSet prompts;
        prompts.points.push_back({QPoint(10 + 12, 42), true});
        PropagateOptions o;
        o.startFrame = 0;
        o.lastFrame = 10;
        const auto masks = propagate(seg, frameWithSquare, prompts, Direction::Forward, o);
        QCOMPARE(masks.size(), 11);
        for (auto it = masks.begin(); it != masks.end(); ++it)
            QVERIFY2(
                maskIou(it.value(), truth(it.key())) > 0.95, qPrintable(QString::number(it.key())));
        QCOMPARE(seg.images, 11);
        QCOMPARE(seg.hints, 10); // every frame after the first got the previous mask as a hint
    }

    void followsBackwards()
    {
        ColourSegmenter seg;
        PromptSet prompts;
        prompts.points.push_back({QPoint(10 + 4 * 10 + 12, 42), true});
        PropagateOptions o;
        o.startFrame = 10;
        o.firstFrame = 0;
        o.lastFrame = 20;
        const auto masks = propagate(seg, frameWithSquare, prompts, Direction::Backward, o);
        QCOMPARE(masks.size(), 11);
        QVERIFY(masks.contains(0) && masks.contains(10) && !masks.contains(11));
        QVERIFY(maskIou(masks[0], truth(0)) > 0.95);
    }

    void aDriftingModelIsAskedAgainWithTheBox()
    {
        DriftingSegmenter seg;
        PromptSet prompts;
        prompts.box = QRect(5, 25, 40, 36); // around the square of frame 0 (x 10..33, y 30..53)
        PropagateOptions o;
        o.lastFrame = 6;
        const auto masks = propagate(seg, frameWithSquare, prompts, Direction::Forward, o);
        QCOMPARE(masks.size(), 7);
        QVERIFY(seg.drifted >= 6);
        for (auto it = masks.begin(); it != masks.end(); ++it)
            QVERIFY2(
                maskIou(it.value(), truth(it.key())) > 0.9, qPrintable(QString::number(it.key())));
    }

    void stopsWhenTheSubjectLeaves()
    {
        ColourSegmenter seg;
        PromptSet prompts;
        prompts.points.push_back({QPoint(22, 42), true});
        PropagateOptions o;
        o.startFrame = 0;
        o.lastFrame = 60;
        const auto masks = propagate(seg, frameWithSquare, prompts, Direction::Forward, o);
        // The square leaves the picture after frame 33 (x + 24 > 160 from frame 34).
        QVERIFY(masks.size() > 20 && masks.size() < 40);
        QVERIFY(!masks.contains(40));
    }

    void aModelWithAMemoryKeepsLookingForTheSubject()
    {
        MemorySegmenter s;
        PromptSet p;
        p.points.push_back({QPoint(20, 40), true});
        PropagateOptions o;
        o.lastFrame = 20;
        // Out of sight on frames 5 to 8, then back.
        const auto frames = [](int f) { return frameWithSquare(f >= 5 && f <= 8 ? 40 : f); };
        const auto masks = propagate(s, frames, p, Direction::Forward, o);
        QCOMPARE(masks.size(), 21);
        QCOMPARE(s.asked, 1); // the prompts are used once, then the memory
        QCOMPARE(s.followed, 20);
        QCOMPARE(coverage(masks.value(6)), 0.0);
        QVERIFY(coverage(masks.value(12)) > 0.02);
        // Gone for good: the track ends at the last frame that showed it.
        MemorySegmenter gone;
        o.maxFramesGone = 3;
        const auto ended = propagate(gone,
            [](int f) { return frameWithSquare(f >= 5 ? 40 : f); }, p, Direction::Forward, o);
        QCOMPARE(ended.size(), 5);
    }

    void theMemoryBankIsLaidOutForTheModel()
    {
        constexpr int tokens = 4, c = kSam2MemoryChannels;
        std::vector<float> temporal(size_t(7) * c);
        for (int row = 0; row < 7; ++row)
            std::fill_n(temporal.begin() + size_t(row) * c, c, 100.0f * row);
        Sam2Memory memory(tokens, temporal);
        auto frame = [](float v) {
            Sam2Frame f;
            f.tokens.assign(size_t(tokens) * c, v);
            f.positions.assign(size_t(tokens) * c, 0.0f);
            f.pointer.fill(v);
            return f;
        };
        std::vector<float> m, pos;
        std::vector<float> pointerPositions(size_t(16) * c, 7.0f);
        QVERIFY(!memory.assemble(pointerPositions, m, pos));
        memory.start(frame(1));
        for (int i = 0; i < 20; ++i)
            memory.add(frame(float(10 + i)));
        QVERIFY(memory.assemble(pointerPositions, m, pos));
        QCOMPARE(int(m.size()), (7 * tokens + 64) * c);
        const size_t slot = size_t(tokens) * c;
        // The outlined frame first with the last temporal row, then the six newest, oldest first.
        QCOMPARE(m[0], 1.0f);
        QCOMPARE(pos[0], 600.0f);
        QCOMPARE(m[slot], 24.0f);
        QCOMPARE(pos[slot], 500.0f);
        QCOMPARE(m[6 * slot], 29.0f);
        QCOMPARE(pos[6 * slot], 0.0f);
        // Then the pointers: the outlined frame's, then newest first.
        QCOMPARE(m[7 * slot], 1.0f);
        QCOMPARE(m[7 * slot + 256], 29.0f);
        QCOMPARE(pos[7 * slot], 7.0f);
        const std::vector<float> distances = memory.pointerDistances();
        QCOMPARE(int(distances.size()), 16);
        QCOMPARE(distances[1], 1.0f / 15.0f);
        QCOMPARE(distances[0], 1.0f);
    }

    void aMatteOnlyChangesTheEdgeOfTheSameSubject()
    {
        QImage mask(64, 64, QImage::Format_Grayscale8);
        mask.fill(0);
        QImage matte = mask.copy(), other = mask.copy();
        for (int y = 16; y < 48; ++y)
            for (int x = 16; x < 48; ++x) {
                mask.scanLine(y)[x] = 255;
                matte.scanLine(y)[x] = x < 19 ? 100 : 255; // soft left edge
                other.scanLine(y)[x] = 0;
            }
        matte.scanLine(2)[2] = 255; // another thing far away
        const QImage out = matteEdges(mask, matte, 4);
        QVERIFY(!out.isNull());
        QCOMPARE(int(out.constScanLine(30)[17]), 100);
        QCOMPARE(int(out.constScanLine(2)[2]), 0);
        QVERIFY(matteEdges(mask, other, 4).isNull());
    }

    void cancelStops()
    {
        ColourSegmenter seg;
        PromptSet prompts;
        prompts.points.push_back({QPoint(22, 42), true});
        PropagateOptions o;
        o.lastFrame = 20;
        const auto masks = propagate(seg, frameWithSquare, prompts, Direction::Forward, o,
            [](int done, int) { return done < 3; });
        QCOMPARE(masks.size(), 3);
    }

    void aFrameThatCannotBeDecodedEndsTheTrack()
    {
        ColourSegmenter seg;
        PromptSet prompts;
        prompts.points.push_back({QPoint(22, 42), true});
        PropagateOptions o;
        o.lastFrame = 10;
        const auto masks = propagate(
            seg, [](int f) { return f < 4 ? frameWithSquare(f) : QImage(); }, prompts,
            Direction::Forward, o);
        QCOMPARE(masks.size(), 4);
    }

    void modelCatalogue()
    {
        for (const auto* m : {&encoderModel(), &decoderModel()}) {
            QVERIFY(kk::matting::isAllowedDownloadUrl(m->url));
            QCOMPARE(m->sha256.size(), 64);
            QVERIFY(m->sizeBytes > 1000000);
            QVERIFY(m->licence.contains(QLatin1String("Apache-2.0")));
        }
        QVERIFY(kk::matting::isAllowedDownloadUrl(
            QUrl(QStringLiteral("https://cas-bridge.xethub.hf.co/x"))));
        QVERIFY(!kk::matting::isAllowedDownloadUrl(QUrl(QStringLiteral("https://evilhf.co/x"))));
        QVERIFY(
            !kk::matting::isAllowedDownloadUrl(QUrl(QStringLiteral("http://huggingface.co/x"))));
        QVERIFY(!kk::matting::isAllowedDownloadUrl(
            QUrl(QStringLiteral("https://huggingface.co.evil.example/x"))));
    }

    // #80: the guided-filter refinement moves a sloppy outline onto the edge of the subject. The
    // known shape is a disc; the stand-in model answers with a wobbling, blocky copy of it.
    void edgeRefinementRaisesIou()
    {
        const int w = 512, h = 288;
        QImage picture(w, h, QImage::Format_RGB888);
        picture.fill(QColor(90, 90, 90));
        QImage truthMask(w, h, QImage::Format_Grayscale8);
        truthMask.fill(0);
        QImage sloppy(w, h, QImage::Format_Grayscale8);
        sloppy.fill(0);
        const QPointF c(256, 144);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const double dx = x + 0.5 - c.x(), dy = y + 0.5 - c.y();
                const double r = std::hypot(dx, dy);
                if (r < 80.0)
                    picture.setPixelColor(x, y, QColor(220, 20, 20));
                truthMask.scanLine(y)[x] = r < 80.0 ? 255 : 0;
                // 4 px blocks and a 3 px wobble: what a low-resolution model output looks like.
                const double bx = (x / 4) * 4 + 2 - c.x(), by = (y / 4) * 4 + 2 - c.y();
                const double wobble = 3.0 * std::sin(6.0 * std::atan2(by, bx));
                sloppy.scanLine(y)[x] = std::hypot(bx, by) < 80.0 + wobble ? 255 : 0;
            }
        const double before = maskIou(truthMask, sloppy);
        const QImage refined = kk::matting::refineMatte(sloppy, picture, kRefineRadius, kRefineEps);
        const double after = maskIou(truthMask, refined);
        qInfo("Magic Mask edge IoU: model output %.4f, refined %.4f", before, after);
        QVERIFY(before < 0.99);
        QVERIFY(after > before);
        QVERIFY(after > 0.99);
        // The refined edge is soft (partial coverage on the edge pixels), not a staircase.
        int partial = 0;
        for (int x = 0; x < w; ++x)
            partial += refined.scanLine(144)[x] > 8 && refined.scanLine(144)[x] < 247;
        QVERIFY(partial >= 1);
    }

    void samFailsCleanlyWithoutAFile()
    {
        QString why;
        QVERIFY(!createSamSegmenter(
            QStringLiteral("/nonexistent/a.onnx"), QStringLiteral("/nonexistent/b.onnx"), &why));
        QVERIFY(!why.isEmpty());
    }

    // #80: the guided filter may move the outline but leaves no halo or hole away from it.
    void refinedMaskStaysInTheBandOfTheModelsMask()
    {
        QImage model(80, 60, QImage::Format_Grayscale8);
        model.fill(0);
        for (int y = 20; y < 40; ++y)
            for (int x = 30; x < 50; ++x)
                model.scanLine(y)[x] = 255;
        QImage refined = model;
        refined.scanLine(2)[2] = 90;      // a streak far from the subject
        refined.scanLine(30)[40] = 10;    // a hole deep inside
        refined.scanLine(20)[29] = 128;   // the outline moved by a pixel: allowed
        refined.scanLine(30)[51] = 200;   // within the band: allowed
        const QImage out = keepWithinBand(refined, model, 4);
        QCOMPARE(int(out.scanLine(2)[2]), 0);
        QCOMPARE(int(out.scanLine(30)[40]), 255);
        QCOMPARE(int(out.scanLine(20)[29]), 128);
        QCOMPARE(int(out.scanLine(30)[51]), 200);
        QVERIFY(keepWithinBand(refined, model, 0).constScanLine(2)[2] == 90); // no radius: as it is
    }

    // The SAM hint of a non-square picture sits in the top left at the model's scale (the real
    // model showed a ghost of the subject, stretched and shifted, on every frame after the first).
    void samHintKeepsTheAspectOfThePicture()
    {
        QImage prior(1024, 576, QImage::Format_Grayscale8); // 16:9: the model's picture is 1024 x 576
        prior.fill(0);
        for (int y = 0; y < 576; ++y)
            for (int x = 0; x < 512; ++x) // the left half
                prior.scanLine(y)[x] = 255;
        float has = -1;
        const std::vector<float> hint = samMaskHint(prior, 1024, 576, &has);
        QCOMPARE(has, 1.0f);
        QCOMPARE(hint.size(), size_t(kSamHint) * kSamHint);
        QVERIFY(hint[size_t(100) * kSamHint + 60] > 0);  // inside the left half
        QVERIFY(hint[size_t(100) * kSamHint + 200] < 0); // right half of the picture
        QVERIFY(hint[size_t(200) * kSamHint + 60] < 0);  // below the picture: padding
        float none = -1;
        const std::vector<float> empty = samMaskHint(QImage(), 1024, 576, &none);
        QCOMPARE(none, 0.0f);
        QCOMPARE(empty[0], 0.0f);
    }
};

QTEST_MAIN(TestMagicMask)
#include "test_magicmask.moc"
