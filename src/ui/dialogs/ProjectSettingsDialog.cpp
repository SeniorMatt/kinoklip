// SPDX-License-Identifier: GPL-3.0-or-later
// ProjectSettingsDialog implementation.
#include "ui/dialogs/ProjectSettingsDialog.h"

#include "core/ColorManagement.h"
#include "core/EffectRegistry.h"
#include "core/Preferences.h"
#include "core/Project.h"
#include "core/ProjectPresets.h"
#include "export/ProxyMedia.h"
#include "pack/EmbeddedMedia.h"
#include "pack/ProjectPackage.h"
#include "platform/FileDialogs.h"
#include "ui/common/DialogSizing.h"
#include "ui/common/FormTips.h"
#include "ui/common/Metrics.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/TextFit.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/common/UiFonts.h"
#include "ui/projects/NewProjectDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

namespace {

struct ResolutionPreset
{
    const char* label;
    int width;
    int height;
};

// Resolve's list (landscape by size, then vertical and square), then Custom.
constexpr ResolutionPreset kPresets[] = {
    {QT_TRANSLATE_NOOP("kk::ProjectSettingsDialog", "1280 x 720 HD"), 1280, 720},
    {QT_TRANSLATE_NOOP("kk::ProjectSettingsDialog", "1920 x 1080 HD"), 1920, 1080},
    {QT_TRANSLATE_NOOP("kk::ProjectSettingsDialog", "2560 x 1440 QHD"), 2560, 1440},
    {QT_TRANSLATE_NOOP("kk::ProjectSettingsDialog", "3840 x 2160 Ultra HD"), 3840, 2160},
    {QT_TRANSLATE_NOOP("kk::ProjectSettingsDialog", "4096 x 2160 4K DCI"), 4096, 2160},
    {QT_TRANSLATE_NOOP("kk::ProjectSettingsDialog", "1080 x 1920 Vertical HD"), 1080, 1920},
    {QT_TRANSLATE_NOOP("kk::ProjectSettingsDialog", "2160 x 3840 Vertical Ultra HD"), 2160, 3840},
    {QT_TRANSLATE_NOOP("kk::ProjectSettingsDialog", "1080 x 1080 Square"), 1080, 1080},
};
constexpr int kCustomPreset = int(std::size(kPresets));
constexpr int kMinDimension = 16;
constexpr int kMaxDimension = 8192;
constexpr int kSampleRate = 48000; ///< the mixer's fixed rate (PLAN 5.1)
const QSize kDialogSize(820, 560);
constexpr int kSectionListWidth = 200; ///< minimum; wider when a section name needs it
constexpr int kMaxAutosaveMinutes = 120;

QFormLayout* makeForm()
{
    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(metrics::kSpaceL);
    form->setVerticalSpacing(metrics::kSpaceM);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::DontWrapRows);
    return form;
}

/// A widget holding @p form, with every label in one column of the shared minimum width.
QWidget* formWidget(QFormLayout* form)
{
    auto* widget = new QWidget;
    widget->setLayout(form);
    for (int row = 0; row < form->rowCount(); ++row) {
        if (QLayoutItem* item = form->itemAt(row, QFormLayout::LabelRole)) {
            if (QWidget* label = item->widget())
                label->setMinimumWidth(metrics::kFormLabelMinWidth + metrics::kSpaceXl * 3);
        }
        if (QLayoutItem* item = form->itemAt(row, QFormLayout::FieldRole)) {
            if (auto* combo = qobject_cast<QComboBox*>(item->widget()))
                combo->setMinimumWidth(metrics::kFormComboMinWidth);
        }
    }
    return widget;
}

QLabel* subHeading(const QString& text)
{
    auto* label = new QLabel(text);
    label->setFont(uifonts::font(uifonts::Role::PanelTitle, label->font()));
    return label;
}

/// A combo that shows a value the engine does not let the user change yet.
QComboBox* fixedCombo(const QString& value, const QString& why)
{
    auto* combo = new QComboBox;
    combo->addItem(value);
    combo->setEnabled(false);
    combo->setToolTip(why);
    return combo;
}

QString fpsLabel(Rational fps)
{
    return QString::number(fps.toDouble(), 'g', 5);
}

} // namespace

QVector<Rational> ProjectSettingsDialog::frameRates()
{
    return {
        {24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {50, 1}, {60000, 1001}, {60, 1}};
}

ProjectSettingsDialog::ProjectSettingsDialog(Project* project, QWidget* parent)
    : QDialog(parent)
    , m_project(project)
{
    setWindowTitle(tr("Project Settings: %1").arg(project->name()));

    m_sections = new QListWidget;
    m_sections->setObjectName(QStringLiteral("ProjectSettingsSections"));
    m_sections->setFrameShape(QFrame::NoFrame);
    m_sections->setSpacing(metrics::kSpaceXs);
    // Not resizable, so at least as wide as its widest section name (also translated, or with
    // a larger font): never cut off, never a horizontal scroll bar (owner report, spec 23.20).
    textfit::fitListWidthToItems(m_sections, kSectionListWidth);
    m_stack = new QStackedWidget;
    connect(m_sections, &QListWidget::currentRowChanged, m_stack, &QStackedWidget::setCurrentIndex);

    addSection(QStringLiteral("presets"), tr("Presets"), buildPresets());
    addSection(QStringLiteral("master"), tr("Master Settings"), buildMaster());
    addSection(QStringLiteral("scaling"), tr("Image Scaling"), buildScaling());
    addSection(QStringLiteral("audio"), tr("Audio"), buildAudio());
    addSection(QStringLiteral("color"), tr("Color Management"), buildColor());
    addSection(QStringLiteral("general"), tr("General Options"), buildGeneral());
    addSection(QStringLiteral("cache"), tr("Optimized Media and Render Cache"), buildCache());
    showSection(QStringLiteral("master")); // opens where it always did; Presets is one click up
    refreshPresets();

    auto* separator = new QFrame;
    separator->setFrameShape(QFrame::VLine);
    separator->setFrameShadow(QFrame::Sunken);
    auto* body = new QHBoxLayout;
    body->setSpacing(0);
    body->addWidget(m_sections);
    body->addWidget(separator);
    body->addWidget(m_stack, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceL, metrics::kSpaceL, metrics::kSpaceL, metrics::kSpaceL);
    layout->setSpacing(metrics::kSpaceM);
    layout->addLayout(body, 1);
    layout->addWidget(buttons);

    connect(m_fps, &QComboBox::currentIndexChanged, this, &ProjectSettingsDialog::updateWarning);
    connect(m_fps, &QComboBox::currentIndexChanged, this,
        [this] { m_playbackFps->setItemText(0, m_fps->currentText()); });
    setSettings(project->settings());
    // Big enough for the widest and tallest section: no scroll bar at the first opening (spec 73).
    formtips::mirrorToLabels(this);
    for (QAbstractButton* button : buttons->buttons()) {
        if (buttons->buttonRole(button) == QDialogButtonBox::AcceptRole)
            button->setToolTip(tr("Apply these settings to the project and close."));
        else
            button->setToolTip(tr("Close without changing anything."));
    }
    dialogsizing::fit(this, kDialogSize);
}

void ProjectSettingsDialog::addSection(const QString& id, const QString& title, QWidget* page)
{
    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("ProjectSettingsSection_") + id);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(
        metrics::kSpaceXl, metrics::kSpaceL, metrics::kSpaceXl, metrics::kSpaceL);
    layout->setSpacing(metrics::kSpaceL);
    auto* heading = new QLabel(title);
    heading->setFont(uifonts::font(uifonts::Role::Heading, heading->font()));
    layout->addWidget(heading);
    layout->addWidget(page);
    layout->addStretch(1);
    auto* scroll = new PageScrollArea;
    scroll->setWidget(content);
    m_stack->addWidget(scroll);
    auto* item = new QListWidgetItem(title, m_sections);
    item->setData(Qt::UserRole, id);
}

