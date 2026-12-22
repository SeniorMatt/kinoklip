// SPDX-License-Identifier: GPL-3.0-or-later
// `:clip ...` and the Space c keys of Vim mode, and the render queue keys (Space x).
#include "app/VimController.h"

#include "app/MainWindow.h"
#include "core/Grade.h"
#include "core/LevelOps.h"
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
    // Several selected clips all change. One left selected elsewhere (a title just added) does
    // not stand in for the clip under the cursor.
    const QVector<quint64> selected = m_host->selectedClips();
    const QVector<quint64> here = cursorClips();
    const auto apart = [&](quint64 id) {
        const ClipData* a = ops::clipById(data, id);
        const ClipData* b = ops::clipById(data, selected.first());
        return id != selected.first() && !(a && b && a->linkGroup && a->linkGroup == b->linkGroup);
    };
    const bool several = !selected.isEmpty() && std::any_of(selected.begin(), selected.end(), apart);
    QVector<quint64> ids = several || here.isEmpty() ? selected : here;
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

    double number[2] = {0, 0};
    for (qsizetype i = 0; i < args.size(); ++i) {
        bool good = false;
        number[i] = args[i].toDouble(&good);
        if (!good)
            return tr("clip %1 wants %2").arg(what).arg(args.size());
    }
    const double v = number[0];
    const bool inRange = what == QLatin1String("volume") ? v >= -96 && v <= 24
        : what == QLatin1String("opacity")               ? v >= 0 && v <= 100
        : what == QLatin1String("saturation")            ? v >= 0 && v <= 4
        : what == QLatin1String("speed")                 ? v >= 0.01 && v <= 100
        : what == QLatin1String("zoom")                  ? v > 0
        : what == QLatin1String("fadein") || what == QLatin1String("fadeout") ? v >= 0
                                                                              : true;
    if (!inRange)
        return tr("clip %1 wants %2").arg(what, args.value(0));

    // Every target changes in one undo step.
    const QVector<quint64> ids = clipTargets();
    const bool changed = timelineedit::runEdit(m_ctx.project, tr("Set Clip"), [&](TimelineData& d) {
        bool any = false;
        QVector<quint64> speeds;
        for (const quint64 id : ids) {
            const auto loc = ops::findClip(d, id);
            ClipData* c = ops::clipById(d, id);
            if (!loc || !c || d.track(loc->track)->locked)
                continue;
            const bool video = loc->track.type == TrackType::Video;
            if (what == QLatin1String("speed")) {
                speeds.append(id);
            } else if (what == QLatin1String("fadein") || what == QLatin1String("fadeout")) {
                levelops::setFade(d, id, what == QLatin1String("fadein"), int64_t(v));
            } else if (reset) {
                if (video) {
                    for (const auto& [key, value] :
                        {std::pair {keys::ZoomX, 1.0}, std::pair {keys::ZoomY, 1.0},
                            std::pair {keys::PosX, 0.0}, std::pair {keys::PosY, 0.0},
                            std::pair {keys::Rotation, 0.0}, std::pair {keys::Opacity, 100.0}})
                        c->transform.setBase(key, value);
                } else {
                    c->audio.setBase(keys::VolumeDb, 0.0);
                }
                levelops::setFade(d, id, true, 0);
                levelops::setFade(d, id, false, 0);
            } else if (what == QLatin1String("volume")) {
                if (video)
                    continue;
                c->audio.setBase(keys::VolumeDb, v);
            } else if (!video) {
                continue;
            } else if (what == QLatin1String("opacity")) {
                c->transform.setBase(keys::Opacity, v);
            } else if (what == QLatin1String("zoom")) {
                c->transform.setBase(keys::ZoomX, v);
                c->transform.setBase(keys::ZoomY, v);
            } else if (what == QLatin1String("rotation")) {
                c->transform.setBase(keys::Rotation, v);
            } else if (position) {
                c->transform.setBase(keys::PosX, number[0]);
                c->transform.setBase(keys::PosY, number[1]);
            } else if (what == QLatin1String("saturation")) {
                // The clip's first grade node, made if needed.
                if (c->grade.nodes.isEmpty())
                    gradeops::addSerialNode(c->grade, 0);
                c->grade.nodes.first().params.setBase(gradekeys::Saturation, v);
            }
            any = true;
        }
        if (!speeds.isEmpty())
            timelineedit::applyClipSpeedsSynced(d, speeds, [v](const ClipData&) { return v; });
        return any;
    });
    if (!changed)
        return tr("No clip for clip %1 here").arg(what);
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
