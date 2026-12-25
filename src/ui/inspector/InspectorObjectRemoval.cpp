// SPDX-License-Identifier: GPL-3.0-or-later
// InspectorObjectRemoval — the AI label, the buttons and the status under the parameters of the
// Object Removal effect (spec 354): Download Model, Generate AI Fill, Cancel. Part of
// InspectorPanel. The fill is made by removal::FillService on its own thread.
#include "compositing/tracking/RegionFollow.h"
#include "core/EditOps.h"
#include "core/MatchMove.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "magicmask/MagicMaskStore.h"
#include "matting/MatteService.h"
#include "removal/FillMath.h"
#include "removal/FillService.h"
#include "removal/FillStore.h"
#include "ui/common/AppContext.h"
#include "ui/dialogs/AiModelDialog.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/inspector/ParamAccess.h"
#include "ui/inspector/ParamGroupBox.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QRandomGenerator>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

quint64 magicMaskOf(const ClipData& clip)
{
    for (const GradeNode& n : clip.grade.nodes)
        if (n.magic.id != 0)
            return n.magic.id;
    return 0;
}

/// The mask of what to remove on each frame of the clip, as the effect's parameters say: the
/// region (timeline pixels, on a picture that fits the timeline) or the Magic Mask's subject.
std::function<QImage(int, QSize)> removalHoles(const ClipData& clip, const EffectInstance& fx,
    QSize timeline)
{
    const ParamSet params = fx.params;
    const quint64 magic = magicMaskOf(clip);
    const bool useMagic = params.staticValue(fxkeys::RemovalMask, fxkeys::RemovalMaskShape)
                              .toString()
        == fxkeys::RemovalMaskMagic;
    return [params, magic, useMagic, timeline](int frame, QSize size) {
        QImage hole(size, QImage::Format_Grayscale8);
        hole.fill(0);
        if (useMagic) {
            const auto mask = magicmask::MagicMaskStore::instance().get(magic, frame);
            if (!mask)
                return hole;
            const QImage fitted
                = mask->scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                      .convertToFormat(QImage::Format_Grayscale8);
            const double grow = params.value(fxkeys::RemovalGrow, frame, 10);
            return removal::grownMask(
                fitted, int(std::lround(grow * size.width() / std::max(1, mask->width()))));
        }
        // Source pixels per timeline pixel: the picture is fitted into the timeline.
        const double scale = std::max(double(size.width()) / std::max(1, timeline.width()),
            double(size.height()) / std::max(1, timeline.height()));
        const double w = std::max(1.0, params.value(fxkeys::Width, frame, 400)) * scale;
        const double h = std::max(1.0, params.value(fxkeys::Height, frame, 300)) * scale;
        const QPointF centre(
            size.width() / 2.0 + params.value(fxkeys::CenterX, frame, 0) * scale,
            size.height() / 2.0 + params.value(fxkeys::CenterY, frame, 0) * scale);
        const QRectF box(centre.x() - w / 2, centre.y() - h / 2, w, h);
        QPainter painter(&hole);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::white);
        if (params.staticValue(fxkeys::Shape).toString() == QLatin1String("ellipse"))
            painter.drawEllipse(box);
        else
            painter.drawRect(box);
        return hole;
    };
}

QString fillModeOf(const EffectInstance& fx)
{
    return fx.params.staticValue(fxkeys::FillMode, fxkeys::FillFrames).toString();
}

bool cameraFill(const EffectInstance& fx)
{
    return fillModeOf(fx) == fxkeys::FillCamera;
}

} // namespace

