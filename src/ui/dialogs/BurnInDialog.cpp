// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/BurnInDialog.h"

#include "core/EditOps.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "platform/FileDialogs.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

namespace kk {

BurnInDialog::BurnInDialog(Project& project, SelectionModel* selection, QWidget* parent)
    : QDialog(parent)
    , m_project(project)
    , m_selection(selection)
{
    setObjectName(QStringLiteral("BurnInDialog"));
    setWindowTitle(tr("Data Burn-In"));
    auto* layout = new QVBoxLayout(this);
    auto* top = new QFormLayout;
    m_scope = new QComboBox(this);
    m_scope->setObjectName(QStringLiteral("burnInScope"));
    m_scope->addItems({tr("Project"), tr("Selected clip")});
    top->addRow(tr("Settings for"), m_scope);
    m_own = new QCheckBox(tr("This clip has its own settings"), this);
    m_own->setObjectName(QStringLiteral("burnInOwn"));
    top->addRow(m_own);
    layout->addLayout(top);

    m_body = new QWidget(this);
    auto* body = new QVBoxLayout(m_body);
    body->setContentsMargins(0, 0, 0, 0);
    const std::array<QString, kBurnInItems> names {tr("Record timecode"), tr("Source timecode"),
        tr("Frame number"), tr("Clip name"), tr("File name"), tr("Date"), tr("Custom text"),
        tr("Logo")};
    const QStringList places {tr("Top left"), tr("Top"), tr("Top right"), tr("Left"), tr("Center"),
        tr("Right"), tr("Bottom left"), tr("Bottom"), tr("Bottom right")};
    auto* grid = new QGridLayout;
    for (int i = 0; i < kBurnInItems; ++i) {
        m_on[size_t(i)] = new QCheckBox(names[size_t(i)], m_body);
        m_on[size_t(i)]->setObjectName(QStringLiteral("burnInOn%1").arg(i));
        m_place[size_t(i)] = new QComboBox(m_body);
        m_place[size_t(i)]->setObjectName(QStringLiteral("burnInPlace%1").arg(i));
        m_place[size_t(i)]->addItems(places);
        m_place[size_t(i)]->setAccessibleName(names[size_t(i)]);
        grid->addWidget(m_on[size_t(i)], i, 0);
        grid->addWidget(m_place[size_t(i)], i, 1);
        connect(m_on[size_t(i)], &QCheckBox::toggled, this, &BurnInDialog::apply);
        connect(m_place[size_t(i)], &QComboBox::currentIndexChanged, this, &BurnInDialog::apply);
    }
    body->addLayout(grid);

    auto* form = new QFormLayout;
    m_text = new QLineEdit(m_body);
    m_text->setObjectName(QStringLiteral("burnInText"));
    form->addRow(tr("Text"), m_text);
    auto* logoRow = new QHBoxLayout;
    m_logo = new QLineEdit(m_body);
    m_logo->setObjectName(QStringLiteral("burnInLogo"));
    logoRow->addWidget(m_logo, 1);
    auto* browse = new QPushButton(tr("Browse…"), m_body);
    browse->setAutoDefault(false);
    logoRow->addWidget(browse);
    form->addRow(tr("Logo file"), logoRow);
    const auto spin = [&](const QString& label, const char* name, double from, double to,
                          double step) {
        auto* box = new QDoubleSpinBox(m_body);
        box->setObjectName(QLatin1String(name));
        box->setRange(from, to);
        box->setSingleStep(step);
        box->setKeyboardTracking(false); // one undo step per value
        form->addRow(label, box);
        connect(box, &QDoubleSpinBox::valueChanged, this, &BurnInDialog::apply);
        return box;
    };
    m_size = spin(tr("Text size (% of height)"), "burnInSize", 1, 20, 0.5);
    m_logoSize = spin(tr("Logo width (%)"), "burnInLogoSize", 1, 100, 1);
    m_opacity = spin(tr("Opacity (%)"), "burnInOpacity", 0, 100, 10);
    m_background = spin(tr("Background (%)"), "burnInBackground", 0, 100, 10);
    m_stills = new QCheckBox(tr("Also in grabbed stills"), m_body);
    m_stills->setObjectName(QStringLiteral("burnInStills"));
    form->addRow(m_stills);
    body->addLayout(form);
    // Scrolls in a small window.
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(m_body);
    scroll->setMinimumWidth(m_body->sizeHint().width() + 24);
    layout->addWidget(scroll, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);

    connect(m_text, &QLineEdit::editingFinished, this, &BurnInDialog::apply);
    connect(m_logo, &QLineEdit::editingFinished, this, &BurnInDialog::apply);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString path = platform::getOpenFileName(this, tr("Logo file"), {},
            tr("Pictures (*.png *.jpg *.jpeg *.webp *.svg *.bmp *.tif *.tiff)"),
            QStringLiteral("burnInLogo"));
        if (!path.isEmpty()) {
            m_logo->setText(path);
            apply();
        }
    });
    connect(m_stills, &QCheckBox::toggled, this, &BurnInDialog::apply);
    connect(m_scope, &QComboBox::currentIndexChanged, this, &BurnInDialog::refresh);
    connect(m_own, &QCheckBox::toggled, this, [this](bool on) {
        if (m_loading || !clipId())
            return;
        // A clip's own settings start as a copy of the project's.
        m_project.setClipBurnIn(clipId(),
            on ? std::optional<BurnInSettings>(m_project.burnIn()) : std::nullopt);
        refresh();
    });
    if (m_selection)
        connect(m_selection, &SelectionModel::changed, this, &BurnInDialog::refresh);
    connect(project.timeline(), &Timeline::changed, this, &BurnInDialog::refresh);
    refresh();
    resize(420, 600);
}

