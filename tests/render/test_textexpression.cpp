// SPDX-License-Identifier: GPL-3.0-or-later
// Text expressions (issue 32, spec 119.12 to 119.16): a text parameter of a Compositing node (the Text
// node's Styled Text) can be a formula that gives text: frame, timecode, other nodes' parameters,
// formatting. The language, the values filled in per frame, save / load, an invalid formula that
// keeps the last text, and pixels of two frames through the CPU compositor.
#include "RenderTestUtil.h"
#include "core/CompLinks.h"
#include "core/CompOps.h"
#include "core/Modifiers.h"
#include "core/NodeRegistry.h"
#include "core/ParamKeys.h"
#include "core/Serialization.h"
#include "core/TextExpression.h"
#include "render/Compositor.h"

#include <QJsonDocument>
#include <QTest>

using namespace kk;
using namespace kk::test;
namespace co = kk::compops;
namespace te = kk::textexpr;

namespace {

QString run(const QString& formula, double time = 0, double fps = 25, double offset = 0,
    const QVector<double>& refs = {}, QStringList* refNames = nullptr)
{
    QString error;
    const auto p = te::Program::compile(formula, &error);
    if (!p)
        return QStringLiteral("ERROR: ") + error;
    if (refNames)
        *refNames = p->references();
    te::Context ctx;
    ctx.time = time;
    ctx.fps = fps;
    ctx.timecodeOffset = offset;
    return p->evaluate(ctx, refs.isEmpty() ? nullptr : refs.constData());
}

/// A composition with a Text node (its id in @p text) whose text is the formula @p formula.
Composition textComposition(quint64* text, const QString& formula)
{
    Composition c = co::defaultComposition();
    quint64 in = 0;
    for (const CompNode& n : c.nodes) {
        if (n.type == nodetypes::MediaIn)
            in = n.id;
    }
    const co::AddResult r = co::addNodeAfter(c, nodetypes::Text, in);
    *text = r.node;
    c.node(r.node)->params.setStatic(keys::Text, QStringLiteral("old"));
    te::setExpression(c.node(r.node)->params, keys::Text, formula);
    return c;
}

QString textOf(const Composition& c, quint64 node)
{
    return c.node(node)->params.staticValue(keys::Text).toString();
}

} // namespace

class TestTextExpression : public QObject
{
    Q_OBJECT
private slots:
    void languageGivesText()
    {
        QCOMPARE(run(QStringLiteral("\"Frame: \" .. time"), 12), QStringLiteral("Frame: 12"));
        QCOMPARE(run(QStringLiteral("Text(\"Frame: \"..time)"), 12), QStringLiteral("Frame: 12"));
        QCOMPARE(run(QStringLiteral("'a' .. 1 + 2 .. \"b\"")), QStringLiteral("a3b"));
        QCOMPARE(run(QStringLiteral("\"a\\\"b\\n\"")), QStringLiteral("a\"b\n"));
        QCOMPARE(run(QStringLiteral("\"x\" .. 2.5 .. \"y\" .. 1/3")), QStringLiteral("x2.5y0.333333"));
        QCOMPARE(run(QStringLiteral("(\"a\" .. time) .. \"!\""), 4), QStringLiteral("a4!"));
        QCOMPARE(run(QStringLiteral("\"t=\" .. seconds .. \" fps=\" .. fps"), 50, 25), QStringLiteral("t=2 fps=25"));
        QCOMPARE(run(QStringLiteral("upper(\"ab\" .. time) .. lower(\"CD\")"), 7), QStringLiteral("AB7cd"));
    }