bool ProjectSettingsDialog::showSection(const QString& sectionId)
{
    for (int row = 0; row < m_sections->count(); ++row) {
        if (m_sections->item(row)->data(Qt::UserRole).toString() == sectionId) {
            m_sections->setCurrentRow(row);
            return true;
        }
    }
    return false;
}

// ---- Presets page ----

namespace {
QString sizeText(int width, int height)
{
    return QStringLiteral("%1 x %2").arg(width).arg(height);
}
} // namespace

QWidget* ProjectSettingsDialog::buildPresets()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(metrics::kSpaceL);

    m_presetList = new QTreeWidget;
    m_presetList->setObjectName(QStringLiteral("PresetList"));
    m_presetList->setRootIsDecorated(false);
    m_presetList->setUniformRowHeights(true);
    m_presetList->setHeaderLabels(
        {tr("Preset"), tr("Timeline resolution"), tr("Timeline frame rate")});
    m_presetList->header()->setStretchLastSection(false);
    m_presetList->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_presetList->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_presetList->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_presetList->setMinimumHeight(metrics::kSpaceXl * 8);
    m_presetList->setToolTip(tr("Your saved project settings. Current Project shows the settings "
                                "of the open project. Pick a preset to load, update, delete or "
                                "export it."));
    layout->addWidget(m_presetList, 1);

    const auto button = [this](const char* name, const QString& text, const QString& tip) {
        auto* b = new QPushButton(text);
        b->setObjectName(QLatin1String(name));
        b->setToolTip(tip);
        return b;
    };
    auto* saveAs = button("PresetSaveAs", tr("Save As..."),
        tr("Save all the settings of this project under a name, so you can load them into "
           "another project later."));
    m_presetLoad = button("PresetLoad", tr("Load"),
        tr("Apply the selected preset to this project. The frame rate stays as it is once a "
           "timeline that follows the project settings has clips."));
    m_presetUpdate = button("PresetUpdate", tr("Update"),
        tr("Replace the selected preset with the settings now entered in this dialog."));
    m_presetDelete = button("PresetDelete", tr("Delete"),
        tr("Remove the selected preset. You are asked first."));
    auto* import = button("PresetImport", tr("Import..."),
        tr("Add a preset from a file, for example one that someone sent you."));
    m_presetExport = button("PresetExport", tr("Export..."),
        tr("Write the selected preset (or the current project's settings) to a file."));
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(metrics::kSpaceS);
    for (QPushButton* b : {saveAs, m_presetLoad, m_presetUpdate, m_presetDelete, import,
             m_presetExport})
        buttons->addWidget(b);
    buttons->addStretch(1);
    layout->addLayout(buttons);

    layout->addWidget(subHeading(tr("New Projects")));
    auto* defaults = new QHBoxLayout;
    defaults->setSpacing(metrics::kSpaceS);
    auto* saveDefault = button("PresetSaveUserDefault", tr("Save As User Default Config"),
        tr("Make the settings entered here the starting point of every new project: Project "
           "Manager, File > New Project and the project new command."));
    auto* reset = button("PresetResetFactory", tr("Reset to factory default"),
        tr("Forget your default config: new projects start from the built-in settings "
           "(1920 x 1080 at 24 fps) again. The open project does not change."));
    defaults->addWidget(saveDefault);
    defaults->addWidget(reset);
    defaults->addStretch(1);
    layout->addLayout(defaults);

    m_presetStatus = new QLabel;
    m_presetStatus->setObjectName(QStringLiteral("PresetStatus"));
    m_presetStatus->setWordWrap(true);
    layout->addWidget(m_presetStatus);

    connect(m_presetList, &QTreeWidget::itemSelectionChanged, this,
        &ProjectSettingsDialog::updatePresetButtons);
    connect(m_presetList, &QTreeWidget::itemDoubleClicked, this, [this] {
        if (!selectedPresetName().isEmpty())
            loadPreset(selectedPresetName());
    });
    connect(saveAs, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save Preset"), tr("Preset name:"),
            QLineEdit::Normal, selectedPresetName(), &ok)
                                 .simplified();
        if (!ok || name.isEmpty())
            return;
        if (projectpresets::load(name)
            && QMessageBox::question(this, tr("Save Preset"),
                   tr("A preset called \"%1\" exists. Replace it?").arg(name),
                   QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
                != QMessageBox::Yes)
            return;
        saveAsPreset(name);
    });
    connect(m_presetLoad, &QPushButton::clicked, this,
        [this] { loadPreset(selectedPresetName()); });
    connect(m_presetUpdate, &QPushButton::clicked, this, [this] {
        const QString name = selectedPresetName();
        if (!name.isEmpty()
            && QMessageBox::question(this, tr("Update Preset"),
                   tr("Replace the preset \"%1\" with the settings entered here?").arg(name),
                   QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
                == QMessageBox::Yes)
            updatePreset(name);
    });
    connect(m_presetDelete, &QPushButton::clicked, this, [this] {
        const QString name = selectedPresetName();
        if (!name.isEmpty()
            && QMessageBox::question(this, tr("Delete Preset"),
                   tr("Delete the preset \"%1\"? This cannot be undone.").arg(name),
                   QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
                == QMessageBox::Yes)
            deletePreset(name);
    });
    connect(import, &QPushButton::clicked, this, [this] {
        const QString path = platform::getOpenFileName(this, tr("Import Preset"),
            tr("Project settings presets (*.json);;All files (*)"),
            QStringLiteral("projectPresets/importDir"));
        if (!path.isEmpty())
            importPreset(path);
    });
    connect(m_presetExport, &QPushButton::clicked, this, [this] {
        const QString name = selectedPresetName();
        const QString suggested = (name.isEmpty() ? m_project->name() : name) + QStringLiteral(".json");
        const QString path = platform::getSaveFileName(this, tr("Export Preset"),
            tr("Project settings presets (*.json)"), QStringLiteral("projectPresets/exportDir"),
            suggested);
        if (!path.isEmpty())
            exportPreset(name, path);
    });
    connect(saveDefault, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Save As User Default Config"),
                tr("Start every new project with the settings entered here?"),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes)
            == QMessageBox::Yes)
            saveAsUserDefault();
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Reset to Factory Default"),
                tr("Forget your default config? New projects will start with 1920 x 1080 at "
                   "24 fps again."),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
            == QMessageBox::Yes)
            resetFactoryDefault();
    });
    return page;
}

