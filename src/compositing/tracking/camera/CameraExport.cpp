// SPDX-License-Identifier: GPL-3.0-or-later
#include "compositing/tracking/camera/CameraExport.h"

#include "core/CompOps.h"
#include "core/NodeRegistry.h"

#include <QStringList>

#include <cmath>
#include <numbers>

namespace kk::camtrack {

int64_t dataOffset(const CompNode& tracker)
{
    const auto it = tracker.params.values.constFind(nodekeys::CamAnchor);
    return it != tracker.params.values.constEnd() && !it->keys.isEmpty() ? it->keys.first().frame : 0;
}

void storeData(CompNode& tracker, const CameraData& data, bool anchor)
{
    tracker.params.setStatic(nodekeys::CamData, data.encode());
    if (anchor) {
        AnimatedValue value;
        value.setKey(0, 0, Interp::Linear);
        tracker.params.values.insert(nodekeys::CamAnchor, value);
    }
}

std::optional<CameraData> nodeData(const CompNode& tracker)
{
    return CameraData::decode(tracker.params.staticValue(nodekeys::CamData).toString());
}

bool deleteTracks(Composition& comp, quint64 tracker, const QSet<int>& ids)
{
    CompNode* t = comp.node(tracker);
    if (!t || t->locked || ids.isEmpty())
        return false;
    std::optional<CameraData> data = nodeData(*t);
    if (!data)
        return false;
    const size_t before = data->tracks.tracks.size();
    std::erase_if(data->tracks.tracks, [&](const Track& x) { return ids.contains(x.id); });
    std::erase_if(data->solve.points, [&](const SolvedPoint& x) { return ids.contains(x.trackId); });
    std::erase_if(data->solve.rejected, [&](int id) { return ids.contains(id); });
    if (data->tracks.tracks.size() == before)
        return false;
    storeData(*t, *data, false);
    return true;
}

bool exportCamera(Composition& comp, quint64 tracker, ExportedNodes* made)
{
    const CompNode* t = comp.node(tracker);
    if (!t || t->type != nodetypes::CameraTracker)
        return false;
    const std::optional<CameraData> data = nodeData(*t);
    if (!data || !data->solve.ok() || data->tracks.width <= 0)
        return false;
    const int64_t offset = dataOffset(*t);
    const QPointF at = t->position;

    // The nodes of an earlier export that are all still there are updated.
    const QStringList stored = t->params.staticValue(nodekeys::CamExport).toString().split(QLatin1Char(','));
    ExportedNodes ids;
    if (stored.size() == 5) {
        ids = {stored[0].toULongLong(), stored[1].toULongLong(), stored[2].toULongLong(),
            stored[3].toULongLong(), stored[4].toULongLong()};
    }
    const auto is = [&](quint64 id, const QString& type) {
        const CompNode* n = comp.node(id);
        return n && n->type == type;
    };
    if (!(is(ids.camera, nodetypes::Camera3D) && is(ids.cloud, nodetypes::PointCloud3D))) {
        // Whatever reads the tracker will read the Merge over it instead.
        std::vector<std::pair<quint64, QString>> readers;
        for (const CompNode& n : comp.nodes) {
            for (auto it = n.inputs.constBegin(); it != n.inputs.constEnd(); ++it) {
                if (it->nodeId == tracker)
                    readers.emplace_back(n.id, it.key());
            }
        }
        // Room for the Merge behind the tracker, the 3D scene in a row of its own below; a node is
        // about 3.5 units wide.
        constexpr double kColumn = 4.5;
        QVector<quint64> behind;
        for (const CompNode& n : comp.nodes) {
            if (n.id != tracker && compops::dependsOn(comp, n.id, tracker))
                behind.append(n.id);
        }
        compops::moveNodes(comp, behind, QPointF(kColumn, 0));
        ids.camera = compops::addNode(comp, nodetypes::Camera3D, at + QPointF(-kColumn, 3));
        ids.cloud = compops::addNode(comp, nodetypes::PointCloud3D, at + QPointF(-kColumn, 5));
        ids.merge3d = compops::addNode(comp, nodetypes::Merge3D, at + QPointF(0, 3));
        ids.renderer = compops::addNode(comp, nodetypes::Renderer3D, at + QPointF(kColumn, 3));
        ids.merge = compops::addNode(comp, nodetypes::Merge, at + QPointF(kColumn, 0));
        compops::connect(comp, ids.camera, 0, ids.merge3d, nodeports::Scene1);
        compops::connect(comp, ids.cloud, 0, ids.merge3d, nodeports::Scene2);
        compops::connect(comp, ids.merge3d, 0, ids.renderer, nodeports::Input);
        compops::connect(comp, tracker, 0, ids.merge, nodeports::Background);
        compops::connect(comp, ids.renderer, 0, ids.merge, nodeports::Foreground);
        for (const auto& [node, port] : readers) {
            if (CompNode* n = comp.node(node))
                n->inputs.insert(port, NodeLink {ids.merge, 0});
        }
    }

    const SceneMapping mapping(*data);
    CompNode* camera = comp.node(ids.camera);
    AnimatedValue x, y, z, rx, ry, rz;
    ScenePose previous;
    for (int f = 0; f < data->tracks.frames; ++f) {
        const ScenePose p = mapping.pose(f, f ? &previous : nullptr);
        const int64_t frame = f + offset;
        x.setKey(frame, p.position.x, Interp::Linear);
        y.setKey(frame, p.position.y, Interp::Linear);
        z.setKey(frame, p.position.z, Interp::Linear);
        rx.setKey(frame, p.degrees.x, Interp::Linear);
        ry.setKey(frame, p.degrees.y, Interp::Linear);
        rz.setKey(frame, p.degrees.z, Interp::Linear);
        previous = p;
    }
    camera->params.values.insert(nodekeys::TranslateX, x);
    camera->params.values.insert(nodekeys::TranslateY, y);
    camera->params.values.insert(nodekeys::TranslateZ, z);
    camera->params.values.insert(nodekeys::RotateX, rx);
    camera->params.values.insert(nodekeys::RotateY, ry);
    camera->params.values.insert(nodekeys::RotateZ, rz);
    camera->params.setStatic(nodekeys::ViewBy, cameraviews::AngleOfView);
    camera->params.setBase(nodekeys::AngleOfView,
        2 * std::atan(data->tracks.width / (2 * data->solve.focalPx)) * 180.0 / std::numbers::pi);
    camera->params.setBase(nodekeys::NearClip, 0.001);
    camera->params.setBase(nodekeys::FarClip, 100000);

    QStringList points;
    for (V3 p : mapping.points()) {
        points << QStringLiteral("%1 %2 %3").arg(p.x, 0, 'g', 7).arg(p.y, 0, 'g', 7).arg(p.z, 0, 'g', 7);
    }
    comp.node(ids.cloud)->params.setStatic(nodekeys::Points, points.join(QLatin1Char(';')));
    if (CompNode* renderer = comp.node(ids.renderer))
        renderer->params.setBase(nodekeys::LensK1, data->solve.k1);
    comp.node(tracker)->params.setStatic(nodekeys::CamExport,
        QStringLiteral("%1,%2,%3,%4,%5").arg(ids.camera).arg(ids.cloud).arg(ids.merge3d).arg(ids.renderer).arg(ids.merge));
    if (made)
        *made = ids;
    return true;
}

} // namespace kk::camtrack
