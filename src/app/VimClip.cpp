// SPDX-License-Identifier: GPL-3.0-or-later
// `:clip ...` and the Space c keys of Vim mode, and the render queue keys (Space x).
#include "app/VimController.h"

#include "app/MainWindow.h"
#include "core/Grade.h"
#include "core/ParamKeys.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "core/TimelineData.h"
#include "export/RenderQueue.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/VimCommandLine.h"
#include "ui/deliver/DeliverPage.h"
#include "ui/timeline/TimelineEditUtil.h"
#include "ui/timeline/VimTimelineHost.h"

#include <QAction>

namespace kk {

namespace {

namespace ops = editops;

const QStringList kClipValues {QStringLiteral("volume"), QStringLiteral("opacity"),
    QStringLiteral("zoom"), QStringLiteral("position"), QStringLiteral("rotation"),
    QStringLiteral("speed"), QStringLiteral("fadein"), QStringLiteral("fadeout"),
    QStringLiteral("reset"), QStringLiteral("saturation")};

} // namespace

bool VimController::isClipValue(const QString& word)
{
    return kClipValues.contains(word);
}

QVector<quint64> VimController::clipTargets() const
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    QVector<quint64> ids = m_host->selectedClips();
    if (ids.isEmpty())
        ids = cursorClips();
    // The linked sound or picture comes along: volume finds it from a video clip.
    QVector<quint64> all;
    for (const quint64 id : std::as_const(ids)) {
        const ClipData* clip = ops::clipById(data, id);
        if (!clip)
            continue;
        if (!all.contains(id))
            all.append(id);
        if (!clip->linkGroup)
            continue;
        for (const auto* tracks : {&data.videoTracks, &data.audioTracks}) {
            for (const TrackData& t : *tracks) {
                for (const ClipData& c : t.clips) {
                    if (c.linkGroup == clip->linkGroup && !all.contains(c.id))
                        all.append(c.id);
                }
            }
        }
    }
    return all;
}

QString VimController::clipCommand(const QStringList& words, bool* ok)
{
    *ok = false;
    const QString what = words[1];
    const QStringList args = words.mid(2);
    const bool reset = what == QLatin1String("reset");
    const bool position = what == QLatin1String("position");
    if (args.size() != (reset ? 0 : position ? 2 : 1))
        return tr("clip %1 wants %2").arg(what).arg(reset ? 0 : position ? 2 : 1);

    const TimelineData& data = m_ctx.project->timeline()->data();
    if (what == QLatin1String("saturation")) {
        // The colour of the clip: the saturation of its first grade node (made if needed).
        bool number = false;
        const double value = args[0].toDouble(&number);
        if (!number || value < 0 || value > 4)
            return tr("clip %1 wants %2").arg(what).arg(QStringLiteral("0-4"));
        const QVector<quint64> ids = clipTargets();
        const bool changed = timelineedit::runEdit(
            m_ctx.project, tr("Set Clip"), [&](TimelineData& d) {
                bool any = false;
                for (const quint64 id : ids) {
                    const auto loc = ops::findClip(d, id);
                    ClipData* c = ops::clipById(d, id);
                    if (!loc || !c || loc->track.type != TrackType::Video
                        || d.track(loc->track)->locked)
                        continue;
                    if (c->grade.nodes.isEmpty())
                        gradeops::addSerialNode(c->grade, 0);
                    c->grade.nodes.first().params.setBase(gradekeys::Saturation, value);
                    any = true;
                }
                return any;
            });
        if (!changed)
            return tr("No clip for clip %1 here").arg(what);
        *ok = true;
        return tr("done");
    }
    QVector<QString> lines;
    QVector<quint64> linksDone;
    for (const quint64 id : clipTargets()) {
        const auto loc = ops::findClip(data, id);
        const ClipData* clip = ops::clipById(data, id);
        if (!loc || !clip)
            continue;
        const bool video = loc->track.type == TrackType::Video;
        QString options;
        if (what == QLatin1String("volume") && !video)
            options = QStringLiteral("--volume %1").arg(args[0]);
        else if (what == QLatin1String("speed")) {
            // Linked clips follow their partner: once per link group.
            if (clip->linkGroup && linksDone.contains(clip->linkGroup))
                continue;
            linksDone.append(clip->linkGroup);
            options = QStringLiteral("--speed %1").arg(args[0]);
        } else if (what == QLatin1String("fadein"))
            options = QStringLiteral("--fade-in %1").arg(args[0]);
        else if (what == QLatin1String("fadeout"))
            options = QStringLiteral("--fade-out %1").arg(args[0]);
        else if (reset)
            options = video ? QStringLiteral("--zoom 1 --pos-x 0 --pos-y 0 --rotation 0 "
                                             "--opacity 100 --fade-in 0 --fade-out 0")
                            : QStringLiteral("--volume 0 --fade-in 0 --fade-out 0");
        else if (video && position)
            options = QStringLiteral("--pos-x %1 --pos-y %2").arg(args[0], args[1]);
        else if (video && what != QLatin1String("volume"))
            options = QStringLiteral("--%1 %2").arg(what, args[0]);
        if (!options.isEmpty())
            lines.append(QStringLiteral("clip set --clip %1 %2").arg(id).arg(options));
    }
    if (lines.isEmpty())
        return tr("No clip for clip %1 here").arg(what);

    // All of them are one undo step.
    m_ctx.project->beginEdit(tr("Set Clip"));
    QString error;
    for (const QString& line : std::as_const(lines)) {
        bool good = true;
        const QString message = runCommand(line, &good);
        if (!good)
            error = message;
    }
    m_ctx.project->endEdit();
    if (!error.isEmpty())
        return error;
    *ok = true;
    return tr("done");
}

