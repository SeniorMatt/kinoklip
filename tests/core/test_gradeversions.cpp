// SPDX-License-Identifier: GPL-3.0-or-later
// Local grade versions of a clip: add (copy or null), switch, rename, delete, and the file format.
#include "CoreTestUtils.h"
#include "core/GradeVersions.h"
#include "core/Serialization.h"

#include <QTest>

using namespace kk;
using namespace kk::test;

namespace {
ClipGrade graded(double value)
{
    ClipGrade g;
    const quint64 id = gradeops::initialize(g);
    g.node(id)->params.setBase(gradekeys::Saturation, value);
    return g;
}
} // namespace

class TestGradeVersions : public QObject
{
    Q_OBJECT
private slots:
    void aClipStartsWithOneVersion()
    {
        ClipData c = mediaClip(0, 40);
        QCOMPARE(gradeversions::names(c).size(), 1);
        QCOMPARE(gradeversions::current(c), 0);
        QVERIFY(!gradeversions::remove(c, 0)); // the last one stays
        QVERIFY(!gradeversions::select(c, 1));
    }

    void addSwitchRenameDelete()
    {
        ClipData c = mediaClip(0, 40);
        c.grade = graded(1.5);
        const ClipGrade first = c.grade;
        // A new version is a copy of the grade in use; a null version has none.
        QCOMPARE(gradeversions::add(c, true), 1);
        QCOMPARE(c.grade, first);
        c.grade = graded(0.5); // edit version 2
        QCOMPARE(gradeversions::add(c, false), 2);
        QVERIFY(c.grade.isEmpty());
        QCOMPARE(gradeversions::names(c).size(), 3);
        // Switching keeps every version's own grade.
        QVERIFY(gradeversions::select(c, 0));
        QCOMPARE(c.grade, first);
        QVERIFY(gradeversions::select(c, 1));
        QCOMPARE(c.grade, graded(0.5));
        QVERIFY(!gradeversions::select(c, 1)); // already in use
        // Rename: not empty, not a name another version has.
        QVERIFY(gradeversions::rename(c, 1, QStringLiteral("Warm")));
        QVERIFY(!gradeversions::rename(c, 0, QStringLiteral("Warm")));
        QVERIFY(!gradeversions::rename(c, 0, QStringLiteral("  ")));
        QCOMPARE(gradeversions::names(c).at(1), QStringLiteral("Warm"));
        // Delete the one in use: the one before it takes over.
        QVERIFY(gradeversions::remove(c, 1));
        QCOMPARE(gradeversions::current(c), 0);
        QCOMPARE(c.grade, first);
        QCOMPARE(gradeversions::names(c).size(), 2);
        // Deleting one before the one in use keeps the same version in use.
        QVERIFY(gradeversions::select(c, 1)); // the null version
        QVERIFY(gradeversions::remove(c, 0));
        QCOMPARE(gradeversions::current(c), 0);
        QVERIFY(c.grade.isEmpty());
        QCOMPARE(gradeversions::names(c).size(), 1);
    }

    void savedWithTheClip()
    {
        TimelineData tl = timeline();
        ClipData c = mediaClip(0, 40);
        c.grade = graded(1.5);
        gradeversions::add(c, true);
        c.grade = graded(0.7);
        gradeversions::rename(c, 0, QStringLiteral("Original"));
        const quint64 id = editops::overwriteClip(tl, kV1, c);
        TimelineData loaded;
        QString error;
        QVERIFY2(serialization::timelineFromJson(serialization::timelineToJson(tl), loaded, &error),
            qPrintable(error));
        ClipData back = *editops::clipById(loaded, id);
        QCOMPARE(gradeversions::names(back), (QStringList {"Original", "Version 2"}));
        QCOMPARE(gradeversions::current(back), 1);
        QCOMPARE(back.grade, graded(0.7));
        QVERIFY(gradeversions::select(back, 0));
        QCOMPARE(back.grade, graded(1.5));
    }

    void headTrimShiftsEveryVersion()
    {
        TimelineData tl = timeline();
        ClipData c = mediaClip(10, 40);
        c.grade = graded(1.0);
        c.grade.nodes[0].params.animated(gradekeys::Saturation, 1.0).setKey(5, 2.0);
        gradeversions::add(c, true);
        const quint64 id = editops::overwriteClip(tl, kV1, c);
        QVERIFY(editops::trimHead(tl, id, 4, false) != 0);
        ClipData after = *editops::clipById(tl, id);
        QVERIFY(gradeversions::select(after, 0)); // the version that was not in use
        const auto v = after.grade.nodes[0].params.values.constFind(gradekeys::Saturation);
        QVERIFY(v != after.grade.nodes[0].params.values.cend() && v->keys.size() == 1);
        QCOMPARE(v->keys[0].frame, int64_t(1)); // 5 - 4
    }
};

QTEST_GUILESS_MAIN(TestGradeVersions)
#include "test_gradeversions.moc"
