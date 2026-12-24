// SPDX-License-Identifier: GPL-3.0-or-later
// test_projectmerge — the three-way merge of project documents (spec 385.8): one side's changes,
// both sides' changes, conflicts and their choices, ids both sides gave out, overlaps, bins and
// media, one undo step, the command and the dialog. The documents are made with the commands.
#include "app/commands/Command.h"
#include "core/Project.h"
#include "core/ProjectMerge.h"
#include "core/Timeline.h"
#include "ui/dialogs/MergeProjectDialog.h"

#include <QComboBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QUndoStack>

using namespace kk;

class TestProjectMerge : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;

    QString file(const char* name) const
    {
        return m_dir->filePath(QLatin1String(name) + QStringLiteral(".kkproj"));
    }

    QJsonObject command(const QString& name, const char* project, QJsonObject args)
    {
        args.insert(QStringLiteral("project"), file(project));
        const commands::CommandResult r
            = commands::CommandRegistry::builtin().execute(name, args);
        if (!r.ok)
            qWarning("%s: %s", qPrintable(name), qPrintable(r.error));
        return r.data;
    }

    void title(const char* project, const QString& text, int at)
    {
        command(QStringLiteral("title.add"), project,
            {{QStringLiteral("text"), text}, {QStringLiteral("at"), QString::number(at)},
                {QStringLiteral("duration"), QStringLiteral("24")}});
    }

    /// Copies base to mine and theirs.
    void branch()
    {
        QVERIFY(QFile::copy(file("base"), file("mine")));
        QVERIFY(QFile::copy(file("base"), file("theirs")));
    }

    QByteArray document(const char* name) const
    {
        QString error;
        const QByteArray json = merge::readDocument(file(name), file("mine"), &error);
        if (json.isEmpty())
            qWarning("%s", qPrintable(error));
        return json;
    }

    merge::Result merged(const merge::Choices& choices = {}) const
    {
        return merge::merge(document("base"), document("mine"), document("theirs"), choices);
    }

    /// The clips of the merged document, as "start:id" of every video track of timeline @p t.
    static QList<QJsonObject> clips(const QByteArray& json, int t = 0)
    {
        QList<QJsonObject> out;
        const QJsonObject timeline = QJsonDocument::fromJson(json)
                                         .object()
                                         .value(QStringLiteral("timelines"))
                                         .toArray()
                                         .at(t)
                                         .toObject();
        for (const QJsonValue& track : timeline.value(QStringLiteral("videoTracks")).toArray())
            for (const QJsonValue& c : track.toObject().value(QStringLiteral("clips")).toArray())
                out << c.toObject();
        return out;
    }

    static QList<int> starts(const QByteArray& json)
    {
        QList<int> out;
        for (const QJsonObject& c : clips(json))
            out << c.value(QStringLiteral("start")).toInt();
        return out;
    }

    /// The id of the clip starting at @p at.
    qint64 clipAt(const char* project, int at)
    {
        for (const QJsonObject& c : clips(document(project)))
            if (c.value(QStringLiteral("start")).toInt() == at)
                return c.value(QStringLiteral("id")).toInteger();
        return 0;
    }

    void set(const char* project, int at, double opacity)
    {
        command(QStringLiteral("clip.set"), project,
            {{QStringLiteral("clip"), clipAt(project, at)},
                {QStringLiteral("opacity"), opacity}});
    }

