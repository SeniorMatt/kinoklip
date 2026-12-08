// SPDX-License-Identifier: GPL-3.0-or-later
// Layout presets as files (Workspace > Layout Presets > Export / Import): the file format and the
// checks on an untrusted file.
#include "app/LayoutPresetFile.h"

#include <QTest>

using namespace kk::layoutpreset;

namespace {
/// The start of a layout file up to the opening brace of "values".
QByteArray header(const QString& format, int version, const QString& name)
{
    return QStringLiteral("{\"format\":\"%1\",\"version\":%2,\"name\":\"%3\",\"values\":")
        .arg(format)
        .arg(version)
        .arg(name)
        .toUtf8();
}
/// A file with @p values as its "values" object.
QByteArray file(const QString& values)
{
    return header(QStringLiteral("kinoklip-layout"), 1, QStringLiteral("x")) + values.toUtf8() + "}";
}
} // namespace

class TestLayoutPresetFile : public QObject
{
    Q_OBJECT
private slots:
    void roundTripKeepsEveryKindOfValue()
    {
        Preset p;
        p.name = QStringLiteral("Mix / été");
        p.values = {{QStringLiteral("state"), QByteArray("\x01\x02\xff", 3)},
            {QStringLiteral("geometry"), QByteArray("geo")},
            {QStringLiteral("page_edit/splitter"), QVariantList {120, 480, 300}},
            {QStringLiteral("page_edit/single"), true}, {QStringLiteral("page_color/ratio"), 0.25},
            {QStringLiteral("page_color/title"), QStringLiteral("Grade")}};
        QString error;
        const auto back = fromFile(toFile(p), &error);
        QVERIFY2(back.has_value(), qPrintable(error));
        QCOMPARE(back->name, p.name);
        QCOMPARE(back->values.size(), p.values.size());
        QCOMPARE(back->values.value(QStringLiteral("state")).toByteArray(), QByteArray("\x01\x02\xff", 3));
        QCOMPARE(back->values.value(QStringLiteral("page_edit/splitter")).toList().size(), qsizetype(3));
        QCOMPARE(back->values.value(QStringLiteral("page_edit/single")).toBool(), true);
        QCOMPARE(back->values.value(QStringLiteral("page_color/ratio")).toDouble(), 0.25);
    }

    void refusesWhatIsNotALayoutPreset()
    {
        QString error;
        QVERIFY(!fromFile("not json", &error).has_value());
        QVERIFY(!error.isEmpty());
        const QByteArray other = header(QStringLiteral("other"), 1, QStringLiteral("x")) + "{}}";
        QVERIFY(!fromFile(other, &error).has_value());
        const QByteArray newer = header(QStringLiteral("kinoklip-layout"), 99, QStringLiteral("x")) + "{}}";
        QVERIFY(!fromFile(newer, &error).has_value());
        const QByteArray unnamed = header(QStringLiteral("kinoklip-layout"), 1, QStringLiteral("  ")) + "{}}";
        QVERIFY(!fromFile(unnamed, &error).has_value());
    }

    void refusesBadKeysAndValues()
    {
        QVERIFY(fromFile(file(QStringLiteral("{\"a/b\":1}"))).has_value());
        QVERIFY(!fromFile(file(QStringLiteral("{\"../escape\":1}"))).has_value());
        QVERIFY(!fromFile(file(QStringLiteral("{\"a//b\":1}"))).has_value());
        QVERIFY(!fromFile(file(QStringLiteral("{\"/abs\":1}"))).has_value());
        QVERIFY(!fromFile(file(QStringLiteral("{\"a\":null}"))).has_value());
        QVERIFY(!fromFile(file(QStringLiteral("{\"a\":{\"other\":1}}"))).has_value());
        QVERIFY(!fromFile(file(QStringLiteral("{\"a\":[[[[1]]]]}"))).has_value());
    }
};

QTEST_MAIN(TestLayoutPresetFile)
#include "test_layoutpresetfile.moc"
