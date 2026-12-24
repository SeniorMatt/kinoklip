// SPDX-License-Identifier: GPL-3.0-or-later
// RenderSettingsPanel — widgets <-> ExportSettings, laid out like Resolve's Render Settings.
#include "ui/deliver/RenderSettingsPanel.h"

#include "export/VideoEncoder.h"
#include "ui/deliver/EncoderTuningBox.h"

#include "core/Project.h"
#include "core/Timeline.h"
#include "export/ExportPresets.h"
#include "platform/FileDialogs.h"
#include "ui/common/AppContext.h"
#include "ui/common/Icons.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelInfo.h"
#include "ui/common/PanelSplitter.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/VimRowOps.h"
#include "ui/deliver/DeliverWidgets.h"
#include "ui/deliver/RenderPresetRow.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/UiFonts.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QAction>
#include <QActionGroup>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

/// Resolution choices of the Video tab: {width, height, label}; 0x0 = timeline, -1 = custom.
struct ResolutionChoice
{
    int width;
    int height;
    const char* label;
};
constexpr ResolutionChoice kResolutions[] = {
    {0, 0, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "Match timeline")},
    {3840, 2160, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "3840 x 2160 Ultra HD")},
    {2560, 1440, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "2560 x 1440 QHD")},
    {1920, 1080, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "1920 x 1080 HD")},
    {1280, 720, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "1280 x 720 HD")},
    {1080, 1920, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "1080 x 1920 Vertical HD")},
    {1080, 1080, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "1080 x 1080 Square")},
    {960, 540, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "960 x 540")},
    {640, 360, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "640 x 360")},
    {-1, -1, QT_TRANSLATE_NOOP("kk::RenderSettingsPanel", "Custom")},
};
constexpr int kCustomResolution = int(std::size(kResolutions)) - 1;

constexpr int kAudioBitrates[] = {96, 128, 160, 192, 256, 320};
constexpr int kMaxBitrateKbps = 800000; ///< spin box limit (800 Mb/s)
constexpr int kMaxKeyframeInterval = 1000; ///< frames
constexpr int kDefaultKeyframeInterval = 50; ///< shown when switching to "Every"
/// Constant-quality values of the levels Best / High / Medium / Low per codec (lower =
/// better for every codec here). Chosen so the built-in presets land on named levels
/// (YouTube H.264 18 = High, H.265 24 = High, AV1 / VP9 32 = High, JPEG 2 = Best).
struct QualityLevels
{
    const char* codec;
    int values[4];
};
constexpr QualityLevels kQualityLevels[] = {
    {"h264", {16, 18, 23, 28}},
    {"hevc", {20, 24, 28, 32}},
    {"av1", {24, 32, 38, 45}},
    {"vp9", {24, 32, 38, 45}},
    {"mjpeg", {2, 4, 8, 15}},
};
/// Codecs not in the table: offsets from the codec's default value.
constexpr int kQualityOffsets[] = {-4, 0, 4, 9};

/// The encoder's quality number is the one other programs call CRF (issue 86).
bool qualityIsCrf(const QString& codecId)
{
    return codecId == QLatin1String("h264") || codecId == QLatin1String("hevc")
        || codecId == QLatin1String("av1") || codecId == QLatin1String("vp9");
}

// QSettings keys of the file naming options (UI state of this panel, not export settings).
constexpr char kNameUsesTimelineKey[] = "deliver/fileNameUsesTimeline";
constexpr char kUseSubfolderKey[] = "deliver/useSubfolder";
constexpr char kSubfolderKey[] = "deliver/subfolder";
constexpr char kUniqueNamesKey[] = "deliver/uniqueFileNames";

bool hasHardwareEncoders(const QString& codec)
{
    return codec == QLatin1String("h264") || codec == QLatin1String("hevc")
        || codec == QLatin1String("av1") || codec == QLatin1String("vp9");
}

QString categoryIcon(const QString& category)
{
    if (category == QLatin1String("Audio"))
        return QStringLiteral("audio");
    if (category == QLatin1String("Images"))
        return QStringLiteral("image");
    if (category == QLatin1String("User"))
        return QStringLiteral("marker");
    return QStringLiteral("film");
}

QString categoryTitle(const QString& category)
{
    if (category == QLatin1String("Web"))
        return QCoreApplication::translate("kk::RenderSettingsPanel", "Web");
    if (category == QLatin1String("Master"))
        return QCoreApplication::translate("kk::RenderSettingsPanel", "Master");
    if (category == QLatin1String("Audio"))
        return QCoreApplication::translate("kk::RenderSettingsPanel", "Audio Only");
    if (category == QLatin1String("Images"))
        return QCoreApplication::translate("kk::RenderSettingsPanel", "Images");
    if (category == QLatin1String("User"))
        return QCoreApplication::translate("kk::RenderSettingsPanel", "User Presets");
    return category;
}

void selectData(QComboBox* combo, const QVariant& data)
{
    const int index = combo->findData(data);
    if (index >= 0)
        combo->setCurrentIndex(index);
}

constexpr int kFieldHeight = 20; ///< combo boxes, fields and spin boxes of the forms
constexpr int kFieldWidth = 200; ///< width of a field in the Video / Audio / File tabs
constexpr int kRowGap = 8; ///< between form rows
constexpr int kLabelWidth = 131; ///< label column of the tabs (right aligned)
constexpr int kLabelGap = 11; ///< between the labels and the fields
constexpr int kSideMargin = 10;
constexpr int kPanelTitleHeight = 24;
constexpr int kPresetBandHeight = 68; ///< 67 px and the line under it
constexpr int kHeaderLabelWidth = 79; ///< labels above the tabs (Preset, Filename, Location)
constexpr int kHeaderGap = 11;
constexpr int kRenderLabelWidth = 124; ///< "Render" ends 134 px from the left edge
constexpr int kHeaderFieldWidth = 253; ///< file name and location fields
constexpr int kFooterHeight = 51;

/// Shows @p text in @p edit from its start (a long folder path is not shown from its end).
void setFieldText(QLineEdit* edit, const QString& text)
{
    edit->setText(text);
    if (style::resolveLook() && !edit->hasFocus())
        edit->setCursorPosition(0);
}

/// A one-pixel line across a form, inset like Resolve's section separators.
class FormLine : public QWidget
{
public:
    /// @p above: px between the top of the widget and the line; @p below: under it.
    explicit FormLine(int above, int below, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_above(above)
    {
        setFixedHeight(above + 1 + below);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.fillRect(QRect(0, m_above, width(), 1), schemeColors().chromeSeparator);
    }

private:
    int m_above;
};

/// Gives a field widget the height (and, for boxes and fields, the width) of Resolve's fields.
void sizeField(QWidget* field, bool capWidth)
{
    if (!style::resolveLook())
        return;
    if (qobject_cast<QComboBox*>(field) || qobject_cast<QLineEdit*>(field)
        || qobject_cast<QAbstractSpinBox*>(field)) {
        field->setFixedHeight(kFieldHeight);
        if (capWidth && field->maximumWidth() > kFieldWidth)
            field->setMaximumWidth(kFieldWidth);
    }
}

/// The header's label column: kHeaderLabelWidth, wider for a translation with longer words
/// (spec 380.2). The texts are the ones given to addField, already translated.
int headerLabelWidth(const QFont& font, std::initializer_list<QString> texts)
{
    int width = kHeaderLabelWidth;
    for (const QString& text : texts)
        width = std::max(width, QFontMetrics(font).horizontalAdvance(text) + 2);
    return std::min(width, kLabelWidth);
}

QString fileNameTip()
{
    return RenderSettingsPanel::tr("The name of the rendered file. %{Project}, %{Timeline}, "
                                   "%{Date} and %{Time} are filled in when the job is queued.");
}

/// A form with the spacing scale and labels in one aligned column.
QFormLayout* makeForm(QWidget* page)
{
    auto* form = new QFormLayout(page);
    if (style::resolveLook()) {
        form->setContentsMargins(kSideMargin, 16, kSideMargin + 1, 14);
        form->setHorizontalSpacing(kLabelGap);
        form->setVerticalSpacing(kRowGap);
    } else {
        form->setContentsMargins(
            metrics::kSpaceM, metrics::kSpaceM, metrics::kSpaceM, metrics::kSpaceM);
        form->setHorizontalSpacing(metrics::kSpaceM);
        form->setVerticalSpacing(metrics::kSpaceS + metrics::kSpaceXs);
    }
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setRowWrapPolicy(QFormLayout::DontWrapRows);
    return form;
}

/// A row with a dim, right-aligned label of @p labelWidth px (empty text: just the gap).
void addField(QFormLayout* form, const QString& text, QWidget* field, int labelWidth = kLabelWidth,
    bool capWidth = true)
{
    if (!style::resolveLook()) {
        form->addRow(text, field);
        return;
    }
    auto* label = new QLabel(text);
    label->setFixedWidth(labelWidth);
    label->setWordWrap(true); // a long translation takes a second line, it is not cut
    label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    deliver::dimLabel(label);
    sizeField(field, capWidth);
    form->addRow(label, field);
}

/// Adds a separator line row to @p form and remembers it in @p lines.
void addLine(QFormLayout* form, QList<QWidget*>& lines)
{
    if (!style::resolveLook())
        return; // the classic forms have no separator lines
    // The row spacing (8 px) comes on top: the first line sits closer under "Export Video".
    auto* line = lines.isEmpty() ? new FormLine(0, 4) : new FormLine(5, 5);
    lines << line;
    form->addRow(line);
}

/// There is no horizontal scroll bar, so the area asks for the full width of its page: with a
/// large interface font the fields were cut off at the right.
class FormScrollArea : public QScrollArea
{
public:
    QSize minimumSizeHint() const override
    {
        QSize hint = QScrollArea::minimumSizeHint();
        if (widget())
            hint.setWidth(widget()->minimumSizeHint().width()
                + verticalScrollBar()->sizeHint().width() + 2 * frameWidth());
        return hint;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == widget() && event->type() == QEvent::LayoutRequest)
            updateGeometry();
        return QScrollArea::eventFilter(watched, event);
    }
};

/// Tab pages scroll vertically on small screens (1366x768) instead of squeezing rows.
QWidget* scrollable(QWidget* page)
{
    auto* scroll = new FormScrollArea;
    scroll->setWidget(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    return scroll;
}

/// A row of widgets for a form field (no extra margins).
QWidget* row(std::initializer_list<QWidget*> widgets, bool stretch = true)
{
    auto* w = new QWidget;
    auto* layout = new QHBoxLayout(w);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(metrics::kSpaceS);
    for (QWidget* child : widgets)
        layout->addWidget(child);
    if (stretch)
        layout->addStretch(1);
    return w;
}

/// A combo that shows a fixed value the engine does not let the user change yet.
QComboBox* fixedCombo(const QString& value, const QString& why)
{
    auto* combo = new QComboBox;
    combo->addItem(value);
    combo->setEnabled(false);
    combo->setToolTip(why);
    return combo;
}

} // namespace

int RenderSettingsPanel::qualityValue(const QString& codecId, QualityLevel level)
{
    const VideoCodecInfo* codec = findVideoCodec(codecId);
    if (!codec || !codec->hasQuality || level == QualityLevel::Custom)
        return -1;
    int value = codec->qualityDefault + kQualityOffsets[int(level)];
    for (const QualityLevels& levels : kQualityLevels) {
        if (codecId == QLatin1String(levels.codec))
            value = levels.values[int(level)];
    }
    return std::clamp(value, codec->qualityMin, codec->qualityMax);
}