void ProjectSettingsDialog::refreshPresets()
{
    const QString keep = selectedPresetName();
    const QSignalBlocker block(m_presetList);
    m_presetList->clear();
    const ProjectSettings now = m_project->settings();
    auto* current = new QTreeWidgetItem(
        {tr("Current Project"), sizeText(now.width, now.height), tr("%1 fps").arg(fpsLabel(now.fps))});
    const QFont bold = uifonts::font(uifonts::Role::PanelTitle, current->font(0));
    current->setFont(0, bold);
    m_presetList->addTopLevelItem(current);
    for (const projectpresets::PresetInfo& info : projectpresets::list()) {
        auto* item = new QTreeWidgetItem({info.name, sizeText(info.width, info.height),
            tr("%1 fps").arg(fpsLabel(info.fps))});
        item->setData(0, Qt::UserRole, info.name);
        m_presetList->addTopLevelItem(item);
        if (info.name == keep)
            m_presetList->setCurrentItem(item);
    }
    if (!m_presetList->currentItem())
        m_presetList->setCurrentItem(current);
    updatePresetButtons();
}

QString ProjectSettingsDialog::selectedPresetName() const
{
    const QTreeWidgetItem* item = m_presetList ? m_presetList->currentItem() : nullptr;
    return item ? item->data(0, Qt::UserRole).toString() : QString();
}

void ProjectSettingsDialog::updatePresetButtons()
{
    const bool saved = !selectedPresetName().isEmpty();
    m_presetLoad->setEnabled(saved);
    m_presetUpdate->setEnabled(saved);
    m_presetDelete->setEnabled(saved);
    m_presetExport->setEnabled(true); // Current Project exports the settings entered here
}

void ProjectSettingsDialog::setPresetStatus(const QString& text, bool problem)
{
    m_presetStatusText = text;
    m_presetStatus->setText(text);
    QPalette palette = m_presetStatus->palette();
    palette.setColor(QPalette::WindowText,
        problem ? schemeColors().neutral : m_presetStatus->palette().color(QPalette::WindowText));
    m_presetStatus->setPalette(palette);
}

bool ProjectSettingsDialog::saveAsPreset(const QString& name)
{
    projectpresets::Preset preset;
    preset.name = name.simplified();
    preset.settings = settings();
    preset.cache = cacheSettings();
    preset.storage = storageName();
    if (preset.name.isEmpty() || !projectpresets::save(preset)) {
        setPresetStatus(tr("The preset could not be saved."), true);
        return false;
    }
    refreshPresets();
    setPresetStatus(tr("Saved the preset \"%1\".").arg(preset.name));
    return true;
}

bool ProjectSettingsDialog::updatePreset(const QString& name)
{
    if (!projectpresets::load(name)) {
        setPresetStatus(tr("There is no preset called \"%1\".").arg(name), true);
        return false;
    }
    if (!saveAsPreset(name))
        return false;
    setPresetStatus(tr("Updated the preset \"%1\".").arg(name));
    return true;
}

bool ProjectSettingsDialog::deletePreset(const QString& name)
{
    if (!projectpresets::remove(name)) {
        setPresetStatus(tr("There is no preset called \"%1\".").arg(name), true);
        return false;
    }
    refreshPresets();
    setPresetStatus(tr("Deleted the preset \"%1\".").arg(name));
    return true;
}

bool ProjectSettingsDialog::loadPreset(const QString& name)
{
    const auto preset = projectpresets::load(name);
    if (!preset) {
        setPresetStatus(tr("There is no preset called \"%1\".").arg(name), true);
        return false;
    }
    const ProjectSettings current = m_project->settings();
    ProjectSettings wanted = preset->settings;
    wanted.name = current.name; // a preset never renames the project
    QString note;
    if (wanted.fps != current.fps && followersHaveClips()) {
        // The frame rate cannot change under clips here: take everything else, say so.
        note = tr(" The frame rate stays at %1 fps: a timeline that uses the project settings "
                  "already has clips (the preset has %2 fps).")
                   .arg(fpsLabel(current.fps), fpsLabel(wanted.fps));
        wanted.fps = current.fps;
        wanted.timelineStart = current.timelineStart;
    }
    m_project->setSettings(wanted);
    m_project->setCacheSettings(preset->cache);
    if (!preset->storage.isEmpty())
        m_storage->setCurrentIndex(preset->storage == QLatin1String("single") ? 1 : 0);
    setSettings(m_project->settings());
    setCacheSettings(m_project->cacheSettings());
    refreshPresets();
    setPresetStatus(tr("Loaded the preset \"%1\".").arg(preset->name) + note, !note.isEmpty());
    return true;
}

bool ProjectSettingsDialog::importPreset(const QString& path)
{
    QString error;
    auto preset = projectpresets::readFile(path, &error);
    if (!preset) {
        setPresetStatus(tr("Could not import \"%1\": %2").arg(QFileInfo(path).fileName(), error),
            true);
        return false;
    }
    if (preset->name.isEmpty())
        preset->name = QFileInfo(path).completeBaseName().simplified();
    if (preset->name.isEmpty() || !projectpresets::save(*preset)) {
        setPresetStatus(tr("The preset could not be saved."), true);
        return false;
    }
    refreshPresets();
    setPresetStatus(tr("Imported the preset \"%1\".").arg(preset->name));
    return true;
}

