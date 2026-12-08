// SPDX-License-Identifier: GPL-3.0-or-later
// Commands: batch.run (several commands as one undo step), undo.info, undo.undo, undo.redo
// (the project's undo history, inspectable and steppable by a client; GitHub issue 26).
#include "app/commands/Command.h"
#include "app/commands/CommandSupport.h"
#include "core/Project.h"

#include <QUndoStack>

#include <algorithm>

namespace kk::commands {

namespace {

constexpr int kMaxBatchSteps = 200;

QJsonObject undoJson(const QUndoStack& stack, int limit)
{
    QJsonArray history;
    // The newest `limit` steps, oldest first; index counts the steps done (the stack's index).
    const int first = std::max(0, stack.count() - limit);
    for (int i = first; i < stack.count(); ++i)
        history.append(QJsonObject {{QStringLiteral("index"), i + 1},
            {QStringLiteral("text"), stack.text(i)}, {QStringLiteral("done"), i < stack.index()}});
    return {{QStringLiteral("index"), stack.index()}, {QStringLiteral("count"), stack.count()},
        {QStringLiteral("canUndo"), stack.canUndo()}, {QStringLiteral("canRedo"), stack.canRedo()},
        {QStringLiteral("undoText"), stack.undoText()},
        {QStringLiteral("redoText"), stack.redoText()}, {QStringLiteral("clean"), stack.isClean()},
        {QStringLiteral("history"), history}};
}

std::optional<CommandResult> needWindow(const CommandContext& ctx)
{
    if (!ctx.live || !ctx.project)
        return fail("live_only",
            QStringLiteral("there is no undo history in file mode: every call changes the file "
                           "for good; undo works on the project open in a Kinoklip window"));
    return std::nullopt;
}

CommandResult runBatch(CommandContext& ctx, const CommandArgs& args)
{
    const QJsonValue stepsValue = args.values().value(QStringLiteral("steps"));
    if (!stepsValue.isArray())
        return fail("bad_value", QStringLiteral("`steps` must be an array of {command, arguments}"));
    const QJsonArray steps = stepsValue.toArray();
    if (steps.isEmpty())
        return fail("missing_parameter", QStringLiteral("`steps` is empty"));
    if (steps.size() > kMaxBatchSteps)
        return fail("out_of_range",
            QStringLiteral("a batch holds at most %1 steps").arg(kMaxBatchSteps));
    QJsonArray results;
    for (int i = 0; i < steps.size(); ++i) {
        const QJsonObject step = steps[i].toObject();
        const QString name = step.value(QStringLiteral("command")).toString();
        if (name.isEmpty())
            return fail("bad_value",
                QStringLiteral("step %1 has no `command` (each step is {command, arguments})")
                    .arg(i + 1));
        const CommandResult r = CommandRegistry::builtin().runStep(
            name, step.value(QStringLiteral("arguments")).toObject(), ctx);
        if (!r.ok)
            // The whole batch fails: in the window nothing it did stays, a project file is not
            // saved.
            return CommandResult::failure(r.errorCode,
                QStringLiteral("step %1 (%2) failed: %3 - nothing was changed")
                    .arg(i + 1)
                    .arg(name, r.error));
        results.append(QJsonObject {{QStringLiteral("step"), i + 1},
            {QStringLiteral("command"), name}, {QStringLiteral("result"), r.data},
            {QStringLiteral("text"), r.text}});
    }
    return CommandResult::success({{QStringLiteral("results"), results},
                                      {QStringLiteral("steps"), int(steps.size())}},
        QStringLiteral("%1 step(s) done as one undo step").arg(steps.size()));
}

CommandResult runUndoInfo(CommandContext& ctx, const CommandArgs& args)
{
    if (auto bad = needWindow(ctx))
        return *bad;
    const int limit = int(std::clamp<qint64>(args.integer(QStringLiteral("limit"), 10), 1, 200));
    const QUndoStack& stack = *ctx.project->undoStack();
    return CommandResult::success(undoJson(stack, limit),
        stack.canUndo() ? QStringLiteral("next undo: \"%1\" (%2 of %3 steps done)")
                              .arg(stack.undoText())
                              .arg(stack.index())
                              .arg(stack.count())
                        : QStringLiteral("nothing to undo"));
}

/// undo.undo / undo.redo: @p redo picks the direction.
CommandResult stepHistory(CommandContext& ctx, const CommandArgs& args, bool redo)
{
    if (auto bad = needWindow(ctx))
        return *bad;
    Project& project = *ctx.project;
    if (project.isEditing())
        return fail("window_busy",
            QStringLiteral("the window is in the middle of an edit (%1); try again in a moment")
                .arg(project.openEditLabel()));
    const QUndoStack& stack = *project.undoStack();
    // `expect` guards against stepping over something else: the text of the step it would undo
    // (or redo) must be the one the client means.
    const QString next = redo ? stack.redoText() : stack.undoText();
    if (args.has(QStringLiteral("expect")) && args.string(QStringLiteral("expect")) != next)
        return fail("undo_mismatch",
            QStringLiteral("the next step to %1 is \"%2\", not \"%3\"; nothing was changed")
                .arg(redo ? QStringLiteral("redo") : QStringLiteral("undo"), next,
                    args.string(QStringLiteral("expect"))));
    const int wanted = int(std::clamp<qint64>(args.integer(QStringLiteral("steps"), 1), 1, 100));
    int done = 0;
    for (; done < wanted && (redo ? stack.canRedo() : stack.canUndo()); ++done) {
        if (redo)
            project.redo();
        else
            project.undo();
    }
    if (done == 0)
        return fail(redo ? "nothing_to_redo" : "nothing_to_undo",
            redo ? QStringLiteral("there is nothing to redo")
                 : QStringLiteral("there is nothing to undo"));
    return CommandResult::success(undoJson(stack, 10),
        QStringLiteral("%1 %2 step(s)").arg(redo ? QStringLiteral("redid") : QStringLiteral("undid")).arg(done));
}

CommandResult runUndo(CommandContext& ctx, const CommandArgs& args)
{
    return stepHistory(ctx, args, false);
}

CommandResult runRedo(CommandContext& ctx, const CommandArgs& args)
{
    return stepHistory(ctx, args, true);
}

} // namespace

void registerSessionCommands(CommandRegistry& registry)
{
    registry.add({{QStringLiteral("batch.run"),
                      QStringLiteral("Run several commands one after the other as ONE transaction: "
                                     "one undo step in the window, and if any step fails none of "
                                     "them is kept. `steps` is an array of {\"command\": "
                                     "\"title.layer_set\", \"arguments\": {...}} using the other "
                                     "tools' parameter names (leave out project / output). "
                                     "Commands that save, select a timeline, render or create a "
                                     "project cannot be steps."),
                      {{QStringLiteral("steps"), ParamType::Json,
                          QStringLiteral("array of {command, arguments}, at most 200"), true, {},
                          {}}},
                      ProjectUse::Modify, true},
        runBatch});
    registry.add({{QStringLiteral("undo.info"),
                      QStringLiteral("Show the project's undo history (live mode): the newest "
                                     "steps with their names, how many are done, and what undo / "
                                     "redo would do next. Note `index` after your own batch to "
                                     "see later whether it is still the last step."),
                      {{QStringLiteral("limit"), ParamType::Integer,
                          QStringLiteral("how many of the newest steps to list"), false,
                          QStringLiteral("10"), {}}},
                      ProjectUse::None, false},
        runUndoInfo});
    const ParamSpec steps {QStringLiteral("steps"), ParamType::Integer,
        QStringLiteral("how many steps"), false, QStringLiteral("1"), {}};
    const ParamSpec expect {QStringLiteral("expect"), ParamType::String,
        QStringLiteral("only if the next step has exactly this name (undo.info shows it); "
                       "otherwise nothing is changed (undo_mismatch)"),
        false, {}, {}};
    registry.add({{QStringLiteral("undo.undo"),
                      QStringLiteral("Undo the last step of the open project (live mode), like "
                                     "Edit > Undo."),
                      {steps, expect}, ProjectUse::None, false},
        runUndo});
    registry.add({{QStringLiteral("undo.redo"),
                      QStringLiteral("Redo the last undone step of the open project (live mode)."),
                      {steps, expect}, ProjectUse::None, false},
        runRedo});
}

} // namespace kk::commands