    void formatting()
    {
        QCOMPARE(run(QStringLiteral("format(\"%.1f\", 3.14159)")), QStringLiteral("3.1"));
        QCOMPARE(run(QStringLiteral("string.format(\"%05.1f|%d|%3d|%%\", 2.5, 7.4, 5)")), QStringLiteral("002.5|7|  5|%"));
        QCOMPARE(run(QStringLiteral("format(\"%x\", 255)")), QStringLiteral("ff"));
        QCOMPARE(run(QStringLiteral("fixed(2, 2) .. \"/\" .. fixed(1/3, 3)")), QStringLiteral("2.00/0.333"));
        // 1 hour start timecode + 30 frames at 25 fps.
        QCOMPARE(run(QStringLiteral("timecode()"), 30, 25, 90000), QStringLiteral("01:00:01:05"));
        QCOMPARE(run(QStringLiteral("timecode(0)"), 30, 25, 0), QStringLiteral("00:00:00:00"));
        QCOMPARE(run(QStringLiteral("clock(75.5)")), QStringLiteral("1:15.50"));
        QCOMPARE(run(QStringLiteral("clock(3725)")), QStringLiteral("1:02:05.00"));
        QCOMPARE(run(QStringLiteral("timer(10, \"down\")"), 50, 25), QStringLiteral("0:08.00"));
        QCOMPARE(run(QStringLiteral("timer(10)"), 1000, 25), QStringLiteral("0:00.00")); // stops at 0
        QCOMPARE(run(QStringLiteral("timer(0, \"up\")"), 75, 25), QStringLiteral("0:03.00"));
        // References come out in order of first use and feed the numbers.
        QStringList names;
        QCOMPARE(run(QStringLiteral("\"Angle \" .. format(\"%.1f\", Transform1.Angle) .. \" of \" .. Merge1.Center.X"),
                     0, 25, 0, {12.34, 7.0}, &names),
            QStringLiteral("Angle 12.3 of 7"));
        QCOMPARE(names, (QStringList {QStringLiteral("Transform1.Angle"), QStringLiteral("Merge1.Center.X")}));
    }

    void mistakesGiveErrorsNotCrashes()
    {
        for (const QString& bad : {QStringLiteral(""), QStringLiteral("\"abc"), QStringLiteral("\"a\" .."),
                 QStringLiteral("format(\"%d\")"), QStringLiteral("format(3)"),
                 QStringLiteral("format(\"%q\", 1)"), QStringLiteral("timer(1, \"x\")"),
                 QStringLiteral("1 +"), QStringLiteral("\"a\" .. foo("), QStringLiteral("fixed(1)"),
                 QStringLiteral("clock()"), QStringLiteral("\"a\" \"b\"")}) {
            QString error;
            QVERIFY2(!te::Program::compile(bad, &error), qPrintable(bad));
            QVERIFY2(!error.isEmpty(), qPrintable(bad));
        }
        QVERIFY(!te::Program::compile(QString(3000, QLatin1Char('a'))));
        QVERIFY(!te::Program::compile(QString(100, QLatin1Char('(')) + QStringLiteral("1") + QString(100, QLatin1Char(')'))));
    }

    void textChangesPerFrameAndReadsOtherNodes()
    {
        quint64 text = 0;
        Composition c = textComposition(&text, QStringLiteral("\"Frame \" .. time"));
        const quint64 tr = co::addNode(c, nodetypes::Transform, {});
        c.node(tr)->params.setBase(nodekeys::Size, 1.5);
        QVERIFY(complinks::hasLinks(c));
        QCOMPARE(textOf(complinks::resolved(c, 3), text), QStringLiteral("Frame 3"));
        QCOMPARE(textOf(complinks::resolved(c, 7), text), QStringLiteral("Frame 7"));
        QCOMPARE(textOf(c, text), QStringLiteral("old")); // the stored comp is not touched
        // Another node's parameter, here with an Expression modifier of its own.
        const QString name = c.node(tr)->name;
        te::setExpression(c.node(text)->params, keys::Text,
            QStringLiteral("\"Size \" .. format(\"%.2f\", %1.Size) .. \" @ \" .. timecode()").arg(name));
        QCOMPARE(textOf(complinks::resolved(c, 0, 25, 90000), text), QStringLiteral("Size 1.50 @ 01:00:00:00"));
        const QString id = modifiers::add(c.node(tr)->params, nodekeys::Size, ModifierKind::Expression);
        modifiers::find(c.node(tr)->params, nodekeys::Size, id)->text = QStringLiteral("time / 2");
        QCOMPARE(textOf(complinks::resolved(c, 4, 25, 0), text), QStringLiteral("Size 2.00 @ 00:00:00:04"));
        // A parameter of the node itself, by its name alone.
        te::setExpression(c.node(tr)->params, nodekeys::Size, QString());
        QVERIFY(!te::hasExpressions(c.node(tr)->params));
    }