quint64 BurnInDialog::clipId() const
{
    if (!m_selection || m_selection->clips().isEmpty())
        return 0;
    const quint64 id = m_selection->clips().front();
    return editops::clipById(m_project.timeline()->data(), id) ? id : 0;
}

void BurnInDialog::refresh()
{
    if (m_loading)
        return;
    m_loading = true;
    const bool clipScope = m_scope->currentIndex() == 1;
    const quint64 id = clipScope ? clipId() : 0;
    const ClipData* clip = id ? editops::clipById(m_project.timeline()->data(), id) : nullptr;
    const BurnInSettings s = clip && clip->burnIn ? *clip->burnIn : m_project.burnIn();
    m_own->setVisible(clipScope);
    m_own->setEnabled(clip != nullptr);
    m_own->setChecked(clip && clip->burnIn);
    m_body->setEnabled(!clipScope || (clip && clip->burnIn));
    for (int i = 0; i < kBurnInItems; ++i) {
        m_on[size_t(i)]->setChecked(s.items[size_t(i)].on);
        m_place[size_t(i)]->setCurrentIndex(s.items[size_t(i)].place);
    }
    if (!m_text->hasFocus() || !m_text->isModified())
        m_text->setText(s.text);
    if (!m_logo->hasFocus() || !m_logo->isModified())
        m_logo->setText(s.logoPath);
    m_size->setValue(s.size);
    m_logoSize->setValue(s.logoSize);
    m_opacity->setValue(s.opacity * 100);
    m_background->setValue(s.background * 100);
    m_stills->setChecked(s.inStills);
    m_stills->setVisible(!clipScope);
    m_loading = false;
}

void BurnInDialog::apply()
{
    if (m_loading)
        return;
    BurnInSettings s;
    for (int i = 0; i < kBurnInItems; ++i) {
        s.items[size_t(i)]
            = {m_on[size_t(i)]->isChecked(), m_place[size_t(i)]->currentIndex()};
    }
    s.text = m_text->text();
    s.logoPath = m_logo->text();
    s.size = m_size->value();
    s.logoSize = m_logoSize->value();
    s.opacity = m_opacity->value() / 100;
    s.background = m_background->value() / 100;
    s.inStills = m_stills->isChecked();
    m_text->setModified(false);
    m_logo->setModified(false);
    if (m_scope->currentIndex() == 0)
        m_project.setBurnIn(s);
    else if (const quint64 id = clipId(); id && m_own->isChecked())
        m_project.setClipBurnIn(id, s);
}

} // namespace kk
