// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/color/ColorEffectsPanel.h"

#include "core/EffectRegistry.h"
#include "ui/color/ColorSession.h"
#include "ui/common/DragMime.h"
#include "ui/common/Metrics.h"
#include "ui/inspector/InspectorGlyphs.h"
#include "ui/inspector/ParamAccess.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/inspector/ParamRows.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

namespace {

constexpr quint64 kProxyClipId = 1;
constexpr int kEffectRole = Qt::UserRole;

/// The library tree: dragging an effect gives the Effects Library's own MIME type, so a node of
/// the node editor takes it as a drop.
class EffectTree final : public QTreeWidget
{
public:
    using QTreeWidget::QTreeWidget;

protected:
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override
    {
        if (items.isEmpty() || items.first()->data(0, kEffectRole).toString().isEmpty())
            return nullptr;
        auto* data = new QMimeData;
        data->setData(QLatin1String(mime::Effect), items.first()->data(0, kEffectRole).toString().toUtf8());
        return data;
    }
};

} // namespace

ColorEffectsPanel::ColorEffectsPanel(ColorSession* session, QWidget* parent)
    : QWidget(parent)
    , m_session(session)
{
    setObjectName(QStringLiteral("ColorEffectsPanel"));
    m_proxy.id = kProxyClipId;
    m_proxy.kind = ClipKind::Generator;
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS);
    layout->setSpacing(metrics::kSpaceS);

    m_search = new QLineEdit;
    m_search->setObjectName(QStringLiteral("ColorEffectsSearch"));
    m_search->setPlaceholderText(tr("Search effects"));
    m_search->setClearButtonEnabled(true);
    layout->addWidget(m_search);

    m_library = new EffectTree;
    m_library->setObjectName(QStringLiteral("ColorEffectsLibrary"));
    m_library->setHeaderHidden(true);
    m_library->setDragEnabled(true);
    m_library->setDragDropMode(QAbstractItemView::DragOnly);
    m_library->setMinimumHeight(110);
    m_library->setToolTip(tr("Video effects and OpenFX plugins. Double-click one, or drag it onto "
                             "a node, to put it on that node; the node's windows and qualifier "
                             "limit it."));
    layout->addWidget(m_library, 1);

    m_add = new QPushButton(tr("Add to Node"));
    m_add->setObjectName(QStringLiteral("ColorEffectsAdd"));
    m_add->setToolTip(tr("Put the selected effect on the selected node"));
    layout->addWidget(m_add);

    m_heading = new QLabel;
    m_heading->setObjectName(QStringLiteral("ColorEffectsHeading"));
    layout->addWidget(m_heading);

    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* holder = new QWidget;
    m_list = new QVBoxLayout(holder);
    m_list->setContentsMargins(0, 0, 0, 0);
    m_list->setSpacing(0);
    m_list->addStretch(1);
    scroll->setWidget(holder);
    layout->addWidget(scroll, 2);

    connect(m_search, &QLineEdit::textChanged, this, [this](const QString& t) { fillLibrary(t); });
    connect(m_search, &QLineEdit::returnPressed, this, [this] { addSelected(); });
    connect(m_library, &QTreeWidget::itemDoubleClicked, this, [this] { addSelected(); });
    connect(m_add, &QPushButton::clicked, this, [this] { addSelected(); });
    if (m_session) {
        connect(m_session, &ColorSession::gradeChanged, this, &ColorEffectsPanel::sync);
        connect(m_session, &ColorSession::selectedNodeChanged, this, &ColorEffectsPanel::sync);
        connect(m_session, &ColorSession::clipChanged, this, &ColorEffectsPanel::sync);
    }
    fillLibrary({});
    sync();
}

