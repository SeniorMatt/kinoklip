// SPDX-License-Identifier: GPL-3.0-or-later
// PresetsPage — see PresetsPage.h.
#include "ui/dialogs/PresetsPage.h"

#include "core/EffectRegistry.h"
#include "ui/inspector/ParamEditHost.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/inspector/ParamRows.h"

#include <algorithm>

#include <QColorDialog>
#include <QCoreApplication>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>

namespace kk {

namespace ip = inspectorpresets;

namespace {

constexpr int kIdRole = Qt::UserRole;
constexpr quint64 kStandInId = 1;

/// The synthetic Duration row of a transition (the Inspector builds the same one).
ParamDescriptor durationDescriptor()
{
    ParamDescriptor d;
    d.key = paramaccess::kTransitionDuration;
    d.label = QCoreApplication::translate("kk::PresetsPage", "Duration");
    d.type = ParamType::Int;
    d.min = 1;
    d.max = 100000;
    d.def = 25;
    d.step = 1;
    d.unit = QCoreApplication::translate("kk::PresetsPage", "fr");
    d.animatable = false;
    return d;
}

} // namespace

/// The rows' view of the preset: a stand-in clip holding the values. Every edit changes the
/// stand-in, which is read back into the preset and stored.
class PresetsPage::Host final : public ParamEditHost
{
public:
    explicit Host(PresetsPage& page)
        : m_page(page)
    { }

    void setPreset(const ip::Preset& preset)
    {
        m_preset = preset;
        m_clip = ip::standIn(preset);
    }
    [[nodiscard]] const ip::Preset& preset() const { return m_preset; }
    [[nodiscard]] const ClipData& standIn() const { return m_clip; }
    void setFrame(int frame) { m_frame = frame; }
    [[nodiscard]] int frame() const { return m_frame; }

    [[nodiscard]] const ClipData* clip(quint64 clipId) const override
    {
        return clipId == kStandInId ? &m_clip : nullptr;
    }
    [[nodiscard]] int64_t localFrame(quint64) const override { return m_frame; }
    void beginParamEdit(const QString&) override { ++m_depth; }
    void endParamEdit() override
    {
        if (m_depth > 0 && --m_depth == 0)
            commit();
    }
    void modifyClip(quint64 clipId, const std::function<void(ClipData&)>& mutate) override
    {
        if (clipId != kStandInId)
            return;
        mutate(m_clip);
        // Live while dragging: the other rows follow, the preset is stored on release.
        m_page.refreshRows();
    }
    void editClip(const QString& label, quint64 clipId,
        const std::function<void(ClipData&)>& mutate) override
    {
        beginParamEdit(label);
        modifyClip(clipId, mutate);
        endParamEdit();
    }
    void seekLocalFrame(quint64, int64_t localFrame) override
    {
        m_page.setFrame(int(localFrame));
    }
    void setActiveParam(const ParamRef&, const ParamDescriptor&) override { }
    [[nodiscard]] QColor pickColor(const QColor& initial, const QString& title) override
    {
        return QColorDialog::getColor(initial, &m_page, title);
    }
    [[nodiscard]] QString pickFile(
        const QString& current, const QString& title, const QString& filter) override
    {
        return QFileDialog::getOpenFileName(&m_page, title, current, filter);
    }

private:
    void commit()
    {
        ip::readBack(m_preset, m_clip);
        m_page.m_building = true; // the store's change signal must not rebuild the rows now
        ip::Store::instance().update(m_preset);
        m_page.m_building = false;
        m_page.onEdited();
    }

    PresetsPage& m_page;
    ip::Preset m_preset;
    ClipData m_clip;
    int m_frame = 0;
    int m_depth = 0;
};

PresetsPage::PresetsPage(QWidget* parent)
    : SettingsPage(parent)
    , m_host(std::make_unique<Host>(*this))
{
    setObjectName(QStringLiteral("PresetsPage"));
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* intro = new QLabel(tr("Presets save the values and keyframes of one Inspector "
                                "setting, a category, a tab or a whole clip. Change a preset "
                                "here and its clips can follow."),
        this);
    intro->setWordWrap(true);
    intro->setEnabled(false);
    outer->addWidget(intro);

    auto* body = new QHBoxLayout;
    outer->addLayout(body, 1);

    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("PresetList"));
    m_list->setFixedWidth(220);
    body->addWidget(m_list);