bool ProjectSettingsDialog::exportPreset(const QString& name, const QString& path)
{
    std::optional<projectpresets::Preset> preset;
    if (name.isEmpty()) {
        preset = projectpresets::Preset {};
        preset->name = m_project->name();
        preset->settings = settings();
        preset->cache = cacheSettings();
        preset->storage = storageName();
    } else {
        preset = projectpresets::load(name);
    }
    if (!preset) {
        setPresetStatus(tr("There is no preset called \"%1\".").arg(name), true);
        return false;
    }
    if (!projectpresets::writeFile(path, *preset)) {
        setPresetStatus(tr("The file \"%1\" could not be written.").arg(path), true);
        return false;
    }
    setPresetStatus(tr("Exported the preset to \"%1\".").arg(path));
    return true;
}

bool ProjectSettingsDialog::saveAsUserDefault()
{
    projectpresets::Preset preset;
    preset.name = QStringLiteral("User Default");
    preset.settings = settings();
    preset.cache = cacheSettings();
    preset.storage = storageName();
    if (!projectpresets::setUserDefault(preset)) {
        setPresetStatus(tr("The default config could not be saved."), true);
        return false;
    }
    // New projects are created with this storage (Linked / Single File).
    NewProjectDialog::rememberKind(NewProjectDialog::kindIdForStorage(m_storage->currentData().toBool()));
    setPresetStatus(tr("New projects now start with these settings (%1 at %2 fps).")
                        .arg(sizeText(preset.settings.width, preset.settings.height),
                            fpsLabel(preset.settings.fps)));
    return true;
}

bool ProjectSettingsDialog::resetFactoryDefault()
{
    if (!projectpresets::resetUserDefault()) {
        setPresetStatus(tr("The default config could not be removed."), true);
        return false;
    }
    setPresetStatus(tr("New projects start with the built-in settings again."));
    return true;
}

QWidget* ProjectSettingsDialog::buildMaster()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(metrics::kSpaceL);

    auto* form = makeForm();
    m_preset = new QComboBox;
    m_preset->setObjectName(QStringLiteral("TimelineResolution"));
    m_preset->setToolTip(tr("The picture size of the project's timelines, chosen from the "
                            "usual sizes. Pick Custom to type your own width and height."));
    form->addRow(tr("Timeline resolution"), m_preset);

    m_width = new QSpinBox;
    m_width->setObjectName(QStringLiteral("TimelineWidth"));
    m_height = new QSpinBox;
    m_height->setObjectName(QStringLiteral("TimelineHeight"));
    for (QSpinBox* spin : {m_width, m_height}) {
        spin->setRange(kMinDimension, kMaxDimension);
        spin->setSingleStep(2); // encoders want even sizes
        spin->setSuffix(tr(" px"));
    }
    auto* size = new QHBoxLayout;
    size->setSpacing(metrics::kSpaceS);
    size->addWidget(m_width);
    size->addWidget(new QLabel(QStringLiteral("x")));
    size->addWidget(m_height);
    size->addStretch(1);
    m_width->setToolTip(tr("The width of the timeline picture in pixels. Only available with "
                           "the Custom resolution. Even numbers suit video encoders."));
    m_height->setToolTip(tr("The height of the timeline picture in pixels. Only available with "
                            "the Custom resolution. Even numbers suit video encoders."));
    form->addRow(QString(), size);
    bindResolutionPresets(m_preset, m_width, m_height);
    form->addRow(tr("Pixel aspect ratio"),
        fixedCombo(tr("Square"),
            tr("Kinoklip works with square pixels; anamorphic pixel "
               "aspect ratios are coming in a later version.")));

    m_fps = new QComboBox;
    m_fps->setObjectName(QStringLiteral("TimelineFrameRate"));
    for (const Rational& fps : frameRates())
        m_fps->addItem(
            tr("%1 fps").arg(fpsLabel(fps)), QVariant::fromValue(QPoint(fps.num, fps.den)));
    form->addRow(tr("Timeline frame rate"), m_fps);
    m_playbackFps = fixedCombo(
        QString(), tr("Playback always runs at the timeline frame rate in this version."));
    form->addRow(tr("Playback frame rate"), m_playbackFps);
    layout->addWidget(formWidget(form));

    m_warning = new QLabel;
    m_warning->setWordWrap(true);
    QPalette warn = m_warning->palette();
    // The scheme's "neutral" (warning) text colour.
    warn.setColor(QPalette::WindowText, schemeColors().neutral);
    m_warning->setPalette(warn);
    layout->addWidget(m_warning);

    layout->addWidget(subHeading(tr("Frame Interpolation")));
    auto* interpolation = makeForm();
    m_retimeProcess = new QComboBox;
    m_retimeProcess->setObjectName(QStringLiteral("RetimeProcess"));
    m_retimeProcess->addItem(tr("Nearest"), int(RetimeProcess::Nearest));
    m_retimeProcess->addItem(tr("Frame Blend"), int(RetimeProcess::FrameBlend));
    m_retimeProcess->addItem(tr("Optical Flow"), int(RetimeProcess::OpticalFlow));
    m_retimeProcess->addItem(tr("Speed Warp (AI)"), int(RetimeProcess::SpeedWarp));
    m_retimeProcess->setToolTip(tr("How clips playing at another speed make the frames "
                                   "between two source frames, unless a clip chooses its own."));
    m_retimeProcess->setItemData(0, tr("Repeats the nearest source frame. Fast, but motion can "
                                       "look steppy."), Qt::ToolTipRole);
    m_retimeProcess->setItemData(1, tr("Blends the two nearest source frames. Smoother, but "
                                       "fast motion can look ghosted."), Qt::ToolTipRole);
    m_retimeProcess->setItemData(2, tr("Follows the motion between frames to build new ones. "
                                       "The smoothest result, and the slowest."), Qt::ToolTipRole);
    interpolation->addRow(tr("Retime process"), m_retimeProcess);
    layout->addWidget(formWidget(interpolation));

    layout->addWidget(subHeading(tr("Video Monitoring")));
    auto* monitoring = makeForm();
    const QString noDevice = tr("Output to video capture and playback devices is coming in a "
                                "later version.");
    monitoring->addRow(tr("Video format"), fixedCombo(tr("None"), noDevice));
    monitoring->addRow(tr("Data levels"), fixedCombo(tr("Video"), noDevice));
    layout->addWidget(formWidget(monitoring));
    return page;
}

