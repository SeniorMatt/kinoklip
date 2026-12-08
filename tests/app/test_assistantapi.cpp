// SPDX-License-Identifier: GPL-3.0-or-later
// What an MCP client needs to read and write titles and subtitles (GitHub issue 26): the full
// effective parameters of title layers, native subtitle tracks and cues, session state (playhead,
// selection), batches as one undo step, and an undo history a client can inspect and step.
#include "app/commands/Command.h"
#include "core/EditOps.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"

#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>

using namespace kk;
using namespace kk::commands;

namespace {

CommandResult call(const QString& file, const QString& name, QJsonObject args)
{
    args.insert(QStringLiteral("project"), file);
    return CommandRegistry::builtin().execute(name, args);
}

}

class TestAssistantApi : public QObject
{
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    QString m_file;

    void makeProject()
    {
        m_file = m_dir.filePath(QStringLiteral("p.kkproj"));
        QVERIFY(CommandRegistry::builtin()
                    .execute(QStringLiteral("project.new"),
                        {{"project", m_file}, {"force", true}, {"width", 640}, {"height", 360},
                            {"fps", 24}})
                    .ok);
    }
    CommandResult ok(const QString& name, QJsonObject args = {})
    {
        const CommandResult r = call(m_file, name, std::move(args));
        [&] { QVERIFY2(r.ok, qPrintable(name + ": " + r.errorCode + " " + r.error)); }();
        return r;
    }
    void bad(const QString& name, QJsonObject args, const QString& code)
    {
        const CommandResult r = call(m_file, name, std::move(args));
        QVERIFY2(!r.ok, qPrintable(name));
        QCOMPARE(r.errorCode, code);
    }

private slots:
    void subtitleTracksAndCues()
    {
        makeProject();
        QCOMPARE(ok(QStringLiteral("subtitle.track_list")).data["tracks"].toArray().size(), 0);
        QCOMPARE(ok(QStringLiteral("subtitle.cue_list")).data["cues"].toArray().size(), 0);
        // The first cue makes ST1.
        const CommandResult first = ok(QStringLiteral("subtitle.cue_add"),
            {{"start", 0}, {"end", 48}, {"text", "Hello there"}});
        const QJsonObject cue = first.data["cue"].toObject();
        QCOMPARE(cue["track"].toString(), QStringLiteral("ST1"));
        QCOMPARE(cue["start"].toInteger(), qint64(0));
        QCOMPARE(cue["end"].toInteger(), qint64(48));
        QCOMPARE(cue["startUs"].toInteger(), qint64(0));
        QCOMPARE(cue["endUs"].toInteger(), qint64(2000000)); // 48 frames at 24 fps
        QCOMPARE(cue["text"].toString(), QStringLiteral("Hello there"));
        ok(QStringLiteral("subtitle.cue_add"),
            {{"start", "00:00:02:00"}, {"duration", 24}, {"text", "Second\nline"}});
        // Without end or duration a cue lasts 3 seconds.
        const CommandResult third
            = ok(QStringLiteral("subtitle.cue_add"), {{"start", 100}, {"text", "Third"}});
        QCOMPARE(third.data["cue"].toObject()["end"].toInteger(), qint64(172));
        // A track shows one cue at a time.
        bad(QStringLiteral("subtitle.cue_add"), {{"start", 40}, {"end", 60}, {"text", "x"}},
            QStringLiteral("overlap"));
        bad(QStringLiteral("subtitle.cue_add"), {{"start", 200}, {"text", "  "}},
            QStringLiteral("bad_value"));
        bad(QStringLiteral("subtitle.cue_add"),
            {{"start", 200}, {"text", "x"}, {"track", "ST2"}}, QStringLiteral("unknown_track"));
        const QJsonArray cues = ok(QStringLiteral("subtitle.cue_list")).data["cues"].toArray();
        QCOMPARE(cues.size(), 3);
        QCOMPARE(cues[1].toObject()["text"].toString(), QStringLiteral("Second\nline"));
        QCOMPARE(cues[1].toObject()["start"].toInteger(), qint64(48));
        QCOMPARE(ok(QStringLiteral("subtitle.cue_list"), {{"from", 60}, {"to", 120}})
                     .data["cues"].toArray().size(), 2);
        const QJsonObject track
            = ok(QStringLiteral("subtitle.track_list")).data["tracks"].toArray()[0].toObject();
        QCOMPARE(track["cues"].toInt(), 3);
        // Change a cue: the text, a move (the length stays), a new end.
        const qint64 id = cues[2].toObject()["clip"].toInteger();
        ok(QStringLiteral("subtitle.cue_set"), {{"clip", id}, {"text", "Third, edited"}});
        const QJsonObject moved
            = ok(QStringLiteral("subtitle.cue_set"), {{"clip", id}, {"start", 300}})
                  .data["cue"].toObject();
        QCOMPARE(moved["start"].toInteger(), qint64(300));
        QCOMPARE(moved["end"].toInteger(), qint64(372));
        QCOMPARE(moved["text"].toString(), QStringLiteral("Third, edited"));
        bad(QStringLiteral("subtitle.cue_set"), {{"clip", id}, {"start", 10}}, QStringLiteral("overlap"));
        bad(QStringLiteral("subtitle.cue_set"), {{"clip", id}}, QStringLiteral("missing_parameter"));
        bad(QStringLiteral("subtitle.cue_set"), {{"clip", 999999}, {"text", "x"}}, QStringLiteral("unknown_clip"));
        ok(QStringLiteral("subtitle.cue_set"), {{"clip", id}, {"end", 400}});
        ok(QStringLiteral("subtitle.cue_delete"), {{"clip", id}});
        QCOMPARE(ok(QStringLiteral("subtitle.cue_list")).data["cues"].toArray().size(), 2);
        bad(QStringLiteral("subtitle.cue_delete"), {{"clip", id}}, QStringLiteral("unknown_clip"));
        // What was written survives a save and a load.
        Project loaded;
        QString error;
        QVERIFY2(loaded.load(m_file, &error), qPrintable(error));
        QCOMPARE(loaded.timeline()->data().subtitleTracks.size(), size_t(1));
        QCOMPARE(loaded.timeline()->data().subtitleTracks[0].clips.size(), size_t(2));
    }