    auto* right = new QVBoxLayout;
    body->addLayout(right, 1);
    auto* top = new QHBoxLayout;
    m_name = new QLineEdit(this);
    m_name->setObjectName(QStringLiteral("PresetName"));
    m_name->setPlaceholderText(tr("Preset name"));
    top->addWidget(m_name, 1);
    top->addWidget(new QLabel(tr("Frame"), this));
    m_frame = new QSpinBox(this);
    m_frame->setObjectName(QStringLiteral("PresetFrame"));
    m_frame->setRange(0, 999999);
    m_frame->setToolTip(tr("Keyframed values show and change at this frame, counted from the "
                           "start of the clip"));
    top->addWidget(m_frame);
    right->addLayout(top);
    m_info = new QLabel(this);
    m_info->setObjectName(QStringLiteral("PresetInfo"));
    m_info->setEnabled(false);
    m_info->setWordWrap(true);
    right->addWidget(m_info);

    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName(QStringLiteral("PresetRows"));
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setMinimumHeight(260);
    right->addWidget(m_scroll, 1);

    auto* buttons = new QHBoxLayout;
    m_update = new QPushButton(tr("Update Clips…"), this);
    m_update->setObjectName(QStringLiteral("UpdatePresetClips"));
    m_update->setToolTip(tr("Apply this preset again to every clip that uses it"));
    m_delete = new QPushButton(tr("Delete Preset"), this);
    m_delete->setObjectName(QStringLiteral("DeletePreset"));
    m_delete->setToolTip(tr("Removes the preset. Clips that used it keep their values."));
    buttons->addStretch(1);
    buttons->addWidget(m_update);
    buttons->addWidget(m_delete);
    right->addLayout(buttons);

    connect(m_list, &QListWidget::currentItemChanged, this, [this] {
        // Leaving a preset that was edited: offer the update first (the host still has it).
        if (m_dirty && !m_building)
            offerClipUpdate();
        showPreset();
    });
    connect(m_name, &QLineEdit::editingFinished, this, [this] {
        const QString id = currentId();
        if (id.isEmpty() || m_building)
            return;
        const ip::Preset* p = ip::Store::instance().find(id);
        if (p && p->name != m_name->text().trimmed() && !m_name->text().trimmed().isEmpty()) {
            ip::Store::instance().rename(id, m_name->text()); // the list follows its signal
        }
    });
    connect(m_frame, &QSpinBox::valueChanged, this, [this](int frame) {
        m_host->setFrame(frame);
        refreshRows();
    });
    connect(m_delete, &QPushButton::clicked, this, [this] { deleteSelected(); });
    connect(m_update, &QPushButton::clicked, this, [this] { updateClipsNow(); });
    connect(&ip::Store::instance(), &ip::Store::changed, this, [this] {
        if (!m_building)
            reloadList(m_shownId);
    });
    reloadList();
}

PresetsPage::~PresetsPage() = default;

QString PresetsPage::currentId() const
{
    const QListWidgetItem* item = m_list->currentItem();
    return item ? item->data(kIdRole).toString() : QString();
}

bool PresetsPage::select(const QString& id)
{
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->data(kIdRole).toString() == id) {
            m_list->setCurrentRow(i);
            return true;
        }
    }
    return false;
}

void PresetsPage::setFrame(int frame)
{
    if (m_frame->value() != frame)
        m_frame->setValue(frame); // the spin box calls back into refreshRows()
}

bool PresetsPage::ask(const QString& text)
{
    if (m_prompt)
        return m_prompt(text);
    return QMessageBox::question(this, tr("Presets"), text, QMessageBox::Yes | QMessageBox::No,
               QMessageBox::Yes)
        == QMessageBox::Yes;
}