void ColorEffectsPanel::fillLibrary(const QString& filter)
{
    const EffectRegistry& registry = EffectRegistry::instance();
    const QStringList words = filter.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    m_library->clear();
    const QVector<const EffectDescriptor*> effects = ColorSession::nodeEffects();
    QHash<QString, QTreeWidgetItem*> folders;
    for (const QString& group : registry.groups(EffectCategory::VideoEffect)) {
        auto* folder = new QTreeWidgetItem(m_library, {EffectRegistry::groupName(group)});
        folder->setFlags(Qt::ItemIsEnabled);
        folders.insert(group, folder);
    }
    for (const EffectDescriptor* d : effects) {
        const QString text = (d->name + QLatin1Char(' ') + EffectRegistry::groupName(d->group)
            + QLatin1Char(' ') + d->description).toLower();
        bool hit = true;
        for (const QString& w : words)
            hit = hit && text.contains(w);
        if (!hit)
            continue;
        QTreeWidgetItem* parent = folders.value(d->group, nullptr);
        auto* item = parent ? new QTreeWidgetItem(parent, {d->name})
                            : new QTreeWidgetItem(m_library, {d->name});
        item->setData(0, kEffectRole, d->id);
        item->setToolTip(0, d->description);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
    }
    // Folders without a match give way; a search opens the ones that remain.
    for (int i = m_library->topLevelItemCount(); i-- > 0;) {
        QTreeWidgetItem* folder = m_library->topLevelItem(i);
        if (folder->childCount() == 0 && folder->data(0, kEffectRole).toString().isEmpty())
            delete folder;
        else if (!words.isEmpty())
            folder->setExpanded(true);
    }
}

quint64 ColorEffectsPanel::addSelected()
{
    QTreeWidgetItem* item = m_library->currentItem();
    if (!item || item->data(0, kEffectRole).toString().isEmpty()) {
        // Nothing picked: the first match of the search.
        item = nullptr;
        for (QTreeWidgetItemIterator it(m_library); *it && !item; ++it) {
            if (!(*it)->data(0, kEffectRole).toString().isEmpty())
                item = *it;
        }
    }
    if (!item || !m_session)
        return 0;
    return m_session->addEffect(0, item->data(0, kEffectRole).toString());
}

void ColorEffectsPanel::sync()
{
    const GradeNode* n = m_session ? m_session->currentNode() : nullptr;
    const quint64 node = n ? n->id : 0;
    const QVector<EffectInstance> now = n ? n->effects : QVector<EffectInstance> {};
    QVector<std::pair<quint64, QString>> shape;
    for (const EffectInstance& e : now)
        shape.append({e.id, e.type});
    const bool same = node == m_node && shape == m_shape;
    m_shape = shape;
    m_node = node;
    m_proxy.effects = now;
    m_proxy.duration = 1000000;
    m_add->setEnabled(m_session && m_session->hasGrade());
    if (same)
        refreshRows();
    else
        rebuild();
}