void RenderSettingsPanel::buildClassicPresetRow(QVBoxLayout* layout)
{
    // Either a labelled drop-down (the default, #63) or Resolve's tiles across the top; the
    // preference "deliver/presetStyle" and the right-click menu choose.
    m_presetRow = new RenderPresetRow;
    connect(m_presetRow, &RenderPresetRow::presetClicked, this, &RenderSettingsPanel::applyPreset);
    auto* presetBox = new QWidget;
    presetBox->setObjectName(QStringLiteral("RenderPresetBox"));
    m_presetStyleBox = presetBox;
    auto* presetLayout = new QVBoxLayout(presetBox);
    presetLayout->setContentsMargins(
        metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS);
    presetLayout->setSpacing(metrics::kSpaceS);

    m_presetComboBox = new QWidget;
    m_presetComboBox->setObjectName(QStringLiteral("RenderPresetComboBox"));
    auto* comboLayout = new QHBoxLayout(m_presetComboBox);
    comboLayout->setContentsMargins(0, 0, 0, 0);
    auto* comboLabel = new QLabel(tr("Preset:"));
    m_presetCombo = new QComboBox;
    m_presetCombo->setObjectName(QStringLiteral("RenderPresetCombo"));
    m_presetCombo->setModel(new QStandardItemModel(m_presetCombo));
    m_presetCombo->setPlaceholderText(tr("Custom Export"));
    m_presetCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_presetCombo->setMinimumContentsLength(12);
    m_presetCombo->setToolTip(tr("Choose a render preset. Right-click to show the presets as tiles."));
    comboLabel->setBuddy(m_presetCombo);
    comboLayout->addWidget(comboLabel);
    comboLayout->addWidget(m_presetCombo, 1);
    connect(m_presetCombo, &QComboBox::activated, this, [this](int index) {
        const QString id = m_presetCombo->itemData(index).toString();
        if (!id.isEmpty())
            applyPreset(id);
    });
    presetLayout->addWidget(m_presetComboBox);
    presetLayout->addWidget(m_presetRow);

    // Right-click on the preset area: Render Presets As > Tiles / Drop-down.
    m_styleMenu = new QMenu(this);
    m_styleMenu->setObjectName(QStringLiteral("RenderPresetStyleMenu"));
    auto* group = new QActionGroup(m_styleMenu);
    m_styleDropDown = m_styleMenu->addAction(tr("Drop-down"));
    m_styleTiles = m_styleMenu->addAction(tr("Tiles"));
    for (QAction* a : {m_styleDropDown, m_styleTiles}) {
        a->setCheckable(true);
        group->addAction(a);
    }
    m_styleDropDown->setObjectName(QStringLiteral("RenderPresetsAsDropDown"));
    m_styleTiles->setObjectName(QStringLiteral("RenderPresetsAsTiles"));
    connect(m_styleDropDown, &QAction::triggered, this, [this] { setPresetsAsTiles(false); });
    connect(m_styleTiles, &QAction::triggered, this, [this] { setPresetsAsTiles(true); });
    for (QWidget* w : {presetBox, static_cast<QWidget*>(m_presetCombo)}) {
        w->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(w, &QWidget::customContextMenuRequested, this,
            [this, w](const QPoint& pos) { m_styleMenu->popup(w->mapToGlobal(pos)); });
    }
    setPresetsAsTiles(presetsAsTiles());
    layout->addWidget(presetBox);
}

void RenderSettingsPanel::buildResolvePresetBand(QVBoxLayout* layout)
{
    // The preset button opens the list (Resolve: one button, a menu under it).
    // The tile row stays as the data holder of the list (tests and screenshots click its tiles).
    m_presetRow = new RenderPresetRow(this);
    m_presetRow->hide();
    connect(m_presetRow, &RenderPresetRow::presetClicked, this, &RenderSettingsPanel::applyPreset);
    auto* presetBand = new deliver::Band(deliver::Band::Fill::Title);
    presetBand->setObjectName(QStringLiteral("RenderPresetBox"));
    presetBand->setLines(false, true);
    presetBand->setFixedHeight(kPresetBandHeight);
    auto* presetLayout = new QHBoxLayout(presetBand);
    presetLayout->setContentsMargins(kSideMargin, 14, 0, 15);
    presetLayout->setSpacing(kHeaderGap);
    auto* presetLabel = new QLabel(tr("Preset"));
    presetLabel->setFixedWidth(
        headerLabelWidth(font(), {tr("Preset"), tr("Filename"), tr("Location")}));
    presetLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    deliver::dimLabel(presetLabel);
    m_presetButton = new deliver::PresetButton;
    m_presetButton->setObjectName(QStringLiteral("RenderPresetButton"));
    m_presetButton->setIcon(icon(QStringLiteral("render_presets")));
    m_presetButton->setToolTip(tr("Choose a render preset"));
    m_presetMenu = new QMenu(m_presetButton);
    m_presetMenu->setObjectName(QStringLiteral("RenderPresetMenu"));
    connect(m_presetButton, &QAbstractButton::clicked, this, [this] {
        m_presetMenu->setMinimumWidth(m_presetButton->width());
        m_presetMenu->popup(m_presetButton->mapToGlobal(QPoint(0, m_presetButton->height() + 2)));
    });
    presetLayout->addWidget(presetLabel);
    presetLayout->addWidget(m_presetButton);
    presetLayout->addStretch(1);
    layout->addWidget(presetBand);
}

RenderSettingsPanel::RenderSettingsPanel(AppContext& ctx, ExportPresets* presets, QWidget* parent)
    : PanelFrame(tr("Render Settings"), parent)
    , m_ctx(ctx)
    , m_presets(presets)
{
    markVimForm(this);
    PanelSplitter::setUsableWidth(this, 360); // the label column and a field
    setPanelInfo(this, tr("Render Settings"),
        tr("Preset, file name and location, video, audio and file options and render range of the "
           "export; Add to Render Queue is here."));
    setPanelKey(QStringLiteral("render_settings")); // in-app help: panel:render_settings
    const bool r21 = style::resolveLook();
    if (r21)
        setTitleHeightOverride(kPanelTitleHeight);
    auto* body = new QWidget;
    // Resolve's form text is a mid grey; only titles and values are white.
    const auto dimBody = [body] {
        QPalette pal = QApplication::palette(body);
        const QColor dim = deliver::labelColor();
        for (QPalette::ColorRole role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) {
            pal.setColor(QPalette::Active, role, dim);
            pal.setColor(QPalette::Inactive, role, dim);
        }
        body->setPalette(pal);
    };
    if (r21) {
        dimBody();
        connect(SchemeColorsNotifier::instance(), &SchemeColorsNotifier::changed, body, dimBody);
    }
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, r21 ? 0 : metrics::kSpaceM);
    layout->setSpacing(0);

    if (r21)
        buildResolvePresetBand(layout);
    else
        buildClassicPresetRow(layout);

    auto* presetMenuButton = new QToolButton;
    presetMenuButton->setIcon(themeIcon(QStringLiteral("overflow-menu")));
    presetMenuButton->setToolTip(tr("Preset options: save or delete user presets"));
    presetMenuButton->setPopupMode(QToolButton::InstantPopup);
    presetMenuButton->setAutoRaise(true);
    presetMenuButton->setFocusPolicy(Qt::NoFocus);
    auto* menu = new QMenu(presetMenuButton);
    if (m_styleMenu) {
        auto* asMenu = menu->addMenu(tr("Render Presets As"));
        asMenu->setObjectName(QStringLiteral("RenderPresetStyleSubMenu"));
        connect(asMenu, &QMenu::aboutToShow, this, [this, asMenu] {
            asMenu->clear();
            asMenu->addAction(m_styleDropDown);
            asMenu->addAction(m_styleTiles);
        });
    }
    auto* listMenu = menu->addMenu(tr("Presets"));
    listMenu->setObjectName(QStringLiteral("RenderPresetListMenu"));
    connect(listMenu, &QMenu::aboutToShow, this, [this, listMenu] { m_presetRow->populateMenu(listMenu); });
    menu->addSeparator();
    menu->addAction(tr("Save as New Preset…"), this, &RenderSettingsPanel::savePreset);
    menu->addAction(tr("Delete Selected User Preset"), this, &RenderSettingsPanel::deletePreset);
    presetMenuButton->setMenu(menu);
    addTitleBarWidget(presetMenuButton);

    layout->addWidget(buildHeader());

    if (r21) {
        // ---- Tabs: the three-part strip drives the pages (the tab widget's own bar is hidden) ----
        m_tabs = new QTabWidget;
        m_tabs->setDocumentMode(true);
        m_tabs->addTab(scrollable(buildVideoTab()), tr("Video"));
        m_tabs->addTab(scrollable(buildAudioTab()), tr("Audio"));
        m_tabs->addTab(scrollable(buildFileTab()), tr("File"));
        m_tabs->tabBar()->hide();
        m_tabStrip = new deliver::SegmentedTabs({tr("Video"), tr("Audio"), tr("File")});
        m_tabStrip->setObjectName(QStringLiteral("RenderTabStrip"));
        connect(m_tabStrip, &deliver::SegmentedTabs::currentChanged, m_tabs,
            &QTabWidget::setCurrentIndex);
        connect(m_tabs, &QTabWidget::currentChanged, m_tabStrip,
            &deliver::SegmentedTabs::setCurrentIndex);
        auto* stripRow = new QHBoxLayout;
        stripRow->setContentsMargins(0, 13, 0, 0);
        stripRow->addStretch(1);
        stripRow->addWidget(m_tabStrip);
        stripRow->addStretch(1);
        layout->addLayout(stripRow);
        layout->addWidget(m_tabs, 1);

        // ---- Footer: estimated size and the queue button ----
        auto* footer = new deliver::Band(deliver::Band::Fill::Panel);
        footer->setObjectName(QStringLiteral("RenderFooter"));
        footer->setLines(true, false);
        footer->setFixedHeight(kFooterHeight);
        auto* bottom = new QHBoxLayout(footer);
        bottom->setContentsMargins(20, 13, 16, 13);
        bottom->setSpacing(10);
        auto* sizeLabel = new QLabel(tr("Estimated File Size"));
        deliver::dimLabel(sizeLabel);
        m_sizeEstimate = new QLabel;
        m_sizeEstimate->setObjectName(QStringLiteral("RenderEstimatedSize"));
        {
            QPalette pal = m_sizeEstimate->palette();
            pal.setColor(QPalette::WindowText, schemeColors().text.lighter(135));
            m_sizeEstimate->setPalette(pal);
        }
        bottom->addWidget(sizeLabel);
        bottom->addWidget(m_sizeEstimate);
        bottom->addStretch(1);
        m_cancelEdit = new deliver::PillButton(tr("Cancel"));
        m_cancelEdit->setObjectName(QStringLiteral("RenderCancelEdit"));
        m_cancelEdit->setToolTip(tr("Stop editing the job and keep it as it was"));
        m_cancelEdit->hide();
        bottom->addWidget(m_cancelEdit);
        m_addButton = new deliver::PillButton(tr("Add to Render Queue"));
        m_addButton->setObjectName(QStringLiteral("RenderAddToQueue"));
        m_addButton->setFixedWidth(std::max(172, m_addButton->sizeHint().width() - 12));
        m_addButton->setDefault(true);
        bottom->addWidget(m_addButton);
        layout->addWidget(footer);

        // ---- Range: the combo lives in the page's timeline bar (rangeCombo()) ----
        m_range = new QComboBox;
        m_range->setObjectName(QStringLiteral("RenderRange"));
        m_range->addItem(tr("Entire Timeline"), int(RangeMode::Entire));
        m_range->addItem(tr("In/Out Range"), int(RangeMode::InOut));
        m_range->setToolTip(tr("Part of the timeline to render"));
        m_range->setParent(this);
        m_range->hide();
    } else {
        // ---- Tabs ----
        m_tabs = new QTabWidget;
        m_tabs->setDocumentMode(true);
        m_tabs->addTab(scrollable(buildVideoTab()), tr("Video"));
        m_tabs->addTab(scrollable(buildAudioTab()), tr("Audio"));
        m_tabs->addTab(scrollable(buildFileTab()), tr("File"));
        layout->addWidget(m_tabs, 1);

        // ---- Range + queue ----
        auto* bottom = new QHBoxLayout;
        bottom->setContentsMargins(metrics::kSpaceM, metrics::kSpaceM, metrics::kSpaceM, 0);
        bottom->setSpacing(metrics::kSpaceM);
        m_range = new QComboBox;
        m_range->setObjectName(QStringLiteral("RenderRange"));
        m_range->addItem(tr("Entire Timeline"), int(RangeMode::Entire));
        m_range->addItem(tr("In/Out Range"), int(RangeMode::InOut));
        m_range->setToolTip(tr("Part of the timeline to render"));
        auto* rangeLabel = new QLabel(tr("Render"));
        rangeLabel->setBuddy(m_range);
        bottom->addWidget(rangeLabel);
        bottom->addWidget(m_range);
        bottom->addStretch(1);
        m_cancelEdit = new QPushButton(tr("Cancel"));
        m_cancelEdit->setObjectName(QStringLiteral("RenderCancelEdit"));
        m_cancelEdit->setToolTip(tr("Stop editing the job and keep it as it was"));
        m_cancelEdit->hide();
        bottom->addWidget(m_cancelEdit);
        m_addButton = new QPushButton(icon(QStringLiteral("add")), tr("Add to Render Queue"));
        m_addButton->setObjectName(QStringLiteral("RenderAddToQueue"));
        m_addButton->setDefault(true);
        bottom->addWidget(m_addButton);
        layout->addLayout(bottom);
    }
    connect(m_range, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    connect(m_addButton, &QPushButton::clicked, this, [this] {
        if (m_editingJob)
            emit updateJobRequested();
        else
            emit addToQueueRequested();
    });
    connect(m_cancelEdit, &QPushButton::clicked, this, &RenderSettingsPanel::cancelEditRequested);
    if (m_ctx.project && m_ctx.project->timeline()) {
        // The main bus format (Timeline Settings) decides the channel choices.
        connect(m_ctx.project->timeline(), &Timeline::changed, this, [this] {
            const cm::ColorManagement colors
                = m_ctx.project->timeline()->data().colorManagement;
            if (!m_updating && (busFormat() != m_lastBusFormat || colors != m_lastColors)) {
                m_lastColors = colors;
                setSettings(m_settings);
            }
        });
    }
    if (r21 && m_ctx.project && m_ctx.project->timeline()) {
        connect(m_ctx.project->timeline(), &Timeline::changed, this,
            &RenderSettingsPanel::updateSizeEstimate);
    }

    setContentWidget(body);
    rebuildPresetRow();

    setDefaultOutput(QString(), QString());
    // Start like Resolve's Custom Export: the YouTube preset's codec and quality, at the
    // timeline's own size (owner: Match timeline is the default, not 1920 x 1080).
    ExportSettings start = settings();
    m_presets->apply(QStringLiteral("youtube_1080p"), start);
    start.video.width = 0;
    start.video.height = 0;
    setSettings(start);
    m_presetId.clear();
    setCurrentPreset(QString());
    setPresetName(tr("Custom Export"));
}