void PresetsPage::reloadList(const QString& keepId)
{
    const bool was = m_building;
    m_building = true;
    const QString wanted = keepId.isEmpty() ? currentId() : keepId;
    m_list->clear();
    QVector<ip::Preset> all = ip::Store::instance().presets();
    std::sort(all.begin(), all.end(), [](const ip::Preset& a, const ip::Preset& b) {
        if (a.level != b.level)
            return int(a.level) > int(b.level); // clip, tab, category, setting
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    for (const ip::Preset& p : all) {
        auto* item = new QListWidgetItem(
            QStringLiteral("%1  (%2)").arg(p.name, ip::levelName(p.level)), m_list);
        item->setData(kIdRole, p.id);
    }
    m_building = was;
    if (!wanted.isEmpty() && select(wanted))
        return;
    if (m_list->count() > 0)
        m_list->setCurrentRow(0);
    else
        showPreset();
}

void PresetsPage::updateInfo()
{
    const ip::Preset* p = ip::Store::instance().find(m_shownId);
    if (!p) {
        m_info->setText(tr("No presets yet. Use the preset button next to a setting, a section, "
                           "a tab or the clip name in the Inspector to save one."));
        m_update->setEnabled(false);
        m_delete->setEnabled(false);
        return;
    }
    const int clips = ip::clipHooks().count ? ip::clipHooks().count(p->id) : 0;
    m_info->setText(tr("%1 preset. Used by %n clip(s) of this project.", nullptr, clips)
                        .arg(ip::levelName(p->level)));
    m_update->setEnabled(clips > 0);
    m_delete->setEnabled(true);
}

void PresetsPage::showPreset()
{
    m_building = true;
    // Rows of the previous preset go away.
    m_groups.clear();
    if (QWidget* old = m_scroll->takeWidget())
        old->deleteLater();
    m_rows = nullptr;
    m_shownId = currentId();
    const ip::Preset* p = ip::Store::instance().find(m_shownId);
    m_name->setEnabled(p != nullptr);
    m_name->setText(p ? p->name : QString());
    m_dirty = false;
    updateInfo();
    if (!p) {
        m_building = false;
        return;
    }
    m_host->setPreset(*p);
    m_rows = new QWidget;
    m_rows->setObjectName(QStringLiteral("PresetRowsPage"));
    auto* layout = new QVBoxLayout(m_rows);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(1);
    const EffectRegistry& registry = EffectRegistry::instance();
    for (const ip::Section& s : ip::sections(*p)) {
        auto* group = new ParamGroupBox(s.title);
        group->setObjectName(QStringLiteral("PresetGroup"));
        const EffectDescriptor* d = registry.find(s.descriptorId);
        if (s.transitionDuration || s.keys.contains(paramaccess::kTransitionDuration)) {
            const ParamDescriptor dur = durationDescriptor();
            group->addParam(ParamRef {kStandInId, s.scope, s.effectId, dur.key}, dur, *m_host);
        }
        if (!d) {
            group->addWidgetRow({}, new QLabel(tr("Not available in this installation."), group));
        } else {
            for (const ParamDescriptor& pd : d->params) {
                if (pd.hidden || pd.key == paramaccess::kTransitionDuration)
                    continue;
                if (!s.keys.isEmpty() && !s.keys.contains(pd.key))
                    continue;
                group->addParam(ParamRef {kStandInId, s.scope, s.effectId, pd.key}, pd, *m_host);
            }
        }
        layout->addWidget(group);
        m_groups.append(group);
    }
    layout->addStretch(1);
    m_scroll->setWidget(m_rows);
    m_building = false;
    refreshRows();
}

void PresetsPage::refreshRows()
{
    const ClipData& clip = m_host->standIn();
    for (ParamGroupBox* group : std::as_const(m_groups))
        group->refresh(clip, m_host->frame(), true);
}

void PresetsPage::onEdited()
{
    m_dirty = true;
    updateInfo();
}

int PresetsPage::updateClipsNow()
{
    const ip::Preset* p = ip::Store::instance().find(m_shownId);
    if (!p || !ip::clipHooks().update)
        return 0;
    const int n = ip::clipHooks().update(*p);
    m_dirty = false;
    updateInfo();
    return n;
}

int PresetsPage::offerClipUpdate()
{
    if (!m_dirty)
        return 0;
    const ip::Preset* p = ip::Store::instance().find(m_shownId);
    m_dirty = false;
    if (!p || !ip::clipHooks().count || !ip::clipHooks().update)
        return 0;
    const int clips = ip::clipHooks().count(p->id);
    if (clips == 0)
        return 0;
    if (!ask(tr("Update the %n clip(s) that use the preset “%1”?", nullptr, clips).arg(p->name)))
        return 0;
    return ip::clipHooks().update(*p);
}

bool PresetsPage::deleteSelected()
{
    const QString id = currentId();
    const ip::Preset* p = ip::Store::instance().find(id);
    if (!p)
        return false;
    if (!ask(tr("Delete the preset “%1”? Clips that used it keep their values.").arg(p->name)))
        return false;
    m_dirty = false;
    return ip::Store::instance().remove(id);
}

void PresetsPage::apply()
{
    offerClipUpdate();
}

void registerPresetsPage(SettingsPageRegistry& pages)
{
    SettingsPageInfo page {QStringLiteral("presets"), QCoreApplication::translate("kk::PresetsPage", "Presets"),
        QStringLiteral("bookmarks"), 160,
        [](QWidget* parent) { return new PresetsPage(parent); }, QStringLiteral("user"), QString()};
    page.searchable = false; // its controls edit presets, they are not preferences
    pages.add(std::move(page));
}

} // namespace kk