void ColorEffectsPanel::rebuild()
{
    for (ParamGroupBox* box : std::as_const(m_sections))
        delete box;
    m_sections.clear();
    const GradeNode* n = m_session ? m_session->currentNode() : nullptr;
    if (!n) {
        m_heading->setText(tr("Select a node to give it effects."));
        return;
    }
    m_heading->setText(m_proxy.effects.isEmpty()
            ? tr("No effects on this node.")
            : tr("Effects on node %1").arg(n->label.isEmpty() ? QString::number(n->id) : n->label));
    const EffectRegistry& registry = EffectRegistry::instance();
    for (qsizetype i = 0; i < m_proxy.effects.size(); ++i) {
        const EffectInstance& fx = m_proxy.effects[i];
        const EffectDescriptor* desc = registry.find(fx.type);
        auto* box = new ParamGroupBox(desc ? desc->name : fx.type);
        box->setObjectName(QStringLiteral("ColorNodeEffect"));
        QCheckBox* enable = box->addEnableToggle();
        const quint64 id = fx.id;
        connect(enable, &QCheckBox::clicked, this, [this, id](bool on) {
            editClip(on ? tr("Enable Effect") : tr("Disable Effect"), kProxyClipId,
                [id, on](ClipData& c) {
                    for (EffectInstance& e : c.effects)
                        if (e.id == id)
                            e.enabled = on;
                });
        });
        box->setHeaderRefresh([enable, id](const ClipData& c) {
            for (const EffectInstance& e : c.effects)
                if (e.id == id && enable->isChecked() != e.enabled)
                    enable->setChecked(e.enabled);
        });
        QToolButton* up = box->addHeaderButton(InspectorGlyph::MoveUp, tr("Move up"));
        QToolButton* down = box->addHeaderButton(InspectorGlyph::MoveDown, tr("Move down"));
        QToolButton* reset = box->addHeaderButton(InspectorGlyph::Reset, tr("Reset effect"));
        QToolButton* remove = box->addHeaderButton(InspectorGlyph::Remove, tr("Remove effect"));
        up->setEnabled(i > 0);
        down->setEnabled(i + 1 < m_proxy.effects.size());
        auto move = [this, id](int by) {
            editClip(tr("Move Effect"), kProxyClipId, [id, by](ClipData& c) {
                for (qsizetype k = 0; k < c.effects.size(); ++k) {
                    const qsizetype to = k + by;
                    if (c.effects[k].id == id && to >= 0 && to < c.effects.size()) {
                        c.effects.swapItemsAt(k, to);
                        return;
                    }
                }
            });
        };
        connect(up, &QToolButton::clicked, this, [move] { move(-1); });
        connect(down, &QToolButton::clicked, this, [move] { move(+1); });
        connect(reset, &QToolButton::clicked, this, [this, box] {
            QVector<std::pair<ParamRef, ParamDescriptor>> params;
            for (const ParamRow* row : box->rows())
                params.append({row->ref(), row->descriptor()});
            editClip(tr("Reset Effect"), kProxyClipId, [params](ClipData& c) {
                for (const auto& [ref, p] : params)
                    paramaccess::reset(c, ref, p);
            });
        });
        connect(remove, &QToolButton::clicked, this, [this, id] {
            editClip(tr("Remove Effect"), kProxyClipId, [id](ClipData& c) {
                for (qsizetype k = 0; k < c.effects.size(); ++k)
                    if (c.effects[k].id == id) {
                        c.effects.removeAt(k);
                        return;
                    }
            });
        });
        if (desc) {
            for (const ParamDescriptor& p : desc->params)
                box->addParam(ParamRef {kProxyClipId, ParamScope::Effect, fx.id, p.key}, p, *this);
        }
        m_list->insertWidget(m_list->count() - 1, box);
        m_sections.append(box);
    }
    refreshRows();
}

void ColorEffectsPanel::refreshRows()
{
    const int64_t frame = m_session ? m_session->gradeFrame() : 0;
    for (ParamGroupBox* box : std::as_const(m_sections))
        box->refresh(m_proxy, frame, true);
}

// ---- ParamEditHost ----

const ClipData* ColorEffectsPanel::clip(quint64 clipId) const
{
    return clipId == kProxyClipId && !m_proxy.effects.isEmpty() ? &m_proxy : nullptr;
}

int64_t ColorEffectsPanel::localFrame(quint64) const
{
    return m_session ? m_session->gradeFrame() : 0;
}

void ColorEffectsPanel::beginParamEdit(const QString& label)
{
    ++m_openEdits;
    if (m_session)
        m_session->beginGesture(label);
}

void ColorEffectsPanel::endParamEdit()
{
    if (m_openEdits <= 0)
        return;
    --m_openEdits;
    if (m_session)
        m_session->endGesture();
}

void ColorEffectsPanel::modifyClip(quint64 clipId, const std::function<void(ClipData&)>& mutate)
{
    if (clipId != kProxyClipId || !m_session || !m_node)
        return;
    mutate(m_proxy);
    m_session->setEffects(m_node, m_proxy.effects, tr("Edit Effect"));
}

void ColorEffectsPanel::editClip(
    const QString& label, quint64 clipId, const std::function<void(ClipData&)>& mutate)
{
    beginParamEdit(label);
    modifyClip(clipId, mutate);
    endParamEdit();
}

QColor ColorEffectsPanel::pickColor(const QColor& initial, const QString& title)
{
    return QColorDialog::getColor(initial, this, title);
}

} // namespace kk
