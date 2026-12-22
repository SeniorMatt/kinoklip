// SPDX-License-Identifier: GPL-3.0-or-later
// The In and Out animations of titles (render/TextAnimator.h): nothing at the first and last frame,
// the plain title in between, no jump where the animation ends, letters / words / lines and their
// order, clips too short for both, seconds at any frame rate, and old titles that stay as they were.
#include "core/EffectRegistry.h"
#include "core/ParamKeys.h"
#include "core/TitlePresets.h"
#include "render/TextAnimator.h"

#include <QImage>
#include <QPainter>
#include <QTest>

#include <cmath>

using namespace kk;
using namespace kk::render;

namespace {

ClipData title(const QString& text, const QString& in, const QString& out, int64_t frames = 100)
{
    ClipData c;
    c.kind = ClipKind::Title;
    c.duration = frames;
    c.title = EffectRegistry::instance().defaultParams(titles::Text);
    c.title.setStatic(keys::Text, text);
    c.title.setStatic(keys::Font, QStringLiteral("DejaVu Sans"));
    c.title.setStatic(keys::AnimIn, in);
    c.title.setStatic(keys::AnimOut, out);
    return c;
}

QImage draw(const TitleStyle& s)
{
    QImage canvas(s.canvas, QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::transparent);
    const TitleImage t = renderTitle(s);
    if (!t.image.isNull()) {
        QPainter p(&canvas);
        p.drawImage(t.rect.topLeft(), t.image);
    }
    return canvas;
}

QImage frameOf(const ClipData& c, int64_t frame, double fps = 25.0)
{
    return draw(resolveTitleStyle(c, frame, QSize(960, 400), 1.0, fps));
}

double ink(const QImage& image)
{
    double sum = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            sum += qAlpha(image.pixel(x, y));
    return sum / 255.0;
}

double difference(const QImage& a, const QImage& b)
{
    double sum = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x)
            sum += std::abs(qAlpha(a.pixel(x, y)) - qAlpha(b.pixel(x, y)));
    return sum / 255.0;
}

} // namespace

class TestTextAnimator : public QObject
{
    Q_OBJECT
private slots:
    void aTitleWithoutAnimationIsUntouched()
    {
        const ClipData c = title(QStringLiteral("Hello"), QStringLiteral("none"), QStringLiteral("none"));
        QVERIFY(!resolveTitleStyle(c, 0, QSize(960, 400), 1.0).plus.active());
        ClipData old = c; // a title from an older project has none of the keys
        for (const QString& key : {keys::AnimIn, keys::AnimOut, keys::AnimInTime, keys::AnimOutTime,
                 keys::AnimUnit, keys::AnimOrder}) {
            old.title.statics.remove(key);
            old.title.values.remove(key);
        }
        QCOMPARE(resolveTitleStyle(old, 0, QSize(960, 400), 1.0), resolveTitleStyle(c, 0, QSize(960, 400), 1.0));
    }

    void emptyFullEmpty_data()
    {
        QTest::addColumn<QString>("move");
        for (const char* move : {"type", "fade", "rise", "fall", "slide", "pop", "bounce", "spin"})
            QTest::newRow(move) << QString::fromLatin1(move);
    }

    void emptyFullEmpty()
    {
        QFETCH(QString, move);
        const ClipData c = title(QStringLiteral("Hello you"), move, move);
        const QImage plain = frameOf(title(QStringLiteral("Hello you"), QStringLiteral("none"), QStringLiteral("none")), 0);
        QCOMPARE(ink(frameOf(c, 0)), 0.0);
        QCOMPARE(ink(frameOf(c, 99)), 0.0);
        QCOMPARE(frameOf(c, 25), plain); // 1 s at 25 fps
        QCOMPARE(frameOf(c, 50), plain);
        QCOMPARE(frameOf(c, 74), plain);
        const double half = ink(frameOf(c, 12));
        QVERIFY2(half > 0.0 && std::abs(half - ink(plain)) > 1.0, qPrintable(QString::number(half)));
        QVERIFY(ink(frameOf(c, 87)) > 0.0);
    }

    // The animated renderer and the plain one place the text alike, so nothing jumps at the end.
    void noJumpWhenTheAnimationEnds_data()
    {
        QTest::addColumn<QString>("align");
        QTest::addColumn<QString>("anchor");
        QTest::addColumn<double>("rotation");
        QTest::addColumn<bool>("box");
        QTest::newRow("centre") << "center" << "center" << 0.0 << false;
        QTest::newRow("lower third") << "left" << "left" << 0.0 << true;
        QTest::newRow("right, left lines") << "left" << "right" << 0.0 << true;
        QTest::newRow("turned") << "right" << "center" << 20.0 << true;
    }

