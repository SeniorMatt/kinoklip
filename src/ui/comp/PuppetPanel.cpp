// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/comp/PuppetPanel.h"

#include "compositing/puppet/Puppet.h"
#include "core/NodeRegistry.h"
#include "core/Project.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "render/CompPuppet.h"
#include "ui/common/AppContext.h"
#include "ui/common/Metrics.h"
#include "ui/comp/CompSession.h"

#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

PuppetPanel::PuppetPanel(AppContext& ctx, CompSession* session, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
    , m_session(session)
{
    setObjectName(QStringLiteral("PuppetPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceM, metrics::kSpaceS, metrics::kSpaceM, metrics::kSpaceS);
    m_status = new QLabel;
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    auto* form = new QFormLayout;
    m_angle = new QDoubleSpinBox;
    m_angle->setObjectName(QStringLiteral("PuppetAngle"));
    m_angle->setRange(-3600, 3600);
    m_angle->setSuffix(QStringLiteral("°"));
    m_angle->setKeyboardTracking(false);
    m_stiffness = new QDoubleSpinBox;
    m_stiffness->setObjectName(QStringLiteral("PuppetStiffness"));
    m_stiffness->setRange(0, 1);
    m_stiffness->setSingleStep(0.1);
    m_stiffness->setKeyboardTracking(false);
    m_stiffness->setToolTip(tr("How rigid the picture stays around the pin"));
    form->addRow(tr("Pin Angle"), m_angle);
    form->addRow(tr("Pin Stiffness"), m_stiffness);
    layout->addLayout(form);
    auto* row = new QHBoxLayout;
    const auto button = [row](const QString& name, const QString& text, const QString& tip) {
        auto* b = new QToolButton;
        b->setObjectName(name);
        b->setText(text);
        b->setToolTip(tip);
        b->setAutoRaise(true);
        b->setToolButtonStyle(Qt::ToolButtonTextOnly);
        row->addWidget(b);
        return b;
    };
    m_key = button(QStringLiteral("PuppetKey"), tr("Key Pins"),
        tr("Keyframe every pin here. From then on, moving a pin on another frame adds a "
           "keyframe there"));
    m_delete = button(QStringLiteral("PuppetDelete"), tr("Delete Pin"),
        tr("Remove the selected pin (Delete in the viewer)"));
    m_outline = button(QStringLiteral("PuppetOutlineButton"), tr("Update Outline"),
        tr("Take the mesh outline from the picture as it is on this frame"));
    row->addStretch(1);
    layout->addLayout(row);

    connect(m_angle, &QDoubleSpinBox::valueChanged, this,
        [this](double v) { setPinValue("Angle", v); });
    connect(m_stiffness, &QDoubleSpinBox::valueChanged, this,
        [this](double v) { setPinValue("Stiffness", v); });
    connect(m_key, &QToolButton::clicked, this, [this] {
        if (!m_session)
            return;
        const quint64 id = m_node;
        const int64_t frame = m_session->compFrame();
        m_session->edit(tr("Key Pins"), [id, frame](Composition& c) {
            CompNode* n = c.node(id);
            return n && !n->locked && render::compmath::keyPuppetPins(*n, frame);
        });
    });
    connect(m_delete, &QToolButton::clicked, this, [this] {
        if (!m_session)
            return;
        const quint64 id = m_node;
        const int pin = m_session->pointSelection();
        m_session->edit(tr("Delete Pin"), [id, pin](Composition& c) {
            CompNode* n = c.node(id);
            return n && !n->locked && render::compmath::removePuppetPin(*n, pin);
        });
        m_session->setPointSelection(-1);
    });
    connect(m_outline, &QToolButton::clicked, this, [this] {
        if (!m_session)
            return;
        const quint64 id = m_node;
        const QString outline = captureOutline(m_ctx.playback, m_ctx, *m_session, id);
        m_session->edit(tr("Update Outline"), [id, outline](Composition& c) {
            CompNode* n = c.node(id);
            if (!n || n->locked)
                return false;
            n->params.setStatic(nodekeys::PuppetOutline, outline);
            return true;
        });
    });
    if (session) {
        connect(session, &CompSession::compositionChanged, this, &PuppetPanel::updateState);
        connect(session, &CompSession::selectionChanged, this, &PuppetPanel::updateState);
        connect(session, &CompSession::pointSelectionChanged, this, &PuppetPanel::updateState);
    }
    updateState();
}

void PuppetPanel::setNode(quint64 nodeId)
{
    m_node = nodeId;
    updateState();
}

QString PuppetPanel::captureOutline(
    PlaybackEngine* engine, AppContext& ctx, const CompSession& session, quint64 nodeId)
{
    const CompNode* n = session.composition().node(nodeId);
    const QSize frame = session.frameSize();
    if (!engine || !n || !session.isStored() || frame.isEmpty())
        return {};
    const NodeLink link = n->inputs.value(nodeports::Input);
    if (!link.isConnected())
        return {};
    const double scale = std::min(1.0, 960.0 / frame.width());
    auto future = engine->renderCompositionNode(ctx.project->timeline()->snapshot(),
        session.clipId(), link.nodeId, session.compFrame(), frame * scale, OutputImage,
        session.transition());
    const RenderedFramePtr picture = future.get();
    if (!picture || !picture->ok)
        return {};
    return puppet::encodeOutline(puppet::outlineFromAlpha(picture->image));
}

void PuppetPanel::updateState()
{
    const CompNode* n = m_session ? m_session->composition().node(m_node) : nullptr;
    const bool editable = n && n->type == nodetypes::Puppet && !n->locked;
    const int pin = m_session ? m_session->pointSelection() : -1;
    const bool selected = editable && pin >= 0 && pin < nodekeys::kPuppetPins
        && n->params.staticValue(nodekeys::puppetPin(pin, "On"), false).toBool();
    m_status->setText(selected ? tr("Pin %1").arg(pin + 1)
                               : tr("Click on the picture in the viewer to put a pin."));
    m_angle->setEnabled(selected);
    m_stiffness->setEnabled(selected);
    m_delete->setEnabled(selected);
    m_key->setEnabled(editable);
    m_outline->setEnabled(editable && m_ctx.playback);
    const QSignalBlocker a(m_angle), s(m_stiffness);
    const int64_t frame = m_session ? m_session->compFrame() : 0;
    m_angle->setValue(
        selected ? n->params.value(nodekeys::puppetPin(pin, "Angle"), frame, 0) : 0);
    m_stiffness->setValue(
        selected ? n->params.value(nodekeys::puppetPin(pin, "Stiffness"), frame, 0) : 0);
}

void PuppetPanel::setPinValue(const char* field, double value)
{
    if (!m_session)
        return;
    const quint64 id = m_node;
    const int pin = m_session->pointSelection();
    if (pin < 0)
        return;
    const int64_t frame = m_session->compFrame();
    const QString key = nodekeys::puppetPin(pin, field);
    m_session->edit(tr("Change Pin"), [id, key, frame, value](Composition& c) {
        CompNode* n = c.node(id);
        if (!n || n->locked)
            return false;
        n->params.animated(key, value).setValue(frame, value);
        return true;
    });
}

} // namespace kk