QWidget* RenderSettingsPanel::buildHeader()
{
    return style::resolveLook() ? buildResolveHeader() : buildClassicHeader();
}

QWidget* RenderSettingsPanel::buildClassicHeader()
{
    auto* header = new QWidget;
    auto* form = makeForm(header);
    m_presetName = new QLabel;
    m_presetName->setObjectName(QStringLiteral("RenderPresetName"));
    const QFont bold = uifonts::font(uifonts::Role::PanelTitle, m_presetName->font());
    m_presetName->setFont(bold);
    form->addRow(m_presetName);

    m_fileName = new QLineEdit;
    m_fileName->setObjectName(QStringLiteral("RenderFileName"));
    m_fileName->setToolTip(fileNameTip());
    form->addRow(tr("Filename"), m_fileName);
    m_location = new QLineEdit;
    m_location->setObjectName(QStringLiteral("RenderLocation"));
    auto* browse = new QPushButton(tr("Browse"));
    browse->setToolTip(tr("Choose the render location"));
    auto* locationRow = row({m_location, browse}, false);
    static_cast<QHBoxLayout*>(locationRow->layout())->setStretch(0, 1);
    form->addRow(tr("Location"), locationRow);
    connect(browse, &QPushButton::clicked, this, &RenderSettingsPanel::browseLocation);
    connect(m_fileName, &QLineEdit::textChanged, this, &RenderSettingsPanel::updateResultPath);
    connect(m_location, &QLineEdit::textChanged, this, &RenderSettingsPanel::updateResultPath);

    m_singleClip = new QRadioButton(tr("Single clip"));
    m_individualClips = new QRadioButton(tr("Individual clips"));
    m_individualClips->setObjectName(QStringLiteral("RenderIndividualClips"));
    m_singleClip->setChecked(true);
    m_individualClips->setToolTip(
        tr("Render every clip of the range to its own file in the Location folder"));
    form->addRow(tr("Render"), row({m_singleClip, m_individualClips}));
    m_clipNaming = new QComboBox;
    m_clipNaming->setObjectName(QStringLiteral("RenderClipNaming"));
    m_clipNaming->addItem(tr("Clip name"), int(ClipNaming::ClipName));
    m_clipNaming->addItem(tr("Source name"), int(ClipNaming::SourceName));
    m_clipNaming->addItem(tr("Number + clip name"), int(ClipNaming::NumberedClipName));
    m_clipNaming->setToolTip(tr("Where the file names of the clips come from"));
    form->addRow(tr("Filename uses"), m_clipNaming);
    m_clipHandles = new QSpinBox;
    m_clipHandles->setObjectName(QStringLiteral("RenderClipHandles"));
    m_clipHandles->setRange(0, 1000);
    m_clipHandles->setSuffix(tr(" frames"));
    m_clipHandles->setToolTip(tr("Extra frames rendered before and after every clip"));
    form->addRow(tr("Handles"), m_clipHandles);
    m_headerForm = form;
    connect(m_individualClips, &QRadioButton::toggled, this, [this] { refresh(); });
    connect(m_clipNaming, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    connect(m_clipHandles, &QSpinBox::valueChanged, this, [this] { refresh(); });
    return header;
}

QWidget* RenderSettingsPanel::buildResolveHeader()
{
    auto* header = new QWidget;
    auto* column = new QVBoxLayout(header);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);

    // ---- File name and location band ----
    auto* fileBand = new deliver::Band(deliver::Band::Fill::Panel);
    fileBand->setLines(false, true);
    auto* fileForm = new QFormLayout(fileBand);
    fileForm->setContentsMargins(kSideMargin, 10, 17, 14);
    fileForm->setHorizontalSpacing(kHeaderGap);
    fileForm->setVerticalSpacing(9);
    fileForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    fileForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_presetName = new QLabel(this); // the name of the shown preset (title bar and button)
    m_presetName->setObjectName(QStringLiteral("RenderPresetName"));
    m_presetName->hide();

    m_fileName = new QLineEdit;
    m_fileName->setObjectName(QStringLiteral("RenderFileName"));
    m_fileName->setToolTip(fileNameTip());
    m_fileName->setMaximumWidth(kHeaderFieldWidth);
    const int headerWidth
        = headerLabelWidth(font(), {tr("Preset"), tr("Filename"), tr("Location")});
    addField(fileForm, tr("Filename"), m_fileName, headerWidth, false);
    m_location = new QLineEdit;
    m_location->setObjectName(QStringLiteral("RenderLocation"));
    sizeField(m_location, false);
    m_location->setMaximumWidth(kHeaderFieldWidth);
    auto* browse = new deliver::PillButton(tr("Browse"));
    browse->setFixedSize(std::max(70, browse->sizeHint().width() - 16), 22);
    browse->setToolTip(tr("Choose the render location"));
    auto* locationRow = row({m_location, browse}, false);
    locationRow->layout()->setSpacing(kHeaderGap - 1);
    static_cast<QHBoxLayout*>(locationRow->layout())->setStretch(0, 1);
    addField(fileForm, tr("Location"), locationRow, headerWidth, false);
    connect(browse, &QPushButton::clicked, this, &RenderSettingsPanel::browseLocation);
    connect(m_fileName, &QLineEdit::textChanged, this, &RenderSettingsPanel::updateResultPath);
    connect(m_location, &QLineEdit::textChanged, this, &RenderSettingsPanel::updateResultPath);
    column->addWidget(fileBand);

    // ---- Render: single clip / individual clips ----
    auto* renderBand = new deliver::Band(deliver::Band::Fill::Panel);
    renderBand->setLines(false, true);
    auto* form = new QFormLayout(renderBand);
    form->setContentsMargins(kSideMargin, 14, 17, 15);
    form->setHorizontalSpacing(kHeaderGap + 2);
    form->setVerticalSpacing(kRowGap);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_singleClip = new QRadioButton(tr("Single clip"));
    m_individualClips = new QRadioButton(tr("Individual clips"));
    m_individualClips->setObjectName(QStringLiteral("RenderIndividualClips"));
    m_singleClip->setChecked(true);
    m_individualClips->setToolTip(
        tr("Render every clip of the range to its own file in the Location folder"));
    auto* radios = row({m_singleClip, m_individualClips});
    radios->layout()->setSpacing(14);
    radios->setFixedHeight(20);
    addField(form, tr("Render"), radios, kRenderLabelWidth, false);
    m_clipNaming = new QComboBox;
    m_clipNaming->setObjectName(QStringLiteral("RenderClipNaming"));
    m_clipNaming->addItem(tr("Clip name"), int(ClipNaming::ClipName));
    m_clipNaming->addItem(tr("Source name"), int(ClipNaming::SourceName));
    m_clipNaming->addItem(tr("Number + clip name"), int(ClipNaming::NumberedClipName));
    m_clipNaming->setToolTip(tr("Where the file names of the clips come from"));
    addField(form, tr("Filename uses"), m_clipNaming, kRenderLabelWidth);
    m_clipHandles = new QSpinBox;
    m_clipHandles->setObjectName(QStringLiteral("RenderClipHandles"));
    m_clipHandles->setRange(0, 1000);
    m_clipHandles->setSuffix(tr(" frames"));
    m_clipHandles->setToolTip(tr("Extra frames rendered before and after every clip"));
    addField(form, tr("Handles"), m_clipHandles, kRenderLabelWidth);
    m_headerForm = form;
    connect(m_individualClips, &QRadioButton::toggled, this, [this] { refresh(); });
    connect(m_clipNaming, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    connect(m_clipHandles, &QSpinBox::valueChanged, this, [this] { refresh(); });
    column->addWidget(renderBand);
    return header;
}

QWidget* RenderSettingsPanel::buildVideoTab()
{
    auto* page = new QWidget;
    m_videoForm = makeForm(page);

    m_videoEnabled = new QCheckBox(tr("Export Video"));
    m_videoForm->addRow(m_videoEnabled);
    addLine(m_videoForm, m_videoLines);
    m_format = new QComboBox;
    m_format->setObjectName(QStringLiteral("RenderFormat"));
    for (const ContainerInfo& c : exportContainers())
        m_format->addItem(c.name, c.id);
    addField(m_videoForm, tr("Format"), m_format);
    m_codec = new QComboBox;
    m_codec->setObjectName(QStringLiteral("RenderCodec"));
    addField(m_videoForm, tr("Codec"), m_codec);
    m_encoder = new QComboBox;
    m_encoder->setObjectName(QStringLiteral("RenderEncoder"));
#ifdef Q_OS_MACOS
    for (EncoderBackend b :
        {EncoderBackend::Auto, EncoderBackend::Software, EncoderBackend::VideoToolbox}) {
        m_encoder->addItem(encoderBackendName(b), int(b));
    }
#else
    for (EncoderBackend b : {EncoderBackend::Auto, EncoderBackend::Software, EncoderBackend::Nvenc,
             EncoderBackend::Vaapi, EncoderBackend::Qsv}) {
        m_encoder->addItem(encoderBackendName(b), int(b));
    }
#endif
#ifdef Q_OS_WIN
    for (EncoderBackend b : {EncoderBackend::Amf, EncoderBackend::Mf})
        m_encoder->addItem(encoderBackendName(b), int(b));
#endif
    m_encoder->setToolTip(
        tr("Hardware encoders are tested when the first render starts, or when you press "
           "Test Hardware Encoders. If the chosen one fails, the render falls back to the "
           "software encoder."));
    addField(m_videoForm, tr("Encoder"), m_encoder);
    m_hwTest = new QPushButton(tr("Test Hardware Encoders"));
    m_hwTest->setObjectName(QStringLiteral("RenderTestHardware"));
    if (style::resolveLook()) {
        m_hwTest->setFixedHeight(kFieldHeight);
        m_hwTest->setMaximumWidth(std::max(kFieldWidth, m_hwTest->sizeHint().width()));
    }
    m_hwTest->setToolTip(tr("Tries every hardware encoder again in a separate process, so a "
                            "faulty graphics driver cannot take Kinoklip down."));
    connect(m_hwTest, &QPushButton::clicked, this, &RenderSettingsPanel::testHardwareRequested);
    addField(m_videoForm, QString(), m_hwTest);
    m_hwNote = new QLabel;
    m_hwNote->setObjectName(QStringLiteral("RenderHardwareNote"));
    m_hwNote->setWordWrap(true);
    addField(m_videoForm, QString(), m_hwNote);
    m_bitDepthNote = new QLabel(tr("This codec writes 8-bit video: PQ and HLG will show banding. "
                                   "Use H.265, AV1 or ProRes."));
    m_bitDepthNote->setObjectName(QStringLiteral("RenderBitDepthNote"));
    m_bitDepthNote->setWordWrap(true);
    addField(m_videoForm, QString(), m_bitDepthNote);
    m_profile = new QComboBox;
    m_profile->setObjectName(QStringLiteral("RenderProfile"));
    addField(m_videoForm, tr("Encoding profile"), m_profile);

    addLine(m_videoForm, m_videoLines);
    m_resolution = new QComboBox;
    m_resolution->setObjectName(QStringLiteral("RenderResolution"));
    for (const ResolutionChoice& r : kResolutions)
        m_resolution->addItem(tr(r.label));
    addField(m_videoForm, tr("Resolution"), m_resolution);
    m_width = new QSpinBox;
    m_height = new QSpinBox;
    for (QSpinBox* spin : {m_width, m_height}) {
        if (style::resolveLook())
            spin->setFixedSize(65, kFieldHeight);
        spin->setRange(16, 16384);
        spin->setSingleStep(2);
    }
    m_sizeRow = row({m_width, new QLabel(QStringLiteral("x")), m_height});
    addField(m_videoForm, QString(), m_sizeRow);
    m_frameRate = fixedCombo(QString(),
        tr("Renders use the timeline frame rate (no retiming); change it in Project Settings."));
    m_frameRate->setObjectName(QStringLiteral("RenderFrameRate"));
    addField(m_videoForm, tr("Frame rate"), m_frameRate);

    // Quality: Resolve's "Automatic [level]" / "Restrict to [n] Kb/s".
    addLine(m_videoForm, m_videoLines);
    m_qualityAuto = new QRadioButton(tr("Automatic"));
    m_qualityRestrict = new QRadioButton(tr("Restrict to"));
    m_qualityRestrict->setObjectName(QStringLiteral("RenderQualityRestrict"));
    auto* qualityGroup = new QButtonGroup(this);
    qualityGroup->addButton(m_qualityAuto);
    qualityGroup->addButton(m_qualityRestrict);
    m_qualityLevel = new QComboBox;
    m_qualityLevel->setObjectName(QStringLiteral("RenderQualityLevel"));
    m_qualityLevel->addItem(tr("Best"), int(QualityLevel::Best));
    m_qualityLevel->addItem(tr("High"), int(QualityLevel::High));
    m_qualityLevel->addItem(tr("Medium"), int(QualityLevel::Medium));
    m_qualityLevel->addItem(tr("Low"), int(QualityLevel::Low));
    m_qualityLevel->addItem(tr("Custom"), int(QualityLevel::Custom));
    m_quality = new QSpinBox;
    m_quality->setObjectName(QStringLiteral("RenderQualityValue"));
    m_quality->setToolTip(tr("CRF / CQ / QP: lower values give better quality and bigger files."));
    m_bitrate = new QSpinBox;
    m_bitrate->setObjectName(QStringLiteral("RenderBitrate"));
    m_bitrate->setRange(100, kMaxBitrateKbps);
    m_bitrate->setSingleStep(1000);
    m_bitrate->setSuffix(tr(" Kb/s"));
    m_qualityBox = new QWidget;
    auto* qualityLayout = new QVBoxLayout(m_qualityBox);
    qualityLayout->setContentsMargins(0, 0, 0, 0);
    qualityLayout->setSpacing(metrics::kSpaceS);
    qualityLayout->addWidget(row({m_qualityAuto, m_qualityLevel, m_quality}));
    qualityLayout->addWidget(row({m_qualityRestrict, m_bitrate}));
    addField(m_videoForm, tr("Quality"), m_qualityBox);
    m_speed = new QComboBox;
    m_speed->addItem(tr("Faster"), QStringLiteral("fast"));
    m_speed->addItem(tr("Balanced"), QStringLiteral("medium"));
    m_speed->addItem(tr("Smaller file"), QStringLiteral("slow"));
    m_speed->setToolTip(tr("Encoder speed against compression efficiency"));
    addField(m_videoForm, tr("Encoder speed"), m_speed);

    m_keyframesAuto = new QRadioButton(tr("Automatic"));
    m_keyframesEvery = new QRadioButton(tr("Every"));
    m_keyframesEvery->setObjectName(QStringLiteral("RenderKeyframesEvery"));
    auto* keyframeGroup = new QButtonGroup(this);
    keyframeGroup->addButton(m_keyframesAuto);
    keyframeGroup->addButton(m_keyframesEvery);
    m_keyframeInterval = new QSpinBox;
    m_keyframeInterval->setObjectName(QStringLiteral("RenderKeyframeInterval"));
    m_keyframeInterval->setRange(1, kMaxKeyframeInterval);
    m_keyframeInterval->setValue(kDefaultKeyframeInterval);
    m_keyframeInterval->setSuffix(tr(" frames"));
    m_keyframesAuto->setToolTip(tr("One key frame every two seconds"));
    m_keyframeBox = row({m_keyframesAuto, m_keyframesEvery, m_keyframeInterval});
    addField(m_videoForm, tr("Key frames"), m_keyframeBox);
    m_frameReordering = new QCheckBox(tr("Frame reordering"));
    m_frameReordering->setObjectName(QStringLiteral("RenderFrameReordering"));
    m_frameReordering->setToolTip(
        tr("Allow B-frames. Turn off for files that some editing or streaming tools need to "
           "decode without reordering."));
    addField(m_videoForm, QString(), m_frameReordering);
    addLine(m_videoForm, m_videoLines);
    const QString levelsWhy
        = tr("YUV codecs are written with video levels (limited range), RGB and JPEG with full "
             "levels. Choosing the levels is coming in a later version.");
    m_dataLevels = fixedCombo(tr("Auto"), levelsWhy);
    addField(m_videoForm, tr("Data levels"), m_dataLevels);
    // Resolve's Color Space Tag / Gamma Tag. Rec.2020 with PQ or HLG is the HDR10 / HLG
    // delivery: 10-bit H.265 or AV1 only (the combos are greyed out with a reason otherwise).
    m_colorSpace = new QComboBox;
    m_colorSpace->setObjectName(QStringLiteral("RenderColorSpace"));
    m_colorSpace->addItem(tr("Rec.709"), colorSpaceTagId(ColorSpaceTag::Rec709));
    m_colorSpace->addItem(tr("Rec.2020"), colorSpaceTagId(ColorSpaceTag::Rec2020));
    addField(m_videoForm, tr("Color space tag"), m_colorSpace);
    m_gamma = new QComboBox;
    m_gamma->setObjectName(QStringLiteral("RenderGamma"));
    m_gamma->addItem(tr("Rec.709"), gammaTagId(GammaTag::Rec709));
    m_gamma->addItem(tr("ST 2084 (PQ)"), gammaTagId(GammaTag::Pq));
    m_gamma->addItem(tr("HLG"), gammaTagId(GammaTag::Hlg));
    addField(m_videoForm, tr("Gamma tag"), m_gamma);
    m_masterPrimaries = new QComboBox;
    m_masterPrimaries->setObjectName(QStringLiteral("RenderMasterPrimaries"));
    m_masterPrimaries->addItem(tr("P3-D65"), masterPrimariesId(MasterPrimaries::P3D65));
    m_masterPrimaries->addItem(tr("Rec.2020"), masterPrimariesId(MasterPrimaries::Rec2020));
    m_masterPrimaries->setToolTip(
        tr("The primaries of the mastering display (HDR10 metadata); P3-D65 for most grading monitors"));
    addField(m_videoForm, tr("Mastering display"), m_masterPrimaries);
    m_maxCll = new QSpinBox;
    m_maxCll->setObjectName(QStringLiteral("RenderMaxCll"));
    m_maxCll->setRange(0, 10000);
    m_maxCll->setSuffix(tr(" nits"));
    m_maxCll->setToolTip(tr("MaxCLL: the brightest pixel of the programme (HDR10 metadata)"));
    addField(m_videoForm, tr("MaxCLL"), m_maxCll);
    m_maxFall = new QSpinBox;
    m_maxFall->setObjectName(QStringLiteral("RenderMaxFall"));
    m_maxFall->setRange(0, 10000);
    m_maxFall->setSuffix(tr(" nits"));
    m_maxFall->setToolTip(
        tr("MaxFALL: the highest frame-average light level of the programme (HDR10 metadata)"));
    addField(m_videoForm, tr("MaxFALL"), m_maxFall);
    m_showTuning = new QCheckBox(tr("Advanced encoder settings"));
    m_showTuning->setObjectName(QStringLiteral("RenderShowTuning"));
    addField(m_videoForm, QString(), m_showTuning);
    m_tuning = new deliver::EncoderTuningBox;
    m_tuning->setObjectName(QStringLiteral("RenderTuning"));
    m_videoForm->addRow(m_tuning);
    connect(m_showTuning, &QCheckBox::toggled, this, [this] { updateVisibility(); });
    connect(m_tuning, &deliver::EncoderTuningBox::changed, this, [this] { refresh(); });
    m_alpha = new QCheckBox(tr("Export alpha"));
    m_alpha->setToolTip(tr("Keep transparency (ProRes 4444, PNG, TIFF, OpenEXR)"));
    addField(m_videoForm, QString(), m_alpha);

    if (style::resolveLook()) {
        // Resolve's Advanced Settings: render from proxy / optimized media instead of the camera
        // originals (off by default: export always uses the originals unless asked). Closed until
        // the heading is opened.
        m_advancedHeading = new deliver::SectionHeading(tr("Advanced Settings"), false);
        m_advancedHeading->setObjectName(QStringLiteral("RenderAdvancedHeading"));
        m_videoForm->addRow(m_advancedHeading);
        m_useProxies = new QCheckBox(tr("Use proxy media"));
        m_useProxies->setObjectName(QStringLiteral("RenderUseProxies"));
        m_useProxies->setToolTip(tr("Render from proxies where they exist (fast drafts). Off: "
                                    "always the camera originals."));
        addField(m_videoForm, QString(), m_useProxies);
        m_useOptimized = new QCheckBox(tr("Use optimized media"));
        m_useOptimized->setObjectName(QStringLiteral("RenderUseOptimized"));
        addField(m_videoForm, QString(), m_useOptimized);

        connect(m_advancedHeading, &deliver::SectionHeading::toggled, this, [this] { updateVisibility(); });
    } else {
        // Resolve's Advanced Settings: render from proxy / optimized media instead of the camera
        // originals (off by default: export always uses the originals unless asked).
        m_useProxies = new QCheckBox(tr("Use proxy media"));
        m_useProxies->setObjectName(QStringLiteral("RenderUseProxies"));
        m_useProxies->setToolTip(tr("Render from proxies where they exist (fast drafts). Off: "
                                    "always the camera originals."));
        m_videoForm->addRow(QString(), m_useProxies);
        m_useOptimized = new QCheckBox(tr("Use optimized media"));
        m_useOptimized->setObjectName(QStringLiteral("RenderUseOptimized"));
        m_videoForm->addRow(QString(), m_useOptimized);
    }

    auto changed = [this] { refresh(); };
    for (QAbstractButton* button : std::initializer_list<QAbstractButton*> {
             m_videoEnabled, m_alpha, m_qualityAuto, m_keyframesAuto, m_frameReordering}) {
        connect(button, &QAbstractButton::toggled, this, changed);
    }
    for (QComboBox* combo : {m_format, m_codec, m_encoder, m_profile, m_resolution, m_speed,
             m_colorSpace, m_gamma, m_masterPrimaries})
        connect(combo, &QComboBox::currentIndexChanged, this, changed);
    connect(m_qualityLevel, &QComboBox::currentIndexChanged, this, [this] {
        // A named level writes its value into the spin box (the value is what is stored).
        const auto level = QualityLevel(m_qualityLevel->currentData().toInt());
        const int value = qualityValue(m_settings.video.codec, level);
        if (!m_updating && value >= 0)
            m_quality->setValue(value);
        refresh();
    });
    for (QSpinBox* spin :
        {m_width, m_height, m_quality, m_bitrate, m_keyframeInterval, m_maxCll, m_maxFall})
        connect(spin, &QSpinBox::valueChanged, this, changed);
    return page;
}

QWidget* RenderSettingsPanel::buildAudioTab()
{
    auto* page = new QWidget;
    m_audioForm = makeForm(page);
    m_audioEnabled = new QCheckBox(tr("Export Audio"));
    m_audioForm->addRow(m_audioEnabled);
    m_audioCodec = new QComboBox;
    m_audioCodec->setObjectName(QStringLiteral("RenderAudioCodec"));
    addField(m_audioForm, tr("Codec"), m_audioCodec);
    m_sampleRate = new QComboBox;
    m_sampleRate->setObjectName(QStringLiteral("RenderSampleRate"));
    addField(m_audioForm, tr("Sample rate"), m_sampleRate);
    m_bitDepth = new QComboBox;
    m_bitDepth->setObjectName(QStringLiteral("RenderBitDepth"));
    m_bitDepth->addItem(tr("16"), 16);
    m_bitDepth->addItem(tr("24"), 24);
    addField(m_audioForm, tr("Bit depth"), m_bitDepth);
    m_channels = new QComboBox;
    m_channels->setObjectName(QStringLiteral("RenderChannels"));
    m_channels->addItem(tr("Stereo"), 0);
    m_channels->setEnabled(false);
    addField(m_audioForm, tr("Output channels"), m_channels);
    m_audioBitrate = new QComboBox;
    m_audioBitrate->setObjectName(QStringLiteral("RenderAudioBitrate"));
    for (int kbps : kAudioBitrates)
        m_audioBitrate->addItem(tr("%1 Kb/s").arg(kbps), kbps);
    addField(m_audioForm, tr("Bitrate"), m_audioBitrate);
    // Normalize audio to a loudness standard (spec 134).
    m_normalize = new QCheckBox(tr("Normalize audio to"));
    m_normalize->setObjectName(QStringLiteral("RenderNormalize"));
    m_normalize->setToolTip(tr("Measure the loudness of the whole mix first and raise or lower "
                               "it so the file reaches the target; the peaks are limited if "
                               "they would pass the true peak limit"));
    m_normalizeStandard = new QComboBox;
    m_normalizeStandard->setObjectName(QStringLiteral("RenderNormalizeStandard"));
    for (const loudness::Standard standard : loudness::standards())
        m_normalizeStandard->addItem(loudness::standardName(standard), int(standard));
    m_normalizeStandard->setToolTip(
        tr("The loudness standard to reach: EBU R128, ATSC A/85, YouTube / streaming, podcast "
           "or your own numbers (Custom)"));
    m_normalizeRow = row({m_normalize, m_normalizeStandard});
    m_audioForm->addRow(m_normalizeRow);
    m_normalizeLufs = new QDoubleSpinBox;
    m_normalizeLufs->setObjectName(QStringLiteral("RenderNormalizeTarget"));
    m_normalizeLufs->setRange(loudness::kMinTargetLufs, loudness::kMaxTargetLufs);
    m_normalizeLufs->setDecimals(1);
    m_normalizeLufs->setSingleStep(0.5);
    m_normalizeLufs->setSuffix(tr(" LUFS"));
    m_normalizeLufs->setToolTip(
        tr("Integrated loudness the file should reach (editable with Custom)"));
    addField(m_audioForm, tr("Loudness target"), m_normalizeLufs);
    m_normalizePeak = new QDoubleSpinBox;
    m_normalizePeak->setObjectName(QStringLiteral("RenderNormalizePeak"));
    m_normalizePeak->setRange(loudness::kMinCeilingDb, loudness::kMaxCeilingDb);
    m_normalizePeak->setDecimals(1);
    m_normalizePeak->setSingleStep(0.5);
    m_normalizePeak->setSuffix(tr(" dBTP"));
    m_normalizePeak->setToolTip(
        tr("True peak limit: peaks above it are limited (editable with Custom)"));
    addField(m_audioForm, tr("True peak limit"), m_normalizePeak);
    auto changed = [this] { refresh(); };
    connect(m_audioEnabled, &QCheckBox::toggled, this, changed);
    connect(m_channels, &QComboBox::currentIndexChanged, this, changed);
    connect(m_normalize, &QCheckBox::toggled, this, changed);
    for (QComboBox* combo :
        {m_audioCodec, m_audioBitrate, m_sampleRate, m_bitDepth, m_normalizeStandard})
        connect(combo, &QComboBox::currentIndexChanged, this, changed);
    for (QDoubleSpinBox* spin : {m_normalizeLufs, m_normalizePeak})
        connect(spin, &QDoubleSpinBox::valueChanged, this, changed);
    return page;
}

QWidget* RenderSettingsPanel::buildFileTab()
{
    auto* page = new QWidget;
    auto* form = makeForm(page);
    const QSettings settings;

    m_nameCustom = new QRadioButton(tr("Custom name"));
    m_nameTimeline = new QRadioButton(tr("Timeline name"));
    m_nameTimeline->setObjectName(QStringLiteral("RenderNameTimeline"));
    auto* nameGroup = new QButtonGroup(this);
    nameGroup->addButton(m_nameCustom);
    nameGroup->addButton(m_nameTimeline);
    (settings.value(QLatin1String(kNameUsesTimelineKey), false).toBool() ? m_nameTimeline
                                                                         : m_nameCustom)
        ->setChecked(true);
    auto* nameBox = new QWidget;
    auto* nameLayout = new QVBoxLayout(nameBox);
    nameLayout->setContentsMargins(0, 0, 0, 0);
    nameLayout->setSpacing(metrics::kSpaceS);
    nameLayout->addWidget(m_nameCustom);
    nameLayout->addWidget(m_nameTimeline);
    addField(form, tr("Filename uses"), nameBox);

    m_extension = new QLabel;
    m_extension->setObjectName(QStringLiteral("RenderExtension"));
    m_extension->setToolTip(tr("Set by the format on the Video tab"));
    addField(form, tr("File extension"), m_extension);

    m_useSubfolder = new QCheckBox(tr("Use subfolder"));
    m_useSubfolder->setObjectName(QStringLiteral("RenderUseSubfolder"));
    m_useSubfolder->setChecked(settings.value(QLatin1String(kUseSubfolderKey), false).toBool());
    m_subfolder = new QLineEdit(settings.value(QLatin1String(kSubfolderKey)).toString());
    m_subfolder->setObjectName(QStringLiteral("RenderSubfolder"));
    m_subfolder->setPlaceholderText(tr("Subfolder name"));
    m_subfolder->setEnabled(m_useSubfolder->isChecked());
    auto* subfolderRow = row({m_useSubfolder, m_subfolder}, false);
    static_cast<QHBoxLayout*>(subfolderRow->layout())->setStretch(1, 1);
    addField(form, tr("Render location"), subfolderRow);
    m_uniqueNames = new QCheckBox(tr("Use unique filenames"));
    m_uniqueNames->setObjectName(QStringLiteral("RenderUniqueNames"));
    m_uniqueNames->setToolTip(
        tr("Adds _1, _2, ... to the name instead of overwriting an existing file."));
    m_uniqueNames->setChecked(settings.value(QLatin1String(kUniqueNamesKey), false).toBool());
    addField(form, QString(), m_uniqueNames);
    m_chapters = new QCheckBox(tr("Chapters from markers"));
    m_chapters->setObjectName(QStringLiteral("RenderChapters"));
    m_chapters->setToolTip(tr("MP4, QuickTime, Matroska and WebM: every timeline marker in the "
                              "range starts a chapter with the marker's name."));
    addField(form, QString(), m_chapters);
    m_burnIn = new QCheckBox(tr("Data burn-in as in the project"));
    m_burnIn->setObjectName(QStringLiteral("RenderBurnIn"));
    m_burnIn->setToolTip(tr("Draws what Workspace > Data Burn-In switched on into the video. "
                            "Off: this job has none."));
    m_burnIn->setChecked(true);
    addField(form, QString(), m_burnIn);

    // Subtitle settings (Resolve's File tab): off by default; burn in, a separate file next
    // to the render, or a subtitle stream in the movie.
    m_fileForm = form;
    if (style::resolveLook()) {
        m_subtitleHeading = new deliver::SectionHeading(tr("Subtitle Settings"), true);
        m_subtitleHeading->setObjectName(QStringLiteral("RenderSubtitleHeading"));
        form->addRow(m_subtitleHeading);
        connect(m_subtitleHeading, &deliver::SectionHeading::toggled, this,
            [this] { updateVisibility(); });
    } else {
        auto* subtitleHeading = new QLabel(tr("Subtitle Settings"));
        const QFont headingFont = uifonts::font(uifonts::Role::PanelTitle, subtitleHeading->font());
        subtitleHeading->setFont(headingFont);
        form->addRow(subtitleHeading);
    }
    m_subtitleExport = new QCheckBox(tr("Export subtitle"));
    m_subtitleExport->setObjectName(QStringLiteral("RenderSubtitleExport"));
    m_subtitleExport->setToolTip(tr("Include the enabled subtitle tracks in the render"));
    addField(form, QString(), m_subtitleExport);
    m_subtitleMode = new QComboBox;
    m_subtitleMode->setObjectName(QStringLiteral("RenderSubtitleMode"));
    m_subtitleMode->addItem(tr("Burn into video"), int(SubtitleExportMode::BurnIn));
    m_subtitleMode->addItem(tr("As a separate file"), int(SubtitleExportMode::Sidecar));
    m_subtitleMode->addItem(tr("As embedded captions"), int(SubtitleExportMode::Embedded));
    addField(form, tr("Format"), m_subtitleMode);
    m_subtitleFormat = new QComboBox;
    m_subtitleFormat->setObjectName(QStringLiteral("RenderSubtitleFormat"));
    m_subtitleFormat->addItem(tr("SRT"), int(SubtitleFormat::Srt));
    m_subtitleFormat->addItem(tr("WebVTT"), int(SubtitleFormat::WebVtt));
    addField(form, tr("Export as"), m_subtitleFormat);
    m_subtitleCodec = new QComboBox;
    m_subtitleCodec->setObjectName(QStringLiteral("RenderSubtitleCodec"));
    addField(form, tr("Codec"), m_subtitleCodec);
    connect(m_subtitleExport, &QCheckBox::toggled, this, [this] { refresh(); });
    for (QComboBox* box : {m_subtitleMode, m_subtitleFormat, m_subtitleCodec})
        connect(box, &QComboBox::currentIndexChanged, this, [this] { refresh(); });

    m_resultPath = new QLabel;
    m_resultPath->setObjectName(QStringLiteral("RenderResultPath"));
    m_resultPath->setWordWrap(true);
    m_resultPath->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_resultPath->setForegroundRole(QPalette::PlaceholderText);
    addField(form, tr("Output file"), m_resultPath);

    connect(m_nameTimeline, &QRadioButton::toggled, this, [this] {
        storeFileOptions();
        updateFileName();
    });
    connect(m_useSubfolder, &QCheckBox::toggled, this, [this](bool on) {
        m_subfolder->setEnabled(on);
        storeFileOptions();
        updateResultPath();
    });
    for (QLineEdit* edit : {m_subfolder}) {
        connect(edit, &QLineEdit::textChanged, this, [this] {
            storeFileOptions();
            updateResultPath();
        });
    }
    connect(m_uniqueNames, &QCheckBox::toggled, this, [this] {
        storeFileOptions();
        updateResultPath();
    });
    return page;
}

void RenderSettingsPanel::storeFileOptions() const
{
    QSettings settings;
    settings.setValue(QLatin1String(kNameUsesTimelineKey), m_nameTimeline->isChecked());
    settings.setValue(QLatin1String(kUseSubfolderKey), m_useSubfolder->isChecked());
    settings.setValue(QLatin1String(kSubfolderKey), m_subfolder->text().trimmed());
    settings.setValue(QLatin1String(kUniqueNamesKey), m_uniqueNames->isChecked());
}

QString RenderSettingsPanel::timelineName() const
{
    QString name = m_ctx.project ? m_ctx.project->timeline()->data().name : QString();
    if (name.isEmpty() && m_ctx.project)
        name = m_ctx.project->name();
    return name.isEmpty() ? tr("Untitled") : name;
}

void RenderSettingsPanel::updateFileName()
{
    const bool fromTimeline = m_nameTimeline->isChecked();
    m_fileName->setReadOnly(fromTimeline);
    if (fromTimeline)
        setFieldText(m_fileName, timelineName());
    updateResultPath();
}

void RenderSettingsPanel::rebuildPresetRow()
{
    m_presetRow->clear();
    if (m_presetCombo)
        m_presetCombo->clear();
    QString comboGroup;
    if (m_presetMenu)
        m_presetMenu->clear();
    QString category;
    for (const ExportPreset& p : m_presets->all()) {
        m_presetRow->addPreset(p.id, p.name, icon(categoryIcon(p.category)), p.description,
            categoryTitle(p.category));
        if (m_presetCombo) {
            // The classic drop-down: a heading per group (not selectable), then its presets.
            auto* model = qobject_cast<QStandardItemModel*>(m_presetCombo->model());
            if (model && p.category != comboGroup) {
                comboGroup = p.category;
                auto* heading = new QStandardItem(categoryTitle(p.category));
                heading->setFlags(Qt::NoItemFlags);
                heading->setFont(uifonts::font(uifonts::Role::PanelTitle, m_presetCombo->font()));
                model->appendRow(heading);
            }
            m_presetCombo->addItem(icon(categoryIcon(p.category)), p.name, p.id);
            m_presetCombo->setItemData(m_presetCombo->count() - 1, p.description, Qt::ToolTipRole);
        }
        if (!m_presetMenu)
            continue;
        if (p.category != category && !category.isEmpty())
            m_presetMenu->addSeparator();
        category = p.category;
        QAction* action = m_presetMenu->addAction(icon(categoryIcon(p.category)), p.name);
        action->setToolTip(p.description);
        connect(action, &QAction::triggered, this, [this, id = p.id] { applyPreset(id); });
    }
    setCurrentPreset(m_presetId);
}

void RenderSettingsPanel::setCurrentPreset(const QString& id)
{
    m_presetRow->setCurrent(id);
    if (!m_presetCombo)
        return;
    const int index = id.isEmpty() ? -1 : m_presetCombo->findData(id);
    m_presetCombo->setCurrentIndex(index); // -1 shows the placeholder "Custom Export"
}

bool RenderSettingsPanel::presetsAsTiles() const
{
    return QSettings().value(QStringLiteral("deliver/presetStyle")).toString()
        == QLatin1String("tiles");
}

void RenderSettingsPanel::setPresetsAsTiles(bool tiles)
{
    QSettings().setValue(
        QStringLiteral("deliver/presetStyle"), tiles ? QStringLiteral("tiles") : QStringLiteral("dropdown"));
    if (m_presetStyleBox) {
        m_presetRow->setVisible(tiles);
        m_presetComboBox->setVisible(!tiles);
    }
    if (m_styleTiles)
        m_styleTiles->setChecked(tiles);
    if (m_styleDropDown)
        m_styleDropDown->setChecked(!tiles);
}

void RenderSettingsPanel::setPresetName(const QString& name)
{
    if (!m_presetButton) {
        m_presetName->setText(name); // the classic panel: the bold name above the form
        return;
    }
    const QString shown = name.isEmpty() ? tr("Custom Export") : name;
    m_presetName->setText(name);
    m_presetButton->setText(shown);
    setTitle(tr("Render Settings - %1").arg(shown));
}

QString RenderSettingsPanel::estimatedSizeText() const
{
    if (!m_format || !m_ctx.project || !m_ctx.project->timeline())
        return QString();
    const ExportSettings s = settings();
    const TimelineData& tl = m_ctx.project->timeline()->data();
    const auto [first, end] = s.frameRange(tl);
    const double fps = tl.fps.toDouble();
    if (end <= first || fps <= 0)
        return QStringLiteral("-");
    const double seconds = double(end - first) / fps;
    const QSize size = s.outputSize(tl);
    double bits = 0;
    if (s.hasVideo()) {
        const VideoCodecInfo* codec = findVideoCodec(s.video.codec);
        const double pixels = double(size.width()) * size.height();
        if (s.kind() != OutputKind::Movie) {
            // Stills: about 1.5 bits per pixel for compressed images, 24 for raw ones.
            const double perFrame = pixels * (codec && codec->hasQuality ? 1.5 : 24.0);
            bits += perFrame * (s.kind() == OutputKind::Still ? 1.0 : double(end - first));
        } else if (s.video.rateControl == RateControl::Bitrate && codec && codec->hasBitrate) {
            bits += double(s.video.bitrateKbps) * 1000.0 * seconds;
        } else if (codec && codec->hasQuality) {
            // Constant quality: a bit rate that halves for every 6 steps (CRF-like scale).
            const double bpp = 0.09 * std::pow(2.0, double(codec->qualityDefault - s.video.quality) / 6.0);
            bits += pixels * fps * bpp * seconds;
        } else {
            bits += pixels * fps * 3.5 * seconds; // intra codecs (ProRes, DNxHR) ~ 3.5 bits/pixel
        }
    }
    if (s.hasAudio() && s.kind() == OutputKind::Movie) {
        const AudioCodecInfo* audio = findAudioCodec(s.audio.codec);
        const double kbps = audio && audio->lossless
            ? double(s.audio.sampleRate) * (s.audio.bitDepth > 0 ? s.audio.bitDepth : 16) * 2 / 1000.0
            : double(s.audio.bitrateKbps);
        bits += kbps * 1000.0 * seconds;
    }
    const double bytes = bits / 8.0;
    if (bytes >= 1e9)
        return tr("%1 GB").arg(bytes / 1e9, 0, 'f', 2);
    if (bytes >= 1e6)
        return tr("%1 MB").arg(bytes / 1e6, 0, 'f', 1);
    return tr("%1 KB").arg(std::max(1.0, bytes / 1e3), 0, 'f', 0);
}

void RenderSettingsPanel::updateSizeEstimate()
{
    if (m_sizeEstimate)
        m_sizeEstimate->setText(estimatedSizeText());
}

bool RenderSettingsPanel::useProxyMedia() const
{
    return m_useProxies->isChecked();
}

bool RenderSettingsPanel::useOptimizedMedia() const
{
    return m_useOptimized->isChecked();
}

void RenderSettingsPanel::setUseProxyMedia(bool use)
{
    m_useProxies->setChecked(use);
}

void RenderSettingsPanel::setUseOptimizedMedia(bool use)
{
    m_useOptimized->setChecked(use);
}

void RenderSettingsPanel::setEditingJob(bool editing)
{
    m_editingJob = editing;
    m_addButton->setText(editing ? tr("Update Job") : tr("Add to Render Queue"));
    m_addButton->setIcon(editing ? QIcon() : icon(QStringLiteral("add")));
    m_cancelEdit->setVisible(editing);
}

ExportSettings RenderSettingsPanel::settings() const
{
    ExportSettings s = m_settings;
    if (!m_format)
        return s;
    s.container = m_format->currentData().toString();
    s.videoEnabled = m_videoEnabled->isChecked();
    s.video.codec = m_codec->currentData().toString();
    s.video.encoder = EncoderBackend(m_encoder->currentData().toInt());
    s.video.profile = m_profile->currentData().toString();
    const int res = m_resolution->currentIndex();
    if (res == kCustomResolution) {
        s.video.width = m_width->value();
        s.video.height = m_height->value();
    } else if (res >= 0) {
        s.video.width = kResolutions[res].width;
        s.video.height = kResolutions[res].height;
    }
    s.video.rateControl
        = m_qualityRestrict->isChecked() ? RateControl::Bitrate : RateControl::Quality;
    s.video.quality = m_quality->value();
    s.video.bitrateKbps = m_bitrate->value();
    s.video.speed = m_speed->currentData().toString();
    s.video.keyframeInterval = m_keyframesEvery->isChecked() ? m_keyframeInterval->value() : 0;
    s.video.frameReordering = m_frameReordering->isChecked();
    s.video.alpha = m_alpha->isChecked();
    s.video.colorSpace
        = colorSpaceTagFromId(m_colorSpace->currentData().toString(), ColorSpaceTag::Rec709);
    s.video.gamma = gammaTagFromId(m_gamma->currentData().toString(), GammaTag::Rec709);
    s.video.hdr.primaries
        = masterPrimariesFromId(m_masterPrimaries->currentData().toString(), s.video.hdr.primaries);
    s.video.hdr.maxCll = m_maxCll->value(); // the mastering display values stay as loaded
    s.video.hdr.maxFall = m_maxFall->value();
    s.video.tuning = m_tuning->tuning();
    s.audio.enabled = m_audioEnabled->isChecked();
    s.audio.codec = m_audioCodec->currentData().toString();
    s.audio.bitrateKbps = m_audioBitrate->currentData().toInt();
    s.audio.sampleRate = m_sampleRate->currentData().toInt();
    s.audio.bitDepth = m_bitDepth->currentData().toInt();
    s.audio.channels = m_channels->currentData().toInt() == 2 ? 2 : 0;
    s.audio.normalize = m_normalize->isChecked();
    s.audio.normalizeTarget.standard = loudness::Standard(m_normalizeStandard->currentData().toInt());
    s.audio.normalizeTarget.customLufs = m_normalizeLufs->value();
    s.audio.normalizeTarget.customTruePeakDb = m_normalizePeak->value();
    s.range = RangeMode(m_range->currentData().toInt());
    s.individualClips = m_individualClips->isChecked();
    s.clipNaming = ClipNaming(m_clipNaming->currentData().toInt());
    s.clipHandles = m_clipHandles->value();
    s.subtitles.enabled = m_subtitleExport->isChecked() && s.kind() != OutputKind::Audio
        && s.kind() != OutputKind::Still;
    s.subtitles.mode = SubtitleExportMode(m_subtitleMode->currentData().toInt());
    s.subtitles.sidecarFormat = SubtitleFormat(m_subtitleFormat->currentData().toInt());
    if (m_subtitleCodec->currentIndex() >= 0)
        s.subtitles.embeddedCodec = m_subtitleCodec->currentData().toString();

    s.chapters = m_chapters->isChecked();
    s.burnIn = m_burnIn->isChecked();
    QString name = expandFileNameTokens(m_fileName->text().trimmed(), m_ctx.project->name(),
        m_ctx.project->timeline()->data().name, QDateTime::currentDateTime())
                       .trimmed();
    if (name.isEmpty())
        name = tr("Untitled");
    QDir dir(m_location->text().trimmed());
    const QString subfolder = m_subfolder->text().trimmed();
    if (m_useSubfolder->isChecked() && !subfolder.isEmpty())
        dir.setPath(dir.filePath(subfolder));
    s.outputPath = withContainerExtension(dir.filePath(name), s.container);
    if (m_uniqueNames->isChecked() && s.kind() != OutputKind::ImageSequence) {
        // Resolve's "unique filenames": name_1, name_2, ... instead of overwriting.
        const QFileInfo base(s.outputPath);
        for (int n = 1; QFileInfo::exists(s.outputPath); ++n) {
            s.outputPath = base.dir().filePath(
                QStringLiteral("%1_%2.%3").arg(base.completeBaseName()).arg(n).arg(base.suffix()));
        }
    }
    return s;
}

void RenderSettingsPanel::setSettings(const ExportSettings& input)
{
    ExportSettings s = input;
    s.normalize();
    m_settings = s;
    m_updating = true;
    const ContainerInfo* container = s.containerInfo();
    selectData(m_format, s.container);

    m_codec->clear();
    if (container) {
        for (const QString& id : container->videoCodecs) {
            if (const VideoCodecInfo* c = findVideoCodec(id))
                m_codec->addItem(c->name, c->id);
        }
    }
    selectData(m_codec, s.video.codec);
    m_videoEnabled->setChecked(s.videoEnabled);
    selectData(m_encoder, int(s.video.encoder));

    const VideoCodecInfo* codec = findVideoCodec(s.video.codec);
    m_profile->clear();
    if (codec) {
        for (int i = 0; i < codec->profiles.size(); ++i) {
            m_profile->addItem(
                codec->profileNames.value(i, codec->profiles[i]), codec->profiles[i]);
        }
        m_quality->setRange(codec->qualityMin, std::max(codec->qualityMin, codec->qualityMax));
    }
    if (m_profile->count() == 0) {
        // H.264 / H.265 / AV1: the encoder picks the profile from the pixel format.
        m_profile->addItem(tr("Auto"), QString());
    }
    selectData(m_profile, s.video.profile);

    int res = kCustomResolution;
    for (int i = 0; i < kCustomResolution; ++i) {
        if (kResolutions[i].width == s.video.width && kResolutions[i].height == s.video.height)
            res = i;
    }
    m_resolution->setCurrentIndex(res);
    const TimelineData& tl = m_ctx.project->timeline()->data();
    const QSize size = s.outputSize(tl);
    m_width->setValue(size.width());
    m_height->setValue(size.height());
    m_resolution->setItemText(0, tr("Match timeline (%1 x %2)").arg(tl.width).arg(tl.height));
    m_frameRate->setItemText(0, tr("%1 fps").arg(tl.fps.toDouble(), 0, 'g', 5));

    (s.video.rateControl == RateControl::Bitrate ? m_qualityRestrict : m_qualityAuto)
        ->setChecked(true);
    m_quality->setValue(s.video.quality);
    QualityLevel level = QualityLevel::Custom;
    for (QualityLevel l :
        {QualityLevel::Best, QualityLevel::High, QualityLevel::Medium, QualityLevel::Low}) {
        if (qualityValue(s.video.codec, l) == s.video.quality) {
            level = l;
            break;
        }
    }
    selectData(m_qualityLevel, int(level));
    m_bitrate->setValue(s.video.bitrateKbps);
    selectData(m_speed, s.video.speed);
    (s.video.keyframeInterval > 0 ? m_keyframesEvery : m_keyframesAuto)->setChecked(true);
    if (s.video.keyframeInterval > 0)
        m_keyframeInterval->setValue(s.video.keyframeInterval);
    m_frameReordering->setChecked(s.video.frameReordering);
    m_alpha->setChecked(s.video.alpha);
    selectData(m_colorSpace, colorSpaceTagId(s.video.colorSpace));
    selectData(m_gamma, gammaTagId(s.video.gamma));
    if (const int i = m_masterPrimaries->findData(masterPrimariesId(s.video.hdr.primaries)); i >= 0)
        m_masterPrimaries->setCurrentIndex(i);
    m_maxCll->setValue(s.video.hdr.maxCll);
    m_maxFall->setValue(s.video.hdr.maxFall);
    m_tuning->setTuning(s.video);
    m_tuning->setMessage(exporter::checkEncoderTuning(s.video, size, tl.fps));
    // A preset or job with advanced settings shows them.
    if (s.video.usesTuning())
        m_showTuning->setChecked(true);

    // Output channels: a 5.1 / 7.1 timeline offers its own format (only with codecs that carry
    // that many channels) or the stereo downmix; a mono timeline mono or the same on two
    // channels; a stereo timeline stereo only.
    const BusFormat format = busFormat();
    const bool surroundTimeline = isSurround(format);
    const bool seven = format == BusFormat::Surround71;
    const bool mono = format == BusFormat::Mono;
    const int busN = busChannels(format);
    m_lastBusFormat = format;
    bool containerSurround = false;
    bool dolby = false;
    if (container) {
        for (const QString& id : container->audioCodecs) {
            if (const AudioCodecInfo* c = findAudioCodec(id); c && c->maxChannels >= busN)
                containerSurround = true;
            dolby = dolby || id == QLatin1String("ac3");
        }
    }
    const bool canSurround = surroundTimeline && containerSurround;
    m_channels->clear();
    if (canSurround) {
        m_channels->addItem(seven ? tr("7.1 Surround") : tr("5.1 Surround"), 0);
        m_channels->addItem(tr("Stereo (downmix)"), 2);
    } else if (mono) {
        m_channels->addItem(tr("Mono"), 0);
        m_channels->addItem(tr("Stereo"), 2);
    } else {
        m_channels->addItem(surroundTimeline ? tr("Stereo (downmix)") : tr("Stereo"),
            surroundTimeline ? 2 : 0);
    }
    m_channels->setEnabled(canSurround || mono);
    QString tip = tr("The timeline's main bus is stereo (Timeline Settings)");
    if (mono) {
        tip = tr("A mono timeline is rendered as one channel, or with the same signal on both "
                 "channels of a stereo file");
    } else if (canSurround && seven) {
        tip = tr("A 7.1 timeline is rendered as eight channels (L R C LFE Lb Rb Ls Rs) with a "
                 "codec that can carry them, or as a stereo downmix");
        if (dolby)
            tip += QLatin1Char('\n')
                + tr("Dolby Digital (AC-3) is not offered in 7.1: it carries at most 5.1");
    } else if (canSurround) {
        tip = tr("A 5.1 timeline is rendered as six channels (L R C LFE Ls Rs) with a codec "
                 "that can carry them, or as a stereo downmix");
    } else if (surroundTimeline) {
        tip = seven ? tr("This format cannot carry 7.1: the file is the stereo downmix")
                    : tr("This format cannot carry 5.1: the file is the stereo downmix");
    }
    m_channels->setToolTip(tip);
    const AudioCodecInfo* current = findAudioCodec(s.audio.codec);
    const bool surroundOut
        = canSurround && s.audio.channels == 0 && current && current->maxChannels >= busN;
    if (canSurround)
        selectData(m_channels, surroundOut ? 0 : 2);
    else if (mono)
        selectData(m_channels, s.audio.channels == 2 ? 2 : 0);
    else
        selectData(m_channels, m_channels->itemData(0).toInt());
    m_audioCodec->clear();
    if (container) {
        for (const QString& id : container->audioCodecs) {
            const AudioCodecInfo* c = findAudioCodec(id);
            if (!c || (surroundOut && c->maxChannels < busN))
                continue; // surround lists only the codecs that carry its channels
            m_audioCodec->addItem(c->name, c->id);
        }
    }
    selectData(m_audioCodec, s.audio.codec);
    m_audioEnabled->setChecked(s.audio.enabled);
    selectData(m_audioBitrate, s.audio.bitrateKbps);
    if (m_audioBitrate->currentData().toInt() != s.audio.bitrateKbps) {
        m_audioBitrate->addItem(tr("%1 Kb/s").arg(s.audio.bitrateKbps), s.audio.bitrateKbps);
        selectData(m_audioBitrate, s.audio.bitrateKbps);
    }
    m_sampleRate->clear();
    if (const AudioCodecInfo* a = findAudioCodec(s.audio.codec)) {
        for (int rate : a->sampleRates)
            m_sampleRate->addItem(tr("%1 Hz").arg(rate), rate);
    }
    selectData(m_sampleRate, s.audio.sampleRate);
    selectData(m_bitDepth, s.audio.bitDepth);
    m_normalize->setChecked(s.audio.normalize);
    selectData(m_normalizeStandard, int(s.audio.normalizeTarget.standard));
    // A preset shows its own numbers (read only); Custom shows the stored ones.
    m_normalizeLufs->setValue(s.audio.normalizeTarget.lufs());
    m_normalizePeak->setValue(s.audio.normalizeTarget.truePeakDb());
    selectData(m_range, int(s.range));
    (s.individualClips ? m_individualClips : m_singleClip)->setChecked(true);
    selectData(m_clipNaming, int(s.clipNaming));
    m_clipHandles->setValue(s.clipHandles);
    m_chapters->setChecked(s.chapters);
    m_burnIn->setChecked(s.burnIn);
    m_subtitleExport->setChecked(s.subtitles.enabled);
    selectData(m_subtitleMode, int(s.subtitles.mode));
    selectData(m_subtitleFormat, int(s.subtitles.sidecarFormat));
    m_subtitleCodec->clear();
    for (const QString& codec : subtitleCodecs(s.container))
        m_subtitleCodec->addItem(subtitleCodecName(codec), codec);
    const QString subtitleCodec = s.embeddedSubtitleCodec();
    if (const int i = m_subtitleCodec->findData(
            subtitleCodec.isEmpty() ? s.subtitles.embeddedCodec : subtitleCodec);
        i >= 0)
        m_subtitleCodec->setCurrentIndex(i);
    m_extension->setText(container ? QStringLiteral(".") + container->extension : QString());

    if (!s.outputPath.isEmpty()) {
        const QFileInfo fi(s.outputPath);
        QString folder = fi.absolutePath();
        // A path built with the subfolder option keeps the parent as the location.
        const QString subfolder = m_subfolder->text().trimmed();
        if (m_useSubfolder->isChecked() && !subfolder.isEmpty()
            && QFileInfo(folder).fileName() == subfolder) {
            folder = QFileInfo(folder).absolutePath();
        }
        if (!m_nameTimeline->isChecked())
            setFieldText(m_fileName, fi.completeBaseName());
        setFieldText(m_location, QDir::toNativeSeparators(folder));
    }
    m_updating = false;
    updateVisibility();
    updateFileName();
}

void RenderSettingsPanel::refresh()
{
    if (m_updating)
        return;
    m_presetId.clear(); // a manual change: no preset matches any more
    setCurrentPreset(QString());
    setPresetName(tr("Custom Export"));
    ExportSettings next = settings();
    // Choosing 5.1 / 7.1 while the codec cannot carry it: take the first codec that can.
    if (const int busN = busChannels(busFormat()); busN > 2 && next.audio.channels == 0) {
        const AudioCodecInfo* now = findAudioCodec(next.audio.codec);
        if (const ContainerInfo* c = next.containerInfo(); c && (!now || now->maxChannels < busN)) {
            for (const QString& id : c->audioCodecs) {
                if (const AudioCodecInfo* a = findAudioCodec(id); a && a->maxChannels >= busN) {
                    next.audio.codec = a->id;
                    break;
                }
            }
        }
    }
    // Colour space and gamma stay consistent: choosing Rec.709 while the gamma is PQ / HLG goes
    // back to the SDR gamma (PQ / HLG themselves select Rec.2020 in ExportSettings::normalize).
    if (next.video.colorSpace == ColorSpaceTag::Rec709 && next.video.isHdr()
        && m_settings.video.colorSpace == ColorSpaceTag::Rec2020
        && m_settings.video.gamma == next.video.gamma)
        next.video.gamma = GammaTag::Rec709;
    // A named quality level ("High") follows a codec change with that codec's value.
    const auto level = QualityLevel(m_qualityLevel->currentData().toInt());
    if (level != QualityLevel::Custom && next.video.codec != m_settings.video.codec) {
        if (const int value = qualityValue(next.video.codec, level); value >= 0)
            next.video.quality = value;
    }
    setSettings(next);
    Q_EMIT settingsChanged();
}

BusFormat RenderSettingsPanel::busFormat() const
{
    return m_ctx.project && m_ctx.project->timeline()
        ? m_ctx.project->timeline()->data().mixer.format
        : BusFormat::Stereo;
}

void RenderSettingsPanel::updateVisibility()
{
    const ExportSettings& s = m_settings;
    const OutputKind kind = s.kind();
    const VideoCodecInfo* codec = findVideoCodec(s.video.codec);
    const bool video = kind != OutputKind::Audio;
    const bool movie = kind == OutputKind::Movie;
    const bool videoOn = video && (!movie || s.videoEnabled);
    m_headerForm->setRowVisible(m_clipNaming, s.individualClips);
    m_headerForm->setRowVisible(m_clipHandles, s.individualClips);
    // Individual clips take their file names from the clips: the Filename box is not used.
    m_fileName->setEnabled(!s.individualClips);
    const bool interFrame = videoOn && codec && codec->hasBitrate; // h264/hevc/av1/vp9
    m_videoForm->setRowVisible(m_videoEnabled, movie);
    m_videoForm->setRowVisible(m_codec, video);
    const bool hwRow = videoOn && hasHardwareEncoders(s.video.codec);
    m_videoForm->setRowVisible(m_encoder, hwRow);
    m_videoForm->setRowVisible(m_hwTest, hwRow);
    m_videoForm->setRowVisible(m_hwNote, hwRow && !m_hwNote->text().isEmpty());
    m_videoForm->setRowVisible(m_profile, videoOn && codec && codec->id != QLatin1String("gif"));
    m_profile->setEnabled(codec && !codec->profiles.isEmpty());
    m_profile->setToolTip(m_profile->isEnabled()
            ? QString()
            : tr("Chosen automatically by the encoder for this codec"));
    m_videoForm->setRowVisible(m_resolution, videoOn);
    m_videoForm->setRowVisible(m_sizeRow, videoOn);
    m_sizeRow->setEnabled(m_resolution->currentIndex() == kCustomResolution);
    m_videoForm->setRowVisible(m_frameRate, videoOn && kind != OutputKind::Still);

    const bool hasQuality = videoOn && codec && codec->hasQuality;
    m_videoForm->setRowVisible(m_qualityBox, hasQuality || (videoOn && codec && codec->hasBitrate));
    const bool restrict = codec && codec->hasBitrate && s.video.rateControl == RateControl::Bitrate;
    m_qualityAuto->setEnabled(codec && codec->hasQuality);
    m_qualityRestrict->setEnabled(codec && codec->hasBitrate);
    m_qualityRestrict->setToolTip(m_qualityRestrict->isEnabled()
            ? tr("Target average bitrate")
            : tr("This codec has no bitrate control"));
    m_qualityLevel->setEnabled(!restrict && hasQuality);
    // The number is always there (issue 86): typing one that is no named level makes it Custom.
    m_quality->setVisible(hasQuality);
    m_quality->setPrefix(codec && qualityIsCrf(codec->id) ? QStringLiteral("CRF ") : QString());
    m_quality->setEnabled(!restrict && hasQuality);
    m_bitrate->setEnabled(restrict);
    m_videoForm->setRowVisible(m_speed, interFrame);
    m_videoForm->setRowVisible(m_keyframeBox, interFrame);
    m_keyframeInterval->setEnabled(m_keyframesEvery->isChecked());
    m_videoForm->setRowVisible(m_frameReordering, interFrame);
    m_videoForm->setRowVisible(m_dataLevels, videoOn);
    m_videoForm->setRowVisible(m_colorSpace, videoOn);
    m_videoForm->setRowVisible(m_gamma, videoOn);
    const bool hdrCodec = codec && codecCarriesHdr(codec->id);
    const QString hdrWhy = hdrCodec
        ? QString()
        : tr("Rec.2020, PQ and HLG need 10-bit H.265, AV1 or ProRes; this codec renders Rec.709 "
             "(sRGB for RGB image formats).");
    for (QComboBox* combo : {m_colorSpace, m_gamma}) {
        combo->setEnabled(hdrCodec);
        combo->setToolTip(hdrWhy);
    }
    if (hdrCodec && s.video.isHdr())
        m_colorSpace->setToolTip(
            tr("PQ and HLG are Rec.2020; choosing Rec.709 switches the gamma back to Rec.709"));
    m_videoForm->setRowVisible(
        m_masterPrimaries, videoOn && hdrCodec && s.video.gamma == GammaTag::Pq);
    m_videoForm->setRowVisible(m_maxCll, videoOn && hdrCodec && s.video.gamma == GammaTag::Pq);
    m_videoForm->setRowVisible(m_maxFall, videoOn && hdrCodec && s.video.gamma == GammaTag::Pq);
    // Colour managed: the file takes the project's output color space.
    const cm::ColorManagement colors
        = m_ctx.project ? m_ctx.project->timeline()->data().colorManagement : cm::ColorManagement {};
    const cm::ColorSpace* space = colors.managed ? cm::colorSpace(colors.output) : nullptr;
    if (colors.managed) {
        for (QComboBox* combo : {m_colorSpace, m_gamma}) {
            combo->setEnabled(false);
            combo->setToolTip(tr("Set by the project's Output color space (Project Settings > "
                                 "Color Management)."));
        }
    }
    const bool eightBit = codec && codec->id != QLatin1String("ffv1")
        && codec->id != QLatin1String("exr")
        && !(codec->id == QLatin1String("dnxhr") && s.video.profile == QLatin1String("hqx"))
        && !codecCarriesHdr(codec->id);
    m_videoForm->setRowVisible(m_bitDepthNote,
        videoOn && eightBit && space && cm::isDisplayReferred(space->transfer));
    const bool x26x = videoOn && codec
        && (codec->id == QLatin1String("h264") || codec->id == QLatin1String("hevc"));
    m_videoForm->setRowVisible(m_showTuning, x26x);
    m_videoForm->setRowVisible(m_tuning, x26x && m_showTuning->isChecked());
    bool alphaPossible = codec && codec->alphaCapable;
    if (codec && codec->id == QLatin1String("prores"))
        alphaPossible = s.video.profile.startsWith(QLatin1String("4444"));
    m_videoForm->setRowVisible(m_alpha, videoOn && alphaPossible);

    const bool audioPossible = kind == OutputKind::Movie || kind == OutputKind::Audio;
    const bool audioOn = s.hasAudio();
    const AudioCodecInfo* a = findAudioCodec(s.audio.codec);
    m_audioForm->setRowVisible(m_audioEnabled, kind == OutputKind::Movie);
    m_audioForm->setRowVisible(m_audioCodec, audioPossible);
    m_audioForm->setRowVisible(m_sampleRate, audioOn);
    m_audioForm->setRowVisible(m_bitDepth, audioOn && s.audio.codec == QLatin1String("flac"));
    m_audioForm->setRowVisible(m_channels, audioOn);
    m_audioForm->setRowVisible(m_audioBitrate, audioOn && a && !a->lossless);
    m_audioForm->setRowVisible(m_normalizeRow, audioOn);
    m_audioForm->setRowVisible(m_normalizeLufs, audioOn);
    m_audioForm->setRowVisible(m_normalizePeak, audioOn);
    const bool customTarget = s.audio.normalizeTarget.standard == loudness::Standard::Custom;
    m_normalizeStandard->setEnabled(s.audio.normalize);
    m_normalizeLufs->setEnabled(s.audio.normalize && customTarget);
    m_normalizePeak->setEnabled(s.audio.normalize && customTarget);
    m_tabs->setTabEnabled(1, audioPossible);
    m_tabs->setTabToolTip(1, audioPossible ? QString() : tr("This format has no audio"));
    if (m_tabStrip) {
        m_tabStrip->setTabEnabled(1, audioPossible);
        m_tabStrip->setTabToolTip(1, audioPossible ? QString() : tr("This format has no audio"));
    }
    for (QWidget* line : m_videoLines)
        line->setVisible(videoOn);
    updateSizeEstimate();
    m_range->setEnabled(kind != OutputKind::Still);
    m_addButton->setEnabled(s.hasVideo() || s.hasAudio());

    // Subtitles: embedding needs a container with subtitle streams, burning in a picture.
    // An audio-only file or a still has no picture to carry them: the box is greyed out.
    const bool subtitlesPossible = kind != OutputKind::Still && kind != OutputKind::Audio;
    const bool subtitlesOn = s.subtitles.enabled && subtitlesPossible;
    m_subtitleExport->setEnabled(subtitlesPossible);
    m_subtitleExport->setToolTip(subtitlesPossible
            ? tr("Include the enabled subtitle tracks in the render")
            : tr("This format has no picture to carry subtitles"));
    if (m_subtitleHeading) {
        const bool subtitlesOpen = m_subtitleHeading->isOpen();
        m_fileForm->setRowVisible(m_subtitleExport, subtitlesOpen);
        m_fileForm->setRowVisible(m_subtitleMode, subtitlesOn && subtitlesOpen);
        m_fileForm->setRowVisible(m_subtitleFormat,
            subtitlesOn && subtitlesOpen && s.subtitles.mode == SubtitleExportMode::Sidecar);
        m_fileForm->setRowVisible(m_subtitleCodec,
            subtitlesOn && subtitlesOpen && s.subtitles.mode == SubtitleExportMode::Embedded);
        m_videoForm->setRowVisible(m_advancedHeading, videoOn);
        m_videoForm->setRowVisible(m_useProxies, videoOn && m_advancedHeading->isOpen());
        m_videoForm->setRowVisible(m_useOptimized, videoOn && m_advancedHeading->isOpen());
    } else {
        m_fileForm->setRowVisible(m_subtitleMode, subtitlesOn);
        m_fileForm->setRowVisible(
            m_subtitleFormat, subtitlesOn && s.subtitles.mode == SubtitleExportMode::Sidecar);
        m_fileForm->setRowVisible(
            m_subtitleCodec, subtitlesOn && s.subtitles.mode == SubtitleExportMode::Embedded);
    }
    const bool canEmbed = !subtitleCodecs(s.container).isEmpty();
    m_subtitleCodec->setEnabled(canEmbed);
    m_subtitleCodec->setToolTip(canEmbed
            ? QString()
            : tr("This format cannot carry subtitles; choose MP4, QuickTime, "
                 "MKV or WebM, or write a separate file"));

    // Encoder availability annotations.
    for (int i = 0; i < m_encoder->count(); ++i) {
        const auto backend = EncoderBackend(m_encoder->itemData(i).toInt());
        QString text = encoderBackendName(backend);
        if (backend != EncoderBackend::Auto && backend != EncoderBackend::Software
            && !m_hwStatus.isEmpty()) {
            bool available = false;
            for (const HwEncoderStatus& hw : m_hwStatus)
                available |= hw.backend == backend && hw.codecId == s.video.codec && hw.available;
            if (!available)
                text += tr(" (not available)");
        }
        // HDR (Rec.2020 / PQ / HLG) is 10-bit: only the software encoder can write it.
        const bool hardware
            = backend != EncoderBackend::Auto && backend != EncoderBackend::Software;
        const bool blocked = hardware
            && (s.video.wideGamut()
                || (m_lastColors.managed && codecCarriesHdr(s.video.codec)
                    && (m_lastColors.output == QLatin1String("pq")
                        || m_lastColors.output == QLatin1String("hlg"))));
        if (blocked)
            text += tr(" (not for HDR)");
        if (auto* model = qobject_cast<QStandardItemModel*>(m_encoder->model())) {
            if (QStandardItem* item = model->item(i))
                item->setEnabled(!blocked);
        }
        m_encoder->setItemText(i, text);
    }
}

void RenderSettingsPanel::updateResultPath()
{
    const ExportSettings s = settings();
    QString path
        = s.kind() == OutputKind::ImageSequence ? sequencePattern(s.outputPath) : s.outputPath;
    if (s.individualClips) {
        const QFileInfo fi(s.outputPath);
        path = fi.dir().filePath(tr("<clip name>.") + fi.suffix());
    }
    m_resultPath->setText(QDir::toNativeSeparators(path));
}

void RenderSettingsPanel::applyPreset(const QString& id)
{
    ExportSettings s = settings();
    if (!m_presets->apply(id, s, m_ctx.project->timeline()->data()))
        return;
    setSettings(s);
    m_presetId = id;
    setCurrentPreset(id);
    const ExportPreset* preset = m_presets->find(id);
    setPresetName(preset ? preset->name : QString());
    Q_EMIT settingsChanged();
}

void RenderSettingsPanel::setHardwareStatus(const QList<HwEncoderStatus>& status)
{
    m_hwStatus = status;
    QStringList available;
    QStringList faults; ///< the driver crashed or hung while testing
    for (const HwEncoderStatus& hw : status) {
        if (hw.available)
            available << hw.encoderName;
        else if (hw.probeFailed && faults.isEmpty())
            faults << tr("The driver crashed while testing %1; hardware encoding is off for "
                         "this driver and the software encoder is used. Press Test Hardware "
                         "Encoders to try again.")
                          .arg(hw.encoderName);
    }
    m_encoder->setToolTip(available.isEmpty()
            ? tr("No hardware encoder was found; software encoders are used.")
            : tr("Hardware encoders found: %1").arg(available.join(QStringLiteral(", "))));
    m_hwNote->setText(faults.value(0));
    m_hwTesting = false;
    m_hwTest->setEnabled(true);
    updateVisibility();
}

void RenderSettingsPanel::setHardwareTesting(bool testing)
{
    m_hwTesting = testing;
    m_hwTest->setEnabled(!testing);
    if (testing)
        m_hwNote->setText(tr("Testing hardware encoders..."));
    updateVisibility();
}

void RenderSettingsPanel::setDefaultOutput(const QString& folder, const QString& baseName)
{
    QString dir = folder;
    if (dir.isEmpty()) {
        dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if (dir.isEmpty())
            dir = QDir::homePath();
    }
    QString name = baseName;
    if (name.isEmpty())
        name = m_ctx.project ? m_ctx.project->name() : QString();
    setFieldText(m_location, QDir::toNativeSeparators(dir));
    if (!m_nameTimeline->isChecked())
        setFieldText(m_fileName, name.isEmpty() ? tr("Untitled") : name);
    updateFileName();
}

void RenderSettingsPanel::browseLocation()
{
    const QString dir = platform::getExistingDirectory(
        this, tr("Render Location"), QString(), m_location->text());
    if (!dir.isEmpty())
        setFieldText(m_location, QDir::toNativeSeparators(dir));
}

void RenderSettingsPanel::savePreset()
{
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, tr("Save Preset"), tr("Preset name:"), QLineEdit::Normal, QString(), &ok);
    if (!ok || name.trimmed().isEmpty())
        return;
    QString error;
    const QString id = m_presets->saveUserPreset(name, settings(), &error);
    if (id.isEmpty()) {
        QMessageBox::warning(this, tr("Save Preset"), error);
        return;
    }
    m_presetId = id;
    setPresetName(name.trimmed());
    rebuildPresetRow();
}

void RenderSettingsPanel::deletePreset()
{
    const QString selected = m_presetRow->current();
    const QString id = selected.isEmpty() ? m_presetId : selected;
    const ExportPreset* preset = m_presets->find(id);
    if (!preset || preset->builtin) {
        QMessageBox::information(this, tr("Delete Preset"),
            tr("Select a user preset first. Built-in presets cannot be deleted."));
        return;
    }
    if (QMessageBox::question(
            this, tr("Delete Preset"), tr("Delete the preset \"%1\"?").arg(preset->name))
        != QMessageBox::Yes) {
        return;
    }
    QString error;
    if (!m_presets->removeUserPreset(id, &error)) {
        QMessageBox::warning(this, tr("Delete Preset"), error);
        return;
    }
    m_presetId.clear();
    rebuildPresetRow();
}

} // namespace kk