void VimController::promptClip(const QString& what)
{
    const TimelineData& data = m_ctx.project->timeline()->data();
    const bool sound = what == QLatin1String("volume");
    QString value;
    for (const quint64 id : clipTargets()) {
        const auto loc = ops::findClip(data, id);
        const ClipData* c = ops::clipById(data, id);
        if (!loc || !c || (sound && loc->track.type != TrackType::Audio))
            continue;
        const int64_t at = std::clamp<int64_t>(
            m_host->playhead() - c->start, 0, std::max<int64_t>(0, c->duration - 1));
        const auto of = [&](const QString& key, double fallback) {
            return QString::number(c->transform.value(key, at, fallback));
        };
        if (sound)
            value = QString::number(c->audio.value(keys::VolumeDb, at, 0.0));
        else if (what == QLatin1String("saturation"))
            value = QString::number(c->grade.nodes.isEmpty()
                    ? 1.0
                    : c->grade.nodes.first().params.value(gradekeys::Saturation, at, 1.0));
        else if (what == QLatin1String("opacity"))
            value = of(keys::Opacity, 100);
        else if (what == QLatin1String("zoom"))
            value = of(keys::ZoomX, 1);
        else if (what == QLatin1String("rotation"))
            value = of(keys::Rotation, 0);
        else if (what == QLatin1String("position"))
            value = of(keys::PosX, 0) + QLatin1Char(' ') + of(keys::PosY, 0);
        else if (what == QLatin1String("speed"))
            value = QString::number(c->speed);
        else if (what == QLatin1String("fadein"))
            value = QString::number(c->fadeInFrames);
        else
            value = QString::number(c->fadeOutFrames);
        break;
    }
    if (value.isEmpty()) {
        showResult(tr("No clip under the cursor"), false);
        return;
    }
    showCommandLine(false);
    const QString head = QStringLiteral("clip %1 ").arg(what);
    m_line->setText(head + value);
    m_line->setSelection(int(head.size()), int(value.size())); // typing replaces the value
}

void VimController::renderQueueKey(bool start)
{
    if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("view.page_deliver")))
        m_ctx.actions->action(QStringLiteral("view.page_deliver"))->trigger();
    auto* window = qobject_cast<MainWindow*>(m_window);
    DeliverPage* page = window ? window->deliverPage() : nullptr;
    if (!page) {
        showResult(tr("No Deliver page here"), false);
        return;
    }
    if (start)
        page->renderQueue()->startAll();
    else if (page->addCurrentToQueue())
        showResult(tr("Added to the render queue"), true);
}

} // namespace kk