QWidget* ProjectSettingsDialog::buildScaling()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(metrics::kSpaceL);
    const QString why = tr("Clips that do not match the timeline resolution are scaled to fit "
                           "it (letterboxed). Crop and stretch are coming in a later version.");
    layout->addWidget(subHeading(tr("Input Scaling")));
    auto* input = makeForm();
    auto* mismatch = fixedCombo(tr("Scale entire image to fit"), why);
    mismatch->setObjectName(QStringLiteral("MismatchedResolution"));
    mismatch->addItems({tr("Scale full frame with crop"), tr("Stretch frame to all corners"),
        tr("Center crop with no resizing")});
    input->addRow(tr("Mismatched resolution files"), mismatch);
    layout->addWidget(formWidget(input));
    layout->addWidget(subHeading(tr("Output Scaling")));
    auto* output = makeForm();
    output->addRow(tr("Output resolution"),
        fixedCombo(tr("Match timeline"),
            tr("The Deliver page chooses the render resolution of each job.")));
    layout->addWidget(formWidget(output));
    return page;
}

QWidget* ProjectSettingsDialog::buildAudio()
{
    auto* form = makeForm();
    m_sampleRate = fixedCombo(tr("48000 Hz"), tr("Audio is mixed at 48 kHz in this version."));
    m_sampleRate->setItemData(0, kSampleRate);
    m_sampleRate->setObjectName(QStringLiteral("SampleRate"));
    form->addRow(tr("Audio sample rate"), m_sampleRate);
    form->addRow(tr("Audio bit depth"),
        fixedCombo(tr("32-bit float"),
            tr("The mixer works in 32-bit float; render bit depth is set on the Deliver page.")));
    return formWidget(form);
}

QWidget* ProjectSettingsDialog::buildColor()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(metrics::kSpaceL);
    layout->addWidget(subHeading(tr("Color Space")));
    QFormLayout* managed = makeForm();
    m_colorScience = new QComboBox;
    m_colorScience->setObjectName(QStringLiteral("ColorScience"));
    m_colorScience->addItem(tr("Kinoklip (unmanaged)"), false);
    m_colorScience->addItem(tr("Color managed"), true);
    m_colorScience->setToolTip(tr("Unmanaged uses every picture as it is. Color managed converts "
                                  "each clip from its input color space to the timeline color "
                                  "space, and the finished picture to the output color space."));
    managed->addRow(tr("Color science"), m_colorScience);
    auto spaceBox = [this](const char* name) {
        auto* box = new QComboBox;
        box->setObjectName(QLatin1String(name));
        for (const cm::ColorSpace& space : cm::colorSpaces()) {
            if (space.timeline)
                box->addItem(cm::colorSpaceName(space), QString::fromLatin1(space.id));
        }
        return box;
    };
    m_timelineSpace = spaceBox("TimelineColorSpace");
    m_timelineSpace->setToolTip(tr("The color space effects and grades work in."));
    managed->addRow(tr("Timeline color space"), m_timelineSpace);
    m_outputSpace = spaceBox("OutputColorSpace");
    m_outputSpace->setToolTip(tr("The color space of the viewer and of rendered files."));
    managed->addRow(tr("Output color space"), m_outputSpace);
    m_spaceToneMapping = new QCheckBox(tr("Tone mapping"));
    m_spaceToneMapping->setObjectName(QStringLiteral("ColorSpaceToneMapping"));
    m_spaceToneMapping->setToolTip(tr("When a wide range (log, HDR) is converted to a smaller one, "
                                      "bright light rolls off softly instead of clipping."));
    managed->addRow(QString(), m_spaceToneMapping);
    auto enable = [this] {
        const bool on = m_colorScience->currentData().toBool();
        m_timelineSpace->setEnabled(on);
        m_outputSpace->setEnabled(on);
        m_spaceToneMapping->setEnabled(on);
    };
    connect(m_colorScience, &QComboBox::currentIndexChanged, this, enable);
    enable();
    layout->addWidget(formWidget(managed));
    layout->addWidget(subHeading(tr("Output Tone Mapping")));
    QFormLayout* form = makeForm();
    m_toneMap = new QComboBox;
    m_toneMap->setObjectName(QStringLiteral("ToneMapping"));
    m_toneMap->addItem(tr("None"), 0);
    m_toneMap->addItem(tr("AgX"), 1);
    m_toneMap->setToolTip(tr("A tone mapping applied to the whole timeline picture after the "
                             "grades, in the viewer and in every render. None leaves the picture "
                             "as graded. AgX is Blender's view transform: it rolls bright "
                             "highlights off smoothly instead of clipping them."));
    form->addRow(tr("Output tone mapping"), m_toneMap);
    m_agxLook = new QComboBox;
    m_agxLook->setObjectName(QStringLiteral("ToneMappingLook"));
    m_agxLook->addItem(tr("None"), int(AgxLook::None));
    m_agxLook->addItem(tr("Punchy"), int(AgxLook::Punchy));
    m_agxLook->addItem(tr("Golden"), int(AgxLook::Golden));
    m_agxLook->addItem(tr("Greyscale"), int(AgxLook::Greyscale));
    m_agxLook->setToolTip(tr("A creative grade on top of AgX: Punchy adds contrast and colour, "
                             "Golden warms the picture, Greyscale removes the colour. None is "
                             "plain AgX."));
    form->addRow(tr("AgX look"), m_agxLook);
    connect(m_toneMap, &QComboBox::currentIndexChanged, this,
        [this](int i) { m_agxLook->setEnabled(i == 1); });
    m_agxLook->setEnabled(false);
    layout->addWidget(formWidget(form));
    layout->addStretch(1);
    return page;
}