    void invalidFormulaKeepsTheLastText()
    {
        quint64 text = 0;
        Composition c = textComposition(&text, QStringLiteral("1 +"));
        QCOMPARE(textOf(complinks::resolved(c, 5), text), QStringLiteral("old"));
        te::setExpression(c.node(text)->params, keys::Text, QStringLiteral("\"x\" .. Nope1.Size"));
        QCOMPARE(textOf(complinks::resolved(c, 5), text), QStringLiteral("old")); // no such node
        te::setExpression(c.node(text)->params, keys::Text, QString());
        QVERIFY(!complinks::hasLinks(c));
        QCOMPARE(textOf(complinks::resolved(c, 5), text), QStringLiteral("old"));
    }

    void formulaIsSavedAndLoaded()
    {
        quint64 text = 0;
        Composition c = textComposition(&text, QStringLiteral("\"Frame \" .. time"));
        const QByteArray json = QJsonDocument(serialization::compositionToJson(c)).toJson(QJsonDocument::Compact);
        const Composition back = serialization::compositionFromJson(QJsonDocument::fromJson(json).object());
        QCOMPARE(back, c);
        QCOMPARE(te::expressionOf(back.node(text)->params, keys::Text), QStringLiteral("\"Frame \" .. time"));
        QCOMPARE(textOf(complinks::resolved(back, 9), text), QStringLiteral("Frame 9"));
        // A project without formulas has no extra data and renders as before.
        quint64 plain = 0;
        Composition p = textComposition(&plain, QString());
        QVERIFY(!QString::fromUtf8(QJsonDocument(serialization::compositionToJson(p)).toJson()).contains(QStringLiteral("~expr")));
        QVERIFY(!complinks::hasLinks(p));
    }

    void exportOfTwoFramesShowsDifferentText()
    {
        quint64 text = 0;
        Composition c = textComposition(&text, QStringLiteral("\"Frame \" .. time"));
        c.node(text)->params.setStatic(keys::Color, QColor(255, 255, 255));
        const auto timeline = [](const Composition& comp) {
            TimelineData tl = emptyTimeline(320, 180);
            ClipData clip = solidClip(tl, QColor(0, 0, 0), 0, 50);
            clip.composition = comp;
            addClip(tl, TrackType::Video, 0, clip);
            return tl;
        };
        Compositor::Options options;
        options.forceCpu = true;
        Compositor cpu(options);
        const TimelineData tl = timeline(c);
        const QImage f2 = cpu.renderImage(snap(tl), 2);
        const QImage f13 = cpu.renderImage(snap(tl), 13);
        QVERIFY(!f2.isNull() && !f13.isNull());
        QVERIFY(f2 != f13); // the text of two frames differs
        if (const QString dir = qEnvironmentVariable("KK_SCREENSHOT_DIR"); !dir.isEmpty()) {
            f2.save(dir + QStringLiteral("/text-expression-render-frame2.png"));
            f13.save(dir + QStringLiteral("/text-expression-render-frame13.png"));
        }
        // And each frame is what the same text typed by hand looks like.
        Composition fixed = c;
        te::setExpression(fixed.node(text)->params, keys::Text, QString());
        fixed.node(text)->params.setStatic(keys::Text, QStringLiteral("Frame 13"));
        QCOMPARE(cpu.renderImage(snap(timeline(fixed)), 13), f13);
        // The same frame again gives the same picture (no state kept between frames).
        QCOMPARE(cpu.renderImage(snap(tl), 2), f2);
    }
};

QTEST_MAIN(TestTextExpression)
#include "test_textexpression.moc"