    void noJumpWhenTheAnimationEnds()
    {
        QFETCH(QString, align);
        QFETCH(QString, anchor);
        QFETCH(double, rotation);
        QFETCH(bool, box);
        ClipData c = title(QStringLiteral("AVATAR\nTo you"), QStringLiteral("fade"), QStringLiteral("none"));
        c.title.setStatic(keys::Align, align);
        c.title.setStatic(keys::Anchor, anchor);
        c.title.setStatic(keys::BgEnabled, box);
        c.title.setStatic(keys::Shadow, true);
        c.title.setBase(keys::LayerRotation, rotation);
        c.title.setBase(keys::LayerOpacity, 80.0);
        TitleStyle rest = resolveTitleStyle(c, 50, QSize(960, 400), 1.0);
        QVERIFY(!rest.plus.active());
        const QImage plain = draw(rest);
        rest.plus.titleBlock = true;
        const QImage animated = draw(rest);
        const double off = difference(plain, animated);
        QVERIFY2(off < ink(plain) * 0.01, qPrintable(QStringLiteral("%1 of %2").arg(off).arg(ink(plain))));
    }

    void unitsOfAText()
    {
        const QString text = QStringLiteral("Hi  you\nall");
        QCOMPARE(textUnits(text, TextUnit::Letter), (std::vector<int> {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));
        QCOMPARE(textUnits(text, TextUnit::Word), (std::vector<int> {0, 0, 0, 0, 1, 1, 1, 2, 2, 2}));
        QCOMPARE(textUnits(text, TextUnit::Line), (std::vector<int> {0, 0, 0, 0, 0, 0, 0, 1, 1, 1}));
        // A family emoji and a letter with its accent are one character each.
        QCOMPARE(textUnits(QString::fromUtf8("👨‍👩‍👧e\u0301"), TextUnit::Letter).size(), size_t(2));
        QVERIFY(textUnits(QString(), TextUnit::Word).empty());
    }

    void orderDecidesWhoComesFirst()
    {
        ClipData c = title(QStringLiteral("abcde"), QStringLiteral("fade"), QStringLiteral("fade"));
        const auto opacity = [&](const char* order, int64_t frame) {
            c.title.setStatic(keys::AnimOrder, QString::fromLatin1(order));
            std::vector<double> o;
            for (const TextPlus::CharXf& x : resolveTitleStyle(c, frame, QSize(960, 400), 1.0).plus.chars)
                o.push_back(x.opacity);
            return o;
        };
        auto o = opacity("forward", 10);
        QVERIFY(o.size() == 5 && o[0] > o[2] && o[2] >= o[4]);
        o = opacity("backward", 10);
        QVERIFY(o[4] > o[2] && o[2] >= o[0]);
        o = opacity("center", 10);
        QVERIFY(o[2] > o[0] && o[2] > o[4]);
        o = opacity("random", 10);
        QCOMPARE(o, opacity("random", 10));
        // Leaving: the first letter goes first.
        o = opacity("forward", 90);
        QVERIFY(o[0] < o[4]);
    }

    void aWordMovesAsOne()
    {
        ClipData c = title(QStringLiteral("one two"), QStringLiteral("rise"), QStringLiteral("none"));
        c.title.setStatic(keys::AnimUnit, QStringLiteral("word"));
        const TitleStyle s = resolveTitleStyle(c, 10, QSize(960, 400), 1.0);
        QCOMPARE(s.plus.chars.size(), size_t(7));
        QCOMPARE(s.plus.chars[0], s.plus.chars[2]);
        QCOMPARE(s.plus.chars[4], s.plus.chars[6]);
        QVERIFY(s.plus.chars[0] != s.plus.chars[4]);
        QCOMPARE(s.plus.groups.size(), size_t(7));
    }

    void secondsFollowTheFrameRate()
    {
        const ClipData c = title(QStringLiteral("abc"), QStringLiteral("fade"), QStringLiteral("none"), 400);
        QVERIFY(resolveTitleStyle(c, 40, QSize(960, 400), 1.0, 60.0).plus.active());
        QVERIFY(!resolveTitleStyle(c, 40, QSize(960, 400), 1.0, 25.0).plus.active());
    }

    void aShortClipSharesItsTime()
    {
        const ClipData c = title(QStringLiteral("abc"), QStringLiteral("fade"), QStringLiteral("fade"), 11);
        QCOMPARE(ink(frameOf(c, 0)), 0.0);
        QCOMPARE(ink(frameOf(c, 10)), 0.0);
        QVERIFY(ink(frameOf(c, 5)) > ink(frameOf(c, 2)));
        const ClipData one = title(QStringLiteral("abc"), QStringLiteral("fade"), QStringLiteral("fade"), 1);
        (void)frameOf(one, 0); // no division by zero
    }

    void libraryTitlesMove()
    {
        for (const QString& id : {titles::RisingText, titles::PoppingWords, titles::SlidingLowerThird}) {
            const TextAnimation a = textAnimation(EffectRegistry::instance().defaultParams(id));
            QVERIFY2(a.in != TextMove::None && a.out != TextMove::None, qPrintable(id));
        }
        QCOMPARE(textAnimation(EffectRegistry::instance().defaultParams(titles::Text)).in, TextMove::None);
    }
};

QTEST_MAIN(TestTextAnimator)
#include "test_textanimator.moc"