QWidget* ProjectSettingsDialog::buildGeneral()
{
    auto* form = makeForm();
    m_name = new QLineEdit;
    m_name->setObjectName(QStringLiteral("ProjectName"));
    m_name->setToolTip(tr("The name of the project, shown in the Project Manager and in the "
                          "window title."));
    form->addRow(tr("Project name"), m_name);
    m_timelineStart = new QLineEdit;
    m_timelineStart->setObjectName(QStringLiteral("TimelineStartTimecode"));
    m_timelineStart->setInputMask(QStringLiteral("99:99:99:99"));
    m_timelineStart->setToolTip(tr("Timecode of the first frame of new timelines. Each "
                                   "timeline keeps its own (Timeline Settings)."));
    form->addRow(tr("Timeline starting timecode"), m_timelineStart);
    m_recordFolder = new QLineEdit;
    m_recordFolder->setObjectName(QStringLiteral("RecordFolder"));
    m_recordFolder->setPlaceholderText(tr("Voice Over (beside the project)"));
    m_recordFolder->setToolTip(tr("The folder recorded sound is saved in. A name without a "
                                  "path is a folder beside the project file."));
    auto* browse = new QPushButton(tr("Browse…"));
    browse->setToolTip(tr("Choose the folder recorded sound is saved in."));
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(
            this, tr("Folder for Recordings"), m_recordFolder->text());
        if (!dir.isEmpty())
            m_recordFolder->setText(dir);
    });
    auto* folderRow = new QHBoxLayout;
    folderRow->addWidget(m_recordFolder, 1);
    folderRow->addWidget(browse);
    form->addRow(tr("Record into"), folderRow);
    m_autosave = new QSpinBox;
    m_autosave->setObjectName(QStringLiteral("AutosaveMinutes"));
    m_autosave->setRange(0, kMaxAutosaveMinutes);
    m_autosave->setSuffix(tr(" min"));
    m_autosave->setSpecialValueText(tr("Off"));
    m_autosave->setValue(prefs::autosaveMinutes());
    m_autosave->setToolTip(tr("Applies to every project (also in Preferences > User > Project "
                              "Save and Load)."));
    form->addRow(tr("Autosave every"), m_autosave);
    // Per project: how the project file keeps its media. The kind follows the file; a change is
    // carried out by the next save (ProjectController::convertStorage), which converts it.
    m_storage = new QComboBox;
    m_storage->setObjectName(QStringLiteral("ProjectStorage"));
    m_storage->addItem(tr("Linked"), false);
    m_storage->addItem(tr("Single File"), true);
    m_storage->setItemData(0,
        tr("The project file only refers to the media by path. The media stay where they are."),
        Qt::ToolTipRole);
    m_storage->setItemData(1,
        tr("The media and fonts are packed into the project file, so it can be moved or shared as "
           "one file."),
        Qt::ToolTipRole);
    m_storage->setCurrentIndex(storageIsSingle() ? 1 : 0);
    m_storage->setToolTip(tr("How this project is stored. Changing it converts the project the "
                             "next time you save: the new file is written next to the old one, "
                             "which stays in place."));
    form->addRow(tr("Project storage"), m_storage);

    // The transitions Ctrl+T and "Add Default Transition" add in this project.
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(formWidget(form));
    layout->addWidget(subHeading(tr("Standard Transitions")));
    auto* transitions = makeForm();
    const auto transitionCombo = [](const char* name, EffectCategory category) {
        auto* combo = new QComboBox;
        combo->setObjectName(QLatin1String(name));
        for (const EffectDescriptor* d : EffectRegistry::instance().byCategory(category))
            combo->addItem(d->name, d->id);
        return combo;
    };
    m_stdVideo = transitionCombo("StandardVideoTransition", EffectCategory::Transition);
    m_stdVideo->setToolTip(tr("The video transition that Ctrl+T and Add Default Transition "
                              "put on a cut in this project."));
    transitions->addRow(tr("Standard video transition"), m_stdVideo);
    m_stdAudio = transitionCombo("StandardAudioTransition", EffectCategory::AudioTransition);
    m_stdAudio->setToolTip(tr("The audio transition that Add Default Transition puts on an "
                              "audio cut in this project."));
    transitions->addRow(tr("Standard audio transition"), m_stdAudio);
    m_stdFrames = new QSpinBox;
    m_stdFrames->setObjectName(QStringLiteral("StandardTransitionFrames"));
    m_stdFrames->setRange(1, 100000);
    m_stdFrames->setSuffix(tr(" frames"));
    m_stdFrames->setToolTip(tr("Length of the transitions Ctrl+T adds. New projects start from "
                               "Preferences > Editing > Standard transition duration."));
    transitions->addRow(tr("Standard transition duration"), m_stdFrames);
    layout->addWidget(formWidget(transitions));
    layout->addStretch();
    return page;
}

QWidget* ProjectSettingsDialog::buildCache()
{
    // Resolve: Master Settings > Optimized Media and Render Cache.
    auto* form = makeForm();
    auto resolutionCombo = [](const char* name) {
        auto* c = new QComboBox;
        c->setObjectName(QLatin1String(name));
        c->addItem(tr("Choose automatically"), int(ProxyResolution::Auto));
        c->addItem(tr("Original"), int(ProxyResolution::Original));
        c->addItem(tr("Half"), int(ProxyResolution::Half));
        c->addItem(tr("Quarter"), int(ProxyResolution::Quarter));
        return c;
    };
    auto formatCombo = [](const char* name, const QVector<IntermediateFormat>& formats) {
        auto* c = new QComboBox;
        c->setObjectName(QLatin1String(name));
        for (const IntermediateFormat& f : formats)
            c->addItem(f.name, f.id);
        return c;
    };
    m_proxyResolution = resolutionCombo("ProxyResolution");
    m_proxyResolution->setToolTip(tr("Choose automatically: the largest of Original, Half and "
                                     "Quarter that is at most 540 lines high."));
    form->addRow(tr("Proxy media resolution"), m_proxyResolution);
    m_proxyFormat = formatCombo("ProxyFormat", proxyFormats());
    m_proxyFormat->setToolTip(tr("H.264 (fast decode) gives the smallest files and the fastest "
                                 "playback on laptops; hardware encoded when available."));
    form->addRow(tr("Proxy media format"), m_proxyFormat);
    m_optimizedResolution = resolutionCombo("OptimizedResolution");
    m_optimizedResolution->setToolTip(tr("The size optimized media is made at. Choose "
                                         "automatically picks the largest of Original, Half and "
                                         "Quarter that is at most 540 lines high."));
    form->addRow(tr("Optimized media resolution"), m_optimizedResolution);
    m_optimizedFormat = formatCombo("OptimizedFormat", proxyFormats());
    m_optimizedFormat->setToolTip(tr("The codec optimized media is made with. H.264 (fast "
                                     "decode) gives the smallest files and the fastest "
                                     "playback on laptops."));
    form->addRow(tr("Optimized media format"), m_optimizedFormat);
    m_cacheFormat = formatCombo("RenderCacheFormat", renderCacheFormats());
    m_cacheFormat->setToolTip(tr("Intra-frame codec of cached frames (timeline resolution). "
                                 "DNxHR LB decodes fastest; SQ / ProRes 422 look closer to "
                                 "the uncached picture."));
    form->addRow(tr("Render cache format"), m_cacheFormat);

    auto* background = new QWidget;
    auto* row = new QHBoxLayout(background);
    row->setContentsMargins(0, 0, 0, 0);
    m_backgroundCache = new QCheckBox(tr("Enable background caching after"));
    m_backgroundCache->setObjectName(QStringLiteral("BackgroundCache"));
    m_backgroundDelay = new QSpinBox;
    m_backgroundDelay->setObjectName(QStringLiteral("BackgroundCacheDelay"));
    m_backgroundDelay->setRange(0, 600);
    m_backgroundDelay->setSuffix(tr(" seconds"));
    m_backgroundCache->setToolTip(tr("Caches the parts of the timeline that are slow to play "
                                     "while you are not editing, so playback is smooth later."));
    m_backgroundDelay->setToolTip(tr("How many seconds without an edit before background "
                                     "caching starts."));
    row->addWidget(m_backgroundCache);
    row->addWidget(m_backgroundDelay);
    row->addStretch(1);
    form->addRow(QString(), background);
    // The checkbox text names the option; the delay widget sits in the same row.
    m_userTransitions = new QCheckBox(tr("Automatically cache transitions in User Mode"));
    m_userTransitions->setObjectName(QStringLiteral("UserCacheTransitions"));
    m_userTransitions->setToolTip(tr("In User Mode, caches the transitions of the timeline by "
                                     "itself so they play smoothly."));
    form->addRow(QString(), m_userTransitions);
    m_userComposites = new QCheckBox(tr("Automatically cache composites in User Mode"));
    m_userComposites->setObjectName(QStringLiteral("UserCacheComposites"));
    m_userComposites->setToolTip(tr("In User Mode, caches composites (clips layered on "
                                    "others) by itself so they play smoothly."));
    form->addRow(QString(), m_userComposites);

    setCacheSettings(m_project->cacheSettings());
    return formWidget(form);
}