    void titleLayersGiveTheirEffectiveParameters()
    {
        makeProject();
        const qint64 clip = ok(QStringLiteral("title.add"), {{"text", "Hi there"}, {"at", 0}, {"duration", 48}})
                                .data["clip"].toObject()["id"].toInteger();
        // Plain list: no parameters.
        QVERIFY(!ok(QStringLiteral("title.layer_list"), {{"clip", clip}})
                     .data["layers"].toArray()[0].toObject().contains("params"));
        const QJsonObject layer = ok(QStringLiteral("title.layer_list"), {{"clip", clip}, {"params", true}})
                                      .data["layers"].toArray()[0].toObject();
        const QJsonObject params = layer["params"].toObject();
        QVERIFY2(params.size() >= 10, qPrintable(QString::number(params.size())));
        QCOMPARE(params["text"].toString(), QStringLiteral("Hi there"));
        QVERIFY(params["size"].isDouble());
        // Every value goes back through title.layer_set unchanged ("usable with the existing
        // layer edit command").
        QJsonArray set;
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (it.key() == QLatin1String("text"))
                continue;
            const QJsonValue v = it.value();
            set.append(it.key() + QLatin1Char('=')
                + (v.isBool() ? (v.toBool() ? QStringLiteral("true") : QStringLiteral("false"))
                              : v.isDouble() ? QString::number(v.toDouble(), 'g', 15)
                                             : v.toString()));
        }
        const CommandResult back = call(m_file, QStringLiteral("title.layer_set"),
            {{"clip", clip}, {"layer", layer["layer"]}, {"set", set}});
        QVERIFY2(back.ok, qPrintable(back.errorCode + " " + back.error));
        QCOMPARE(ok(QStringLiteral("title.layer_list"), {{"clip", clip}, {"params", true}})
                     .data["layers"].toArray()[0].toObject()["params"].toObject(),
            params);
        // Keyframes of an animated parameter, with times in timeline frames.
        ok(QStringLiteral("keyframe.set"),
            {{"clip", clip}, {"layer", layer["layer"]}, {"param", "size"}, {"at", 0}, {"value", "40"}});
        ok(QStringLiteral("keyframe.set"),
            {{"clip", clip}, {"layer", layer["layer"]}, {"param", "size"}, {"at", 24}, {"value", "80"}});
        const QJsonObject withKeys = ok(QStringLiteral("title.layer_list"), {{"clip", clip}, {"keyframes", true}})
                                         .data["layers"].toArray()[0].toObject();
        const QJsonArray keys = withKeys["keyframes"].toObject()["size"].toArray();
        QCOMPARE(keys.size(), 2);
        QCOMPARE(keys[1].toObject()["at"].toInteger(), qint64(24));
        QCOMPARE(keys[1].toObject()["value"].toDouble(), 80.0);
        // At another time the value follows the animation.
        const QJsonObject mid = ok(QStringLiteral("title.layer_list"), {{"clip", clip}, {"params", true}, {"at", 12}})
                                    .data["layers"].toArray()[0].toObject()["params"].toObject();
        QCOMPARE(mid["size"].toDouble(), 60.0);
    }

    void batchIsOneUndoStepAndAllOrNothing()
    {
        Project project;
        SelectionModel selection;
        LiveTarget target;
        target.project = &project;
        target.selection = &selection;
        const auto& registry = CommandRegistry::builtin();
        const CommandResult added = registry.executeLive(
            QStringLiteral("title.add"), {{"text", "One"}, {"at", 0}, {"duration", 48}}, target);
        QVERIFY2(added.ok, qPrintable(added.errorCode + added.error));
        const qint64 clip = added.data["clip"].toObject()["id"].toInteger();
        const int before = project.undoStack()->index();

        const QJsonArray steps {
            QJsonObject {{"command", "title.layer_set"},
                {"arguments", QJsonObject {{"clip", clip}, {"layer", 0}, {"text", "Batch text"}}}},
            QJsonObject {{"command", "title.layer_add"},
                {"arguments", QJsonObject {{"clip", clip}, {"text", "Second layer"}}}},
            QJsonObject {{"command", "subtitle.cue_add"},
                {"arguments", QJsonObject {{"start", 0}, {"end", 24}, {"text", "A cue"}}}}};
        const CommandResult batch = registry.executeLive(QStringLiteral("batch.run"), {{"steps", steps}}, target);
        QVERIFY2(batch.ok, qPrintable(batch.errorCode + batch.error));
        QCOMPARE(batch.data["results"].toArray().size(), 3);
        QCOMPARE(project.undoStack()->index(), before + 1); // one step for the three commands
        QCOMPARE(project.timeline()->data().subtitleTracks.size(), size_t(1));
        const auto layers = registry.executeLive(QStringLiteral("title.layer_list"), {{"clip", clip}}, target);
        QCOMPARE(layers.data["layers"].toArray().size(), 2);

        // A failing step cancels the whole batch: nothing stays, no step is left on the stack.
        const QJsonArray failing {
            QJsonObject {{"command", "title.layer_set"},
                {"arguments", QJsonObject {{"clip", clip}, {"layer", 0}, {"text", "Never kept"}}}},
            QJsonObject {{"command", "subtitle.cue_add"},
                {"arguments", QJsonObject {{"start", 10}, {"end", 20}, {"text", "overlaps"}}}}};
        const int index = project.undoStack()->index();
        const CommandResult refused = registry.executeLive(QStringLiteral("batch.run"), {{"steps", failing}}, target);
        QVERIFY(!refused.ok);
        QCOMPARE(refused.errorCode, QStringLiteral("overlap"));
        QVERIFY2(refused.error.contains(QStringLiteral("step 2")), qPrintable(refused.error));
        QCOMPARE(project.undoStack()->index(), index);
        const auto text = registry.executeLive(
            QStringLiteral("title.layer_list"), {{"clip", clip}, {"params", true}}, target);
        QCOMPARE(text.data["layers"].toArray()[0].toObject()["params"].toObject()["text"].toString(),
            QStringLiteral("Batch text"));

        // Steps that cannot be in a batch.
        for (const char* name : {"project.save", "batch.run", "render"}) {
            const QJsonArray one {QJsonObject {{"command", name}, {"arguments", QJsonObject()}}};
            QVERIFY2(!registry.executeLive(QStringLiteral("batch.run"), {{"steps", one}}, target).ok, name);
        }
        QVERIFY(!registry.executeLive(QStringLiteral("batch.run"), {{"steps", QJsonArray()}}, target).ok);
        QVERIFY(!registry.executeLive(QStringLiteral("batch.run"),
                     {{"steps", QJsonArray {QJsonObject {{"arguments", QJsonObject()}}}}}, target).ok);

        // The history can be read and stepped.
        const CommandResult info = registry.executeLive(QStringLiteral("undo.info"), {}, target);
        QVERIFY(info.ok);
        QCOMPARE(info.data["index"].toInt(), project.undoStack()->index());
        QCOMPARE(info.data["undoText"].toString(), QStringLiteral("Assistant: batch run"));
        QVERIFY(info.data["canUndo"].toBool());
        QVERIFY(!info.data["canRedo"].toBool());
        QVERIFY(info.data["history"].toArray().size() >= 2);
        // `expect` keeps a client from undoing something else.
        const CommandResult mismatch = registry.executeLive(
            QStringLiteral("undo.undo"), {{"expect", "Something else"}}, target);
        QVERIFY(!mismatch.ok);
        QCOMPARE(mismatch.errorCode, QStringLiteral("undo_mismatch"));
        QCOMPARE(project.undoStack()->index(), index);
        const CommandResult undone = registry.executeLive(
            QStringLiteral("undo.undo"), {{"expect", "Assistant: batch run"}}, target);
        QVERIFY2(undone.ok, qPrintable(undone.errorCode + undone.error));
        QCOMPARE(project.undoStack()->index(), index - 1);
        QCOMPARE(project.timeline()->data().subtitleTracks.size() == 0
                || project.timeline()->data().subtitleTracks[0].clips.empty(), true); // the cue is gone
        QVERIFY(registry.executeLive(QStringLiteral("undo.info"), {}, target).data["canRedo"].toBool());
        QVERIFY(registry.executeLive(QStringLiteral("undo.redo"), {}, target).ok);
        QCOMPARE(project.undoStack()->index(), index);
        // Nothing left to redo.
        QCOMPARE(registry.executeLive(QStringLiteral("undo.redo"), {}, target).errorCode,
            QStringLiteral("nothing_to_redo"));
        // File mode has no history.
        QCOMPARE(CommandRegistry::builtin().execute(QStringLiteral("undo.info"), {}).errorCode,
            QStringLiteral("live_only"));
    }

    void sessionInfoReportsPlayheadAndSelection()
    {
        Project project;
        SelectionModel selection;
        LiveTarget target;
        target.project = &project;
        target.selection = &selection;
        const auto& registry = CommandRegistry::builtin();
        const qint64 clip
            = registry.executeLive(QStringLiteral("title.add"), {{"text", "T"}, {"at", 10}, {"duration", 30}}, target)
                  .data["clip"].toObject()["id"].toInteger();
        project.timeline()->setPlayhead(24);
        selection.selectClip(quint64(clip));
        const QJsonObject info = registry.executeLive(QStringLiteral("session.info"), {}, target).data;
        QCOMPARE(info["mode"].toString(), QStringLiteral("live"));
        QCOMPARE(info["playhead"].toObject()["frame"].toInteger(), qint64(24));
        QVERIFY(!info["playhead"].toObject()["timecode"].toString().isEmpty());
        QCOMPARE(info["fps"].toDouble(), project.timeline()->data().fps.toDouble());
        const QJsonObject sel = info["selection"].toObject();
        QCOMPARE(sel["clips"].toArray().size(), 1);
        QCOMPARE(sel["clips"].toArray()[0].toObject()["id"].toInteger(), clip);
        QCOMPARE(sel["currentClip"].toInteger(), clip);
        QCOMPARE(sel["tracks"].toArray()[0].toString(), QStringLiteral("V1"));
        QVERIFY(info["undo"].toObject().contains("undoText"));
        QVERIFY(!info["activeTimeline"].isNull());
    }

    void batchOnAProjectFileSavesOnceOrNotAtAll()
    {
        makeProject();
        const QString steps = QStringLiteral(
            "[{\"command\":\"subtitle.cue_add\",\"arguments\":{\"start\":0,\"end\":24,\"text\":\"a\"}},"
            "{\"command\":\"subtitle.cue_add\",\"arguments\":{\"start\":24,\"end\":48,\"text\":\"b\"}}]");
        // The command line gives the steps as JSON text.
        ok(QStringLiteral("batch.run"), {{"steps", steps}});
        QCOMPARE(ok(QStringLiteral("subtitle.cue_list")).data["cues"].toArray().size(), 2);
        // A failing step: the file keeps the earlier state.
        const QString failing = QStringLiteral(
            "[{\"command\":\"subtitle.cue_add\",\"arguments\":{\"start\":60,\"end\":70,\"text\":\"c\"}},"
            "{\"command\":\"subtitle.cue_add\",\"arguments\":{\"start\":0,\"end\":10,\"text\":\"overlap\"}}]");
        bad(QStringLiteral("batch.run"), {{"steps", failing}}, QStringLiteral("overlap"));
        QCOMPARE(ok(QStringLiteral("subtitle.cue_list")).data["cues"].toArray().size(), 2);
        bad(QStringLiteral("batch.run"), {{"steps", "not json"}}, QStringLiteral("bad_value"));
    }
};

QTEST_MAIN(TestAssistantApi)
#include "test_assistantapi.moc"