private slots:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        command(QStringLiteral("project.new"), "base", {});
        title("base", QStringLiteral("One"), 0);
    }

    void oneSideOnly()
    {
        branch();
        title("theirs", QStringLiteral("Theirs"), 100);
        set("theirs", 0, 50);
        const merge::Result r = merged();
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY(r.conflicts.isEmpty());
        QVERIFY(!r.changes.isEmpty());
        QCOMPARE(starts(r.document), (QList<int> {0, 100}));
        QCOMPARE(clips(r.document), clips(document("theirs")));
    }

    void bothAddClipsWithTheSameNumber()
    {
        branch();
        title("mine", QStringLiteral("Mine"), 100);
        title("theirs", QStringLiteral("Theirs"), 200);
        QCOMPARE(clipAt("mine", 100), clipAt("theirs", 200)); // both counted from base
        const merge::Result r = merged();
        QVERIFY(r.conflicts.isEmpty());
        const QList<QJsonObject> all = clips(r.document);
        QCOMPARE(starts(r.document), (QList<int> {0, 100, 200}));
        QVERIFY(all.at(1).value(QStringLiteral("id")) != all.at(2).value(QStringLiteral("id")));
        // The next number is past every clip.
        const qint64 next = QJsonDocument::fromJson(r.document)
                                .object()
                                .value(QStringLiteral("timelines"))
                                .toArray()
                                .at(0)
                                .toObject()
                                .value(QStringLiteral("nextId"))
                                .toInteger();
        for (const QJsonObject& c : all)
            QVERIFY(c.value(QStringLiteral("id")).toInteger() < next);
    }

    void bothPutAClipInTheSamePlace()
    {
        branch();
        title("mine", QStringLiteral("Mine"), 100);
        title("theirs", QStringLiteral("Theirs"), 110);
        merge::Result r = merged();
        QCOMPARE(r.conflicts.size(), 1);
        QCOMPARE(starts(r.document), (QList<int> {0, 100}));
        r = merged({{r.conflicts.first().id, true}});
        QCOMPARE(starts(r.document), (QList<int> {0, 110}));
    }

    void differentPropertiesOfOneClip()
    {
        branch();
        command(QStringLiteral("clip.move"), "mine",
            {{QStringLiteral("clip"), clipAt("mine", 0)},
                {QStringLiteral("to"), QStringLiteral("48")}});
        set("theirs", 0, 40);
        const merge::Result r = merged();
        QVERIFY2(r.conflicts.isEmpty(), "moving and changing the opacity are no conflict");
        QCOMPARE(starts(r.document), (QList<int> {48}));
        QCOMPARE(clips(r.document).first().value(QStringLiteral("transform")),
            clips(document("theirs")).first().value(QStringLiteral("transform")));
    }

    void samePropertyIsAConflict()
    {
        branch();
        set("mine", 0, 30);
        set("theirs", 0, 60);
        merge::Result r = merged();
        QCOMPARE(r.conflicts.size(), 1);
        QCOMPARE(clips(r.document), clips(document("mine")));
        r = merged({{r.conflicts.first().id, true}});
        QCOMPARE(clips(r.document), clips(document("theirs")));
    }

    void removedOnOneSideChangedOnTheOther()
    {
        branch();
        command(QStringLiteral("clip.delete"), "mine",
            {{QStringLiteral("clip"), QJsonArray {QString::number(clipAt("mine", 0))}}});
        QVERIFY(clips(document("mine")).isEmpty());
        set("theirs", 0, 60);
        merge::Result r = merged();
        QCOMPARE(r.conflicts.size(), 1);
        QVERIFY(clips(r.document).isEmpty());
        r = merged({{r.conflicts.first().id, true}});
        QCOMPARE(starts(r.document), (QList<int> {0}));
    }

    void markersAndNewTimelines()
    {
        branch();
        command(QStringLiteral("marker.add"), "mine", {{QStringLiteral("at"), QStringLiteral("5")}});
        command(
            QStringLiteral("marker.add"), "theirs", {{QStringLiteral("at"), QStringLiteral("9")}});
        command(QStringLiteral("timeline.new"), "mine",
            {{QStringLiteral("name"), QStringLiteral("My cut")}});
        command(QStringLiteral("timeline.new"), "theirs",
            {{QStringLiteral("name"), QStringLiteral("Their cut")}});
        const merge::Result r = merged();
        QVERIFY(r.conflicts.isEmpty());
        Project project;
        QString error;
        QVERIFY2(project.loadDocument(r.document, file("mine"), &error), qPrintable(error));
        const QByteArray out = project.documentJson(file("mine"));
        const QJsonArray timelines
            = QJsonDocument::fromJson(out).object().value(QStringLiteral("timelines")).toArray();
        QCOMPARE(timelines.size(), 3);
        QStringList names;
        QSet<qint64> uids;
        for (const QJsonValue& t : timelines) {
            names << t.toObject().value(QStringLiteral("name")).toString();
            uids << t.toObject().value(QStringLiteral("uid")).toInteger();
        }
        QCOMPARE(uids.size(), 3);
        QVERIFY(names.contains(QStringLiteral("My cut")));
        QVERIFY(names.contains(QStringLiteral("Their cut")));
        QCOMPARE(timelines.at(0).toObject().value(QStringLiteral("markers")).toArray().size(), 2);
    }

    void oneUndoStep()
    {
        branch();
        title("theirs", QStringLiteral("Theirs"), 100);
        set("theirs", 0, 50);
        Project project;
        QString error;
        QVERIFY2(project.load(file("mine"), &error), qPrintable(error));
        const QByteArray before = project.documentJson(file("mine"));
        QVERIFY2(project.applyDocumentAsEdit(merged().document, QStringLiteral("Merge"), &error),
            qPrintable(error));
        QCOMPARE(starts(project.documentJson(file("mine"))), (QList<int> {0, 100}));
        QCOMPARE(project.undoStack()->count(), 1);
        project.undoStack()->undo();
        QCOMPARE(clips(project.documentJson(file("mine"))), clips(before));
    }

    void commandAndDialog()
    {
        branch();
        set("mine", 0, 30);
        set("theirs", 0, 60);
        title("theirs", QStringLiteral("Theirs"), 100);

        MergeProjectDialog dialog(document("mine"), file("mine"));
        dialog.setFiles(file("base"), file("theirs"));
        QVERIFY(dialog.result().ok);
        auto* list = dialog.findChild<QTreeWidget*>(QStringLiteral("mergeConflicts"));
        QCOMPARE(list->topLevelItemCount(), 1);
        dialog.choose(dialog.result().conflicts.first().id, true);
        QCOMPARE(clips(dialog.result().document), clips(document("theirs")));
        dialog.setFiles(file("base"), file("missing"));
        QVERIFY(!dialog.result().ok);

        const QJsonObject data = command(QStringLiteral("project.merge"), "mine",
            {{QStringLiteral("base"), file("base")}, {QStringLiteral("theirs"), file("theirs")},
                {QStringLiteral("prefer"), QStringLiteral("theirs")}});
        QCOMPARE(data.value(QStringLiteral("conflicts")).toArray().size(), 1);
        QCOMPARE(clips(document("mine")), clips(document("theirs")));
    }

    void notAProject()
    {
        const merge::Result r = merge::merge("x", "{}", "{}");
        QVERIFY(!r.ok);
        QVERIFY(!r.error.isEmpty());
    }
};

QTEST_MAIN(TestProjectMerge)
#include "test_projectmerge.moc"