void ProjectSettingsDialog::setCacheSettings(const MediaCacheSettings& cs)
{
    auto select = [](QComboBox* c, const QVariant& v) {
        const int i = c->findData(v);
        if (i >= 0)
            c->setCurrentIndex(i);
    };
    select(m_proxyResolution, int(cs.proxyResolution));
    select(m_proxyFormat, cs.proxyFormat);
    select(m_optimizedResolution, int(cs.optimizedResolution));
    select(m_optimizedFormat, cs.optimizedFormat);
    select(m_cacheFormat, cs.renderCacheFormat);
    m_backgroundCache->setChecked(cs.backgroundCache);
    m_backgroundDelay->setValue(cs.backgroundCacheDelaySec);
    m_userTransitions->setChecked(cs.userCacheTransitions);
    m_userComposites->setChecked(cs.userCacheComposites);
}

MediaCacheSettings ProjectSettingsDialog::cacheSettings() const
{
    MediaCacheSettings s = m_project->cacheSettings(); // keeps the Playback menu modes
    s.proxyResolution = ProxyResolution(m_proxyResolution->currentData().toInt());
    s.proxyFormat = m_proxyFormat->currentData().toString();
    s.optimizedResolution = ProxyResolution(m_optimizedResolution->currentData().toInt());
    s.optimizedFormat = m_optimizedFormat->currentData().toString();
    s.renderCacheFormat = m_cacheFormat->currentData().toString();
    s.backgroundCache = m_backgroundCache->isChecked();
    s.backgroundCacheDelaySec = m_backgroundDelay->value();
    s.userCacheTransitions = m_userTransitions->isChecked();
    s.userCacheComposites = m_userComposites->isChecked();
    return s;
}

ProjectSettings ProjectSettingsDialog::settings() const
{
    ProjectSettings s;
    s.recordFolder = m_recordFolder->text().trimmed();
    s.name = m_name->text().trimmed();
    if (s.name.isEmpty())
        s.name = m_project->name();
    s.width = m_width->value();
    s.height = m_height->value();
    const QPoint fps = m_fps->currentData().toPoint();
    s.fps = Rational {fps.x(), fps.y()};
    s.retimeProcess = RetimeProcess(m_retimeProcess->currentData().toInt());
    s.toneMap.agx = m_toneMap->currentData().toInt() == 1;
    s.toneMap.look = s.toneMap.agx ? AgxLook(m_agxLook->currentData().toInt()) : AgxLook::None;
    s.colorManagement.managed = m_colorScience->currentData().toBool();
    s.colorManagement.timeline = m_timelineSpace->currentData().toString();
    s.colorManagement.output = m_outputSpace->currentData().toString();
    s.colorManagement.toneMapping = m_spaceToneMapping->isChecked();
    // The typed starting timecode, in frames of the chosen rate; unchanged text keeps the
    // current value (Project::setSettings() carries it over to a new rate).
    const ProjectSettings current = m_project->settings();
    s.timelineStart = current.timelineStart;
    if (m_timelineStart->text() != timecode::format(current.timelineStart, current.fps)) {
        if (const auto frames = timecode::parse(m_timelineStart->text(), s.fps))
            s.timelineStart = std::max<int64_t>(0, *frames);
    }
    s.stdVideoTransition = m_stdVideo->currentData().toString();
    s.stdAudioTransition = m_stdAudio->currentData().toString();
    s.stdTransitionFrames = m_stdFrames->value();
    return s;
}