void InspectorPanel::buildRegionFollowRows(
    ParamGroupBox* group, const EffectInstance& fx, quint64 clipId)
{
    const quint64 effectId = fx.id;
    auto* row = new QWidget;
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* source = new QComboBox(row);
    source->setObjectName(QStringLiteral("RemovalFollowSource"));
    source->setToolTip(tr("What the region follows: a track of the object under it, a Match "
                          "Move effect of the clip, or one of its masks"));
    auto* follow = new QPushButton(tr("Follow"), row);
    follow->setObjectName(QStringLiteral("RemovalFollow"));
    follow->setToolTip(tr("Key Center, Width and Height on every frame. The region keeps its "
                          "place at the playhead and follows from there."));
    auto* stop = new QPushButton(tr("Cancel"), row);
    stop->setObjectName(QStringLiteral("RemovalFollowCancel"));
    layout->addWidget(source, 1);
    layout->addWidget(follow);
    layout->addWidget(stop);
    group->addWidgetRow(tr("Follow"), row);
    auto* status = new QLabel;
    status->setObjectName(QStringLiteral("RemovalFollowStatus"));
    status->setWordWrap(true);
    group->addWidgetRow(QString(), status);
    auto* plate = new QPushButton(tr("Use Frame at Playhead as Plate"));
    plate->setObjectName(QStringLiteral("RemovalPlate"));
    plate->setToolTip(tr("The clean plate is a frame of the clip that shows the background "
                         "without the object. For a steady camera."));
    group->addWidgetRow(QString(), plate);

    connect(stop, &QPushButton::clicked, this, [this] { m_effectTracker->stop(); });
    connect(plate, &QPushButton::clicked, this, [this, clipId, effectId] {
        const int64_t frame = localFrame(clipId);
        editClip(tr("Clean Plate Frame"), clipId, [effectId, frame](ClipData& c) {
            for (EffectInstance& e : c.effects)
                if (e.id == effectId)
                    e.params.setBase(fxkeys::PlateFrame, double(frame));
        });
    });
    connect(follow, &QPushButton::clicked, this, [this, clipId, effectId, source] {
        const QString kind = source->currentData().toStringList().value(0);
        const quint64 other = source->currentData().toStringList().value(1).toULongLong();
        if (kind.isEmpty() || !m_ctx.project)
            return;
        if (kind == QLatin1String("track")) {
            startRegionTrack(clipId, effectId);
            return;
        }
        const TimelineData& tl = m_ctx.project->timeline()->data();
        const QSizeF frameSize(tl.width, tl.height);
        const Rational fps = tl.fps;
        const int64_t frame = localFrame(clipId);
        bool stored = false;
        editClip(tr("Follow Object"), clipId, [&](ClipData& c) {
            EffectInstance* removal = nullptr;
            const EffectInstance* match = nullptr;
            for (EffectInstance& e : c.effects) {
                if (e.id == effectId)
                    removal = &e;
                else if (e.id == other)
                    match = &e;
            }
            if (!removal)
                return;
            if (kind == QLatin1String("mask")) {
                const MaskData* mask = paramaccess::mask(c, other);
                stored = mask && tracking::regionFromMask(*removal, *mask, c.duration);
            } else if (match) {
                stored = tracking::regionFromTrack(
                    *removal, c, *match, frame, frameSize, fps);
            }
        });
        m_regionMessageEffect = effectId;
        m_regionMessage = stored ? tr("The region follows.") : tr("There is nothing to follow.");
        refreshValues();
    });

    group->addHeaderRefresh(
        [this, effectId, source, follow, stop, status, plate](const ClipData& cd) {
            const EffectInstance* e = paramaccess::effect(cd, effectId);
            if (!e)
                return;
            QList<std::pair<QString, QStringList>> items;
            items.append({tr("The Object in the Region"), {QStringLiteral("track"), QString()}});
            int number = 0;
            for (const EffectInstance& other : cd.effects) {
                if (other.type != QLatin1String(fxid::MatchMove))
                    continue;
                ++number;
                if (matchmove::isActive(other))
                    items.append({tr("Match Move %1").arg(number),
                        {QStringLiteral("match"), QString::number(other.id)}});
            }
            for (int i = 0; i < cd.masks.size(); ++i)
                items.append({maskDisplayName(cd.masks[i], i),
                    {QStringLiteral("mask"), QString::number(cd.masks[i].id)}});
            bool same = source->count() == items.size();
            for (int i = 0; same && i < items.size(); ++i)
                same = source->itemText(i) == items[i].first
                    && source->itemData(i).toStringList() == items[i].second;
            if (!same) {
                const QStringList chosen = source->currentData().toStringList();
                source->clear();
                for (const auto& item : std::as_const(items))
                    source->addItem(item.first, item.second);
                source->setCurrentIndex(std::max(0, source->findData(chosen)));
            }
            const bool running = m_effectTracker->isRunning();
            const bool mine = running && m_maskTrack && m_maskTrack->regionEffect == effectId;
            follow->setEnabled(!running);
            stop->setVisible(mine);
            plate->setVisible(fillModeOf(*e) == fxkeys::FillPlate);
            QString text;
            if (mine)
                text = tr("Tracking... %1 frames")
                           .arg(m_maskTrack->samples.size() + m_effectTracker->samples().size());
            else if (m_regionMessageEffect == effectId)
                text = m_regionMessage;
            status->setVisible(!text.isEmpty());
            if (status->text() != text)
                status->setText(text);
        });
}

