// SPDX-License-Identifier: GPL-3.0-or-later
// MixerPanel strip management.
#include "ui/audio/MixerPanel.h"

#include "core/Project.h"
#include "core/Timeline.h"
#include "ui/audio/MixerController.h"
#include "ui/audio/MixerStrip.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelInfo.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/UiFonts.h"

#include <QFrame>
#include <QPainter>
#include <QPointer>
#include <QScrollBar>
#include <QHBoxLayout>
#include <QScrollArea>

namespace kk {

namespace {

constexpr int kLabelColumnWidth = 70; ///< Resolve 21: row names left of the first strip

/// The row names ("Dynamics", "EQ", "Pan" ...) at the left of the strips, right aligned and
/// level with the rows of the first strip.
class StripLabelColumn final : public QWidget
{
public:
    explicit StripLabelColumn(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setFixedWidth(kLabelColumnWidth);
    }
    void setStrip(const MixerStrip* strip)
    {
        m_strip = strip;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const SchemeColors& sc = schemeColors();
        QPainter p(this);
        p.fillRect(rect(), sc.window);
        p.fillRect(QRect(width() - 1, 0, 1, height()), mixColors(sc.shadow, Qt::black, 0.5));
        if (!m_strip)
            return;
        p.setFont(uifonts::font(uifonts::Role::Tiny));
        p.setPen(sc.textDim);
        for (const auto& [name, row] : m_strip->rowWidgets()) {
            if (!row || !row->isVisible())
                continue;
            const QRect r(0, mapFromGlobal(row->mapToGlobal(QPoint(0, 0))).y(), width() - 8, row->height());
            // Names sit at the top of tall rows (Dynamics, Pan), centred in the short ones.
            const int flags = Qt::AlignRight | (r.height() > 40 ? Qt::AlignTop : Qt::AlignVCenter);
            p.drawText(r.adjusted(0, r.height() > 40 ? 6 : 0, 0, 0), flags, name);
        }
    }

private:
    QPointer<const MixerStrip> m_strip;
};

} // namespace

MixerPanel::MixerPanel(
    AppContext& ctx, MixerController* controller, MeterModel* meters, QWidget* parent)
    : PanelFrame(tr("Mixer"), parent)
    , m_ctx(ctx)
    , m_controller(controller)
    , m_meters(meters)
{
    setProperty("kkVimContext", QStringLiteral("mixer")); // Vim mode (spec 83)
    setFocusPolicy(Qt::StrongFocus);
    PanelSplitter::setUsableWidth(this, 160); // a track strip and the bus
    setPanelInfo(this, tr("Mixer"),
        tr("A strip for each audio track and each bus, with its level and meter."));
    setPanelKey(QStringLiteral("mixer")); // in-app help: panel:mixer
    setObjectName(QStringLiteral("MixerPanel"));
    if (ctx.actions && ctx.actions->contains(QStringLiteral("audio.add_bus")))
        addTitleBarAction(ctx.actions->action(QStringLiteral("audio.add_bus")));
    m_scroll = new QScrollArea;
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_row = new QWidget;
    m_rowLayout = new QHBoxLayout(m_row);
    m_rowLayout->setContentsMargins(0, 0, 0, 0);
    m_rowLayout->setSpacing(style::resolveLook() ? 0 : 1);
    m_rowLayout->addStretch(1);
    m_scroll->setWidget(m_row);
    if (style::resolveLook()) {
        // Resolve 21: the row names in their own column at the left, the strips scroll beside it.
        auto* body = new QWidget;
        auto* bodyLayout = new QHBoxLayout(body);
        bodyLayout->setContentsMargins(0, 0, 0, 0);
        bodyLayout->setSpacing(0);
        m_labels = new StripLabelColumn;
        m_labels->setObjectName(QStringLiteral("MixerLabels"));
        bodyLayout->addWidget(m_labels);
        bodyLayout->addWidget(m_scroll, 1);
        connect(m_scroll->verticalScrollBar(), &QScrollBar::valueChanged, m_labels,
            qOverload<>(&QWidget::update));
        setContentWidget(body);
        setTitleHeightOverride(24);
    } else {
        setContentWidget(m_scroll);
    }

    connect(m_controller, &MixerController::mixChanged, this, &MixerPanel::sync);
    connect(
        m_ctx.project->timeline(), &Timeline::playheadChanged, this, &MixerPanel::refreshValues);
    sync();
}

MixerStrip* MixerPanel::strip(const MixTarget& target) const
{
    for (MixerStrip* s : m_strips) {
        if (s->target() == target)
            return s;
    }
    return nullptr;
}

void MixerPanel::selectTarget(const MixTarget& target)
{
    if (m_selected && *m_selected == target)
        return;
    m_selected = target;
    for (MixerStrip* s : std::as_const(m_strips))
        s->setSelected(s->target() == target);
    emit stripSelected(target);
}

void MixerPanel::setSpill(int vcaId)
{
    if (m_spill == vcaId)
        return;
    m_spill = vcaId;
    sync();
}

void MixerPanel::sync()
{
    const TimelineData& d = m_controller->data();
    QVector<MixTarget> targets;
    if (m_spill != 0 && !mixerops::vca(d, m_spill))
        m_spill = 0;
    for (const TrackData& t : d.audioTracks) {
        if (m_spill == 0 || t.mix.vca == m_spill)
            targets.append(MixTarget::track(t.id));
    }
    for (const VcaData& v : d.mixer.vcas) {
        if (m_spill == 0 || v.id == m_spill)
            targets.append(MixTarget::vca(v.id));
    }
    for (const BusData& b : d.mixer.buses)
        targets.append(MixTarget::bus(b.id));
    if (targets != m_targets) {
        // Rebuild (rare: tracks / buses added, removed or reordered).
        for (MixerStrip* s : std::as_const(m_strips))
            s->deleteLater();
        m_strips.clear();
        while (QLayoutItem* item = m_rowLayout->takeAt(0)) {
            if (QWidget* w = item->widget(); w && !qobject_cast<MixerStrip*>(w))
                w->deleteLater(); // separators
            delete item;
        }
        bool busesStarted = false;
        for (const MixTarget& t : targets) {
            if (!style::resolveLook() && t.isBus() && !busesStarted) {
                busesStarted = true;
                auto* line = new QFrame;
                line->setFrameShape(QFrame::VLine);
                line->setFrameShadow(QFrame::Sunken);
                m_rowLayout->addWidget(line);
            }
            auto* strip = new MixerStrip(m_controller, m_meters, t);
            strip->setSelected(m_selected && *m_selected == t);
            connect(strip, &MixerStrip::selectRequested, this, &MixerPanel::selectTarget);
            connect(strip, &MixerStrip::effectOpenRequested, this, &MixerPanel::effectOpenRequested);
            if (m_labels)
                connect(strip, &MixerStrip::rowsChanged, m_labels, qOverload<>(&QWidget::update));
            // Queued: the strips are rebuilt, the clicked one among them.
            connect(strip, &MixerStrip::spillRequested, this,
                [this](int vcaId, bool on) { setSpill(on ? vcaId : 0); }, Qt::QueuedConnection);
            m_rowLayout->addWidget(strip);
            m_strips.append(strip);
        }
        if (m_labels)
            static_cast<StripLabelColumn*>(m_labels)->setStrip(m_strips.isEmpty() ? nullptr : m_strips.first());
        m_rowLayout->addStretch(1);
        m_targets = targets;
        if (m_selected && !targets.contains(*m_selected))
            m_selected.reset();
    }
    refreshValues();
}

void MixerPanel::refreshValues()
{
    const int64_t frame = m_ctx.project->timeline()->playhead();
    for (MixerStrip* s : std::as_const(m_strips)) {
        s->setSpilled(s->target().isVca() && int(s->target().id) == m_spill);
        s->refresh(frame);
    }
}

} // namespace kk