void ProjectSettingsDialog::setSettings(const ProjectSettings& settings)
{
    m_name->setText(settings.name);
    m_recordFolder->setText(settings.recordFolder);
    m_width->setValue(settings.width);
    m_height->setValue(settings.height);
    selectResolutionPreset(m_preset, settings.width, settings.height);
    int fpsIndex = m_fps->findData(QPoint(settings.fps.num, settings.fps.den));
    if (fpsIndex < 0) {
        // A rate from an imported project that is not in the list: show it anyway.
        m_fps->addItem(tr("%1 fps").arg(fpsLabel(settings.fps)),
            QVariant::fromValue(QPoint(settings.fps.num, settings.fps.den)));
        fpsIndex = m_fps->count() - 1;
    }
    m_fps->setCurrentIndex(fpsIndex);
    m_playbackFps->setItemText(0, m_fps->currentText());
    const int process = m_retimeProcess->findData(int(settings.retimeProcess));
    m_retimeProcess->setCurrentIndex(std::max(0, process));
    m_toneMap->setCurrentIndex(settings.toneMap.agx ? 1 : 0);
    m_agxLook->setCurrentIndex(std::max(0, m_agxLook->findData(int(settings.toneMap.look))));
    m_agxLook->setEnabled(settings.toneMap.agx);
    const cm::ColorManagement& colors = settings.colorManagement;
    m_colorScience->setCurrentIndex(colors.managed ? 1 : 0);
    m_timelineSpace->setCurrentIndex(std::max(0, m_timelineSpace->findData(colors.timeline)));
    m_outputSpace->setCurrentIndex(std::max(0, m_outputSpace->findData(colors.output)));
    m_spaceToneMapping->setChecked(colors.toneMapping);
    m_timelineStart->setText(timecode::format(settings.timelineStart, settings.fps));
    m_stdVideo->setCurrentIndex(std::max(0, m_stdVideo->findData(settings.stdVideoTransition)));
    m_stdAudio->setCurrentIndex(std::max(0, m_stdAudio->findData(settings.stdAudioTransition)));
    m_stdFrames->setValue(int(std::max<int64_t>(1, settings.stdTransitionFrames)));
    updateWarning();
}

void ProjectSettingsDialog::bindResolutionPresets(
    QComboBox* presets, QSpinBox* width, QSpinBox* height)
{
    {
        const QSignalBlocker block(presets);
        presets->clear();
        for (const ResolutionPreset& preset : kPresets)
            presets->addItem(tr(preset.label), QSize(preset.width, preset.height));
        presets->addItem(tr("Custom"));
    }
    auto apply = [width, height](int index) {
        const bool custom = index < 0 || index >= kCustomPreset;
        width->setEnabled(custom);
        height->setEnabled(custom);
        if (!custom) {
            width->setValue(kPresets[index].width);
            height->setValue(kPresets[index].height);
        }
    };
    QObject::connect(presets, &QComboBox::currentIndexChanged, presets, apply);
    selectResolutionPreset(presets, width->value(), height->value());
    apply(presets->currentIndex());
}

void ProjectSettingsDialog::selectResolutionPreset(QComboBox* presets, int width, int height)
{
    int index = kCustomPreset;
    for (int i = 0; i < kCustomPreset; ++i) {
        if (kPresets[i].width == width && kPresets[i].height == height)
            index = i;
    }
    presets->setCurrentIndex(index); // the spin boxes' lock follows the index
}

bool ProjectSettingsDialog::followersHaveClips() const
{
    for (const quint64 uid : m_project->timelineUids()) {
        const auto data = m_project->timelineData(uid);
        if (data && data->useProjectSettings && data->duration() > 0)
            return true;
    }
    return false;
}

void ProjectSettingsDialog::updateWarning()
{
    // A timeline that follows the project and has clips is converted when the frame rate
    // changes: clips, markers and keyframes stay at the same time (spec 25.13). Said in plain
    // text under the box, not only in a tool tip.
    const QPoint rate = m_fps->currentData().toPoint();
    const bool changes
        = followersHaveClips() && (Rational {rate.x(), rate.y()}) != m_project->settings().fps;
    m_warning->setText(changes
            ? tr("Timelines that use the project settings and have clips are converted to the "
                 "new frame rate: clips, markers and effects stay at the same time and the "
                 "keyframes are re-timed (a clip edge can move by up to half a frame). You are "
                 "asked before it happens, and Undo takes it back.")
            : QString());
    m_warning->setVisible(changes);
    QString fpsTip = tr("How many frames per second the timelines of this project play at. "
                        "Choose the rate your footage and your delivery use.");
    if (followersHaveClips())
        fpsTip += QLatin1Char(' ')
            + tr("Timelines with clips are converted when the frame rate changes.");
    m_fps->setToolTip(fpsTip);
}

bool ProjectSettingsDialog::confirmFrameRateChange()
{
    const ProjectSettings wanted = settings();
    const ProjectSettings current = m_project->settings();
    if (wanted.fps == current.fps || !followersHaveClips())
        return true;
    return QMessageBox::question(this, tr("Change Frame Rate"),
               tr("Change the project frame rate from %1 to %2 fps?\n\nThe timelines that use "
                  "the project settings are converted: clips, markers and effects stay at the "
                  "same time and the keyframes are re-timed. A clip edge can move by up to "
                  "half a frame. You can undo this.")
                   .arg(QString::number(current.fps.toDouble(), 'g', 5),
                       QString::number(wanted.fps.toDouble(), 'g', 5)),
               QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes)
        == QMessageBox::Yes;
}

bool ProjectSettingsDialog::storageIsSingle() const
{
    switch (m_project->storageRequest()) {
    case Project::StorageRequest::Linked:
        return false;
    case Project::StorageRequest::SingleFile:
        return true;
    case Project::StorageRequest::None:
        break;
    }
    return currentStorageIsSingle();
}

QString ProjectSettingsDialog::storageName() const
{
    return m_storage->currentData().toBool() ? QStringLiteral("single") : QStringLiteral("linked");
}

bool ProjectSettingsDialog::currentStorageIsSingle() const
{
    const QString path = m_project->filePath();
    return path.isEmpty() ? NewProjectDialog::preferredKindId() == QLatin1String(pack::kContainerSuffix)
                          : pack::isContainerFile(path);
}

void ProjectSettingsDialog::apply()
{
    const bool wantSingle = m_storage->currentData().toBool();
    m_project->setStorageRequest(wantSingle == currentStorageIsSingle()
            ? Project::StorageRequest::None
            : (wantSingle ? Project::StorageRequest::SingleFile : Project::StorageRequest::Linked));
    ProjectSettings wanted = settings();
    if (wanted.fps != m_project->settings().fps && followersHaveClips()) {
        // Convert the content and change the settings as one undo step.
        m_project->beginEdit(tr("Project Settings"));
        const bool startTyped = wanted.timelineStart != m_project->settings().timelineStart;
        m_project->convertProjectFrameRate(wanted.fps);
        if (!startTyped)
            wanted.timelineStart = m_project->settings().timelineStart;
        m_project->setSettings(wanted);
        m_project->endEdit();
    } else {
        m_project->setSettings(wanted);
    }
    m_project->setCacheSettings(cacheSettings());
    if (m_autosave->value() != prefs::autosaveMinutes()) {
        prefs::setAutosaveMinutes(m_autosave->value());
        emit preferencesChanged();
    }
}

void ProjectSettingsDialog::accept()
{
    if (!confirmFrameRateChange())
        return;
    apply();
    QDialog::accept();
}

} // namespace kk