void InspectorPanel::buildObjectRemovalControls(
    ParamGroupBox* group, const EffectInstance& fx, quint64 clipId)
{
    if (fx.type != QLatin1String(fxid::ObjectRemoval))
        return;
    const quint64 effectId = fx.id;
    buildRegionFollowRows(group, fx, clipId);
    auto* badge = new QLabel(
        tr("AI Fill is an AI tool. The model runs on this computer; nothing is uploaded."));
    badge->setObjectName(QStringLiteral("AiLabel"));
    badge->setWordWrap(true);
    group->addWidgetRow(tr("AI"), badge);

    auto* buttons = new QWidget;
    auto* layout = new QHBoxLayout(buttons);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* download = new QPushButton(tr("Download Model..."));
    download->setObjectName(QStringLiteral("FillDownload"));
    download->setToolTip(tr("Shows what is downloaded, from where and under which licence, and "
                            "only downloads it when you press Download there."));
    auto* generate = new QPushButton(tr("Generate AI Fill"));
    generate->setObjectName(QStringLiteral("FillGenerate"));
    generate->setToolTip(tr("Fill the removed object on every frame of the clip. Generate again "
                            "after changing the region, the mask or the trim."));
    auto* cancel = new QPushButton(tr("Cancel"));
    cancel->setObjectName(QStringLiteral("FillCancel"));
    layout->addWidget(download);
    layout->addWidget(generate);
    layout->addWidget(cancel);
    layout->addStretch(1);
    group->addWidgetRow(QString(), buttons);
    auto* progress = new QProgressBar;
    progress->setObjectName(QStringLiteral("FillProgress"));
    group->addWidgetRow(QString(), progress);
    auto* status = new QLabel;
    status->setObjectName(QStringLiteral("FillStatus"));
    status->setWordWrap(true);
    group->addWidgetRow(QString(), status);

    connect(download, &QPushButton::clicked, this, [this] {
        ModelDownloadDialog::run(this, removal::fillModel());
        refreshValues();
    });
    connect(cancel, &QPushButton::clicked, this,
        [] { removal::FillService::instance().cancel(); });
    connect(generate, &QPushButton::clicked, this, [this, clipId, effectId] {
        const ClipData* c = clip(clipId);
        if (!c || !m_ctx.project || !m_ctx.project->mediaPool()
            || removal::FillService::instance().isRunning())
            return;
        const MediaItem* item = m_ctx.project->mediaPool()->item(c->mediaId);
        const EffectInstance* e = paramaccess::effect(*c, effectId);
        if (!item || !e)
            return;
        const TimelineData& data = m_ctx.project->timeline()->data();
        removal::FillRequest request;
        request.fillId = e->params.staticValue(fxkeys::FillId).toString().toULongLong();
        if (request.fillId == 0)
            request.fillId = QRandomGenerator::global()->generate64() | 1;
        request.mediaPath = item->path;
        for (int64_t f = 0; f < c->duration; ++f)
            request.ms.push_back(matting::matteKeyMs(
                double(c->sourceTimeUsAt(c->start + f, data.fps)) / 1e6));
        request.hole = removalHoles(*c, *e, QSize(data.width, data.height));
        request.useModel = !cameraFill(*e);
        const QString mode = request.useModel ? fxkeys::FillAi : fxkeys::FillCamera;
        const QString id = QString::number(request.fillId);
        // Choosing to generate also chooses to show the result.
        editClip(tr("Generate Fill"), clipId, [effectId, id, mode](ClipData& clipData) {
            for (EffectInstance& x : clipData.effects)
                if (x.id == effectId) {
                    x.params.setStatic(fxkeys::FillId, id);
                    x.params.setStatic(fxkeys::FillMode, mode);
                }
        });
        removal::FillService::instance().start(std::move(request));
        refreshValues();
    });
    connect(&removal::FillService::instance(), &removal::FillService::changed, group, [this] {
        refreshValues();
    });

    group->addHeaderRefresh([effectId, download, generate, cancel, progress, status](
                                const ClipData& cd) {
        const EffectInstance* e = paramaccess::effect(cd, effectId);
        if (!e)
            return;
        auto& service = removal::FillService::instance();
        const quint64 id = e->params.staticValue(fxkeys::FillId).toString().toULongLong();
        const bool mine = id != 0 && service.runningId() == id;
        const bool runtime = matting::runtimeCompiledIn() || service.hasStandInModel();
        const bool installed
            = matting::isInstalled(removal::fillModel()) || service.hasStandInModel();
        const bool magic = e->params
                               .staticValue(fxkeys::RemovalMask, fxkeys::RemovalMaskShape)
                               .toString()
            == fxkeys::RemovalMaskMagic;
        const bool noMask = magic && magicMaskOf(cd) == 0;
        // The fill of a moving camera takes real background only: no model.
        const bool camera = cameraFill(*e);
        download->setVisible(!camera && !installed && runtime);
        generate->setText(camera ? QObject::tr("Generate Fill") : QObject::tr("Generate AI Fill"));
        generate->setEnabled(
            (camera || (installed && runtime)) && !noMask && !service.isRunning());
        cancel->setVisible(mine);
        progress->setVisible(mine);
        if (mine) {
            progress->setMaximum(std::max(1, service.total()));
            progress->setValue(service.done());
        }
        QString text;
        if (noMask)
            text = QObject::tr("This clip has no Magic Mask yet: make one in the Magic Mask "
                               "palette of the Color page.");
        else if (mine)
            text = QObject::tr("Filling the clip...");
        else if (camera && service.message(id).isEmpty()
            && (id == 0 || removal::FillStore::instance().count(id) == 0))
            text = QObject::tr("Press Generate Fill. Background that other frames show is "
                               "carried along with the camera; no model is used.");
        else if (camera)
            text = !service.message(id).isEmpty() ? service.message(id)
                                                  : QObject::tr("The fill is ready.");
        else if (!runtime)
            text = QObject::tr("AI Fill is not part of this build.");
        else if (!installed)
            text = QObject::tr("AI Fill needs its model. Surrounding Frames works without it.");
        else if (!service.message(id).isEmpty())
            text = service.message(id);
        else if (id != 0 && removal::FillStore::instance().count(id) > 0)
            text = QObject::tr("The AI fill is ready.");
        else
            text = QObject::tr("Press Generate AI Fill. Background that other frames show is "
                               "used first; only the rest is painted by the model.");
        if (status->text() != text)
            status->setText(text);
    });
}

} // namespace kk
