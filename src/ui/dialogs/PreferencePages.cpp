// SPDX-License-Identifier: GPL-3.0-or-later
// PreferencePages — the standard System and User preference pages (Resolve's sections) and
// the code that applies stored preferences to the running application.
#include "core/Animation.h"
#include "core/EditBehaviour.h"
#include "core/MemoryBudget.h"
#include "core/Translations.h"
#include "media/HwAccel.h"
#include "media/ImageLoader.h"
#include "media/MediaCache.h"
#include "platform/FileDialogs.h"
#include "render/GlKit.h"
#include "playback/AudioDeviceMonitor.h"
#include "playback/AudioOutput.h"
#include "playback/AudioInput.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/MenuLayouts.h"
#include "ui/common/Metrics.h"
#include "ui/common/PanelFrame.h"
#include "ui/common/SettingsPages.h"
#include "ui/common/SmoothMotion.h"
#include "ui/common/UiAnimation.h"
#include "ui/common/UiFonts.h"
#include "ui/common/VimOptions.h"
#include "ui/dialogs/KeyboardCustomizationDialog.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/viewer/PlaybackResolution.h"
#include "ui/viewer/ViewerPanel.h"

#include <QAction>
#include <QAudioDevice>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

constexpr int kMaxAutosaveMinutes = 120;
constexpr int kMinStillCacheMiB = 64;
constexpr int kMaxStillCacheMiB = 16384;
constexpr int kMaxMemoryLimitGiB = 256;
constexpr int kStillCacheStepMiB = 64;
constexpr double kMaxDefaultSeconds = 600.0; ///< longest default still / title / transition
constexpr int kMaxNudgeFrames = 100;
constexpr int kMaxRollMs = 60000;
constexpr int kMsPerSecond = 1000;
constexpr int kBytesPerMiB = 1024 * 1024;

QString tr(const char* text)
{
    return PreferencesDialog::tr(text);
}

/// A form with the shared spacing; the dialog aligns the label columns of all pages.
QFormLayout* makeForm(QWidget* page)
{
    auto* form = new QFormLayout(page);
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(metrics::kSpaceL);
    form->setVerticalSpacing(metrics::kSpaceM);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::DontWrapRows);
    return form;
}

/// Tooltip of the combo's item @p index (shown in the open list).
void itemTip(QComboBox* combo, int index, const QString& tip)
{
    combo->setItemData(index, tip, Qt::ToolTipRole);
}

/// Dimmed explanatory text under a field (palette's placeholder colour: readable in light and
/// dark schemes).
/// Explains the form's last row on hover: the text becomes the tooltip of its label and of
/// every widget in its field (Resolve's Preferences carry no inline notes).
void hint(QFormLayout* form, const QString& text)
{
    const int row = form->rowCount() - 1;
    for (const QFormLayout::ItemRole role : {QFormLayout::LabelRole, QFormLayout::FieldRole}) {
        QLayoutItem* item = form->itemAt(row, role);
        if (!item)
            continue;
        if (QWidget* widget = item->widget()) {
            widget->setToolTip(text);
        } else if (QLayout* layout = item->layout()) {
            for (int i = 0; i < layout->count(); ++i)
                if (QWidget* child = layout->itemAt(i)->widget())
                    if (!(qobject_cast<QPushButton*>(child) && !child->toolTip().isEmpty()))
                        child->setToolTip(text); // a button keeps its own short tip
        }
    }
}

QLabel* note(const QString& text)
{
    auto* label = new QLabel(text);
    label->setWordWrap(true);
    label->setForegroundRole(QPalette::PlaceholderText);
    return label;
}

QDoubleSpinBox* secondsSpin(double value)
{
    auto* spin = new QDoubleSpinBox;
    spin->setRange(0.1, kMaxDefaultSeconds);
    spin->setDecimals(1);
    spin->setSingleStep(0.5);
    spin->setSuffix(PreferencesDialog::tr(" s"));
    spin->setValue(value);
    return spin;
}

QString hwAccelLabel(prefs::HwAccel mode)
{
    switch (mode) {
    case prefs::HwAccel::Auto:
        return tr("Automatic");
    case prefs::HwAccel::Off:
        return tr("Off (software only)");
    case prefs::HwAccel::Vaapi:
        return tr("VA-API (Intel, AMD)");
    case prefs::HwAccel::Cuda:
        return tr("CUDA / NVDEC (NVIDIA)");
    case prefs::HwAccel::Qsv:
        return tr("Quick Sync Video (Intel)");
    case prefs::HwAccel::Vulkan:
        return tr("Vulkan Video (experimental)");
    }
    return {};
}

media::HwAccelMode toMediaMode(prefs::HwAccel mode)
{
    switch (mode) {
    case prefs::HwAccel::Off:
        return media::HwAccelMode::Off;
    case prefs::HwAccel::Vaapi:
    case prefs::HwAccel::Qsv: // Intel decode on Linux goes through VA-API
        return media::HwAccelMode::Vaapi;
    case prefs::HwAccel::Cuda:
        return media::HwAccelMode::Cuda;
    case prefs::HwAccel::Vulkan:
        return media::HwAccelMode::Vulkan;
    case prefs::HwAccel::Auto:
        break;
    }
    return media::HwAccelMode::Auto;
}

QString defaultCacheDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
        + QStringLiteral("/media");
}

// ---- System: Memory and GPU ----------------------------------------------------------

class MemoryPage final : public SettingsPage
{
public:
    explicit MemoryPage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* form = makeForm(this);
        m_stillCache = new QSpinBox;
        m_stillCache->setObjectName(QStringLiteral("StillCacheMiB"));
        m_stillCache->setRange(kMinStillCacheMiB, kMaxStillCacheMiB);
        m_stillCache->setSingleStep(kStillCacheStepMiB);
        m_stillCache->setSuffix(tr(" MB"));
        m_stillCache->setValue(prefs::stillCacheMiB());
        m_stillCache->setToolTip(tr("How much memory decoded still images (photos, titles) may "
                                    "use. The images used longest ago are dropped first when it "
                                    "is full; raise it if big stills reload slowly."));
        form->addRow(tr("Still image cache"), m_stillCache);

        // Resolve: Preferences > System > Memory and GPU > "Limit Resolve memory usage to".
        m_memoryLimit = new QSpinBox;
        m_memoryLimit->setObjectName(QStringLiteral("MemoryLimitGiB"));
        m_memoryLimit->setRange(0, kMaxMemoryLimitGiB);
        m_memoryLimit->setSpecialValueText(tr("Auto"));
        m_memoryLimit->setSuffix(tr(" GB"));
        m_memoryLimit->setValue(prefs::memoryLimitGiB());
        m_memoryLimit->setToolTip(tr("The memory Kinoklip plans for: its caches (thumbnails, "
                                     "frames, waveforms, open decoders) are made smaller on "
                                     "machines with less than 8 GB. Auto uses the computer's "
                                     "memory (%1 GB here). A change applies after a restart.")
                                      .arg(double(membudget::totalRamBytes()) / (1 << 30), 0, 'f', 1));
        form->addRow(tr("Limit Kinoklip memory usage to"), m_memoryLimit);

        m_gpu = new QComboBox;
        m_gpu->setObjectName(QStringLiteral("GpuProcessing"));
        m_gpu->addItem(tr("Auto (OpenGL)"), QStringLiteral("auto"));
        m_gpu->addItem(tr("CPU only"), QStringLiteral("cpu"));
        m_gpu->setCurrentIndex(prefs::forceCpuRendering() ? 1 : 0);
        m_gpu->setToolTip(tr("Auto draws the picture on the graphics card with OpenGL. CPU only "
                             "uses the processor instead: slower, but a way out of graphics "
                             "driver problems. A change applies after a restart."));
        itemTip(m_gpu, 0, tr("Use the graphics card through OpenGL."));
        itemTip(m_gpu, 1, tr("Draw everything on the processor, without the graphics card."));
        form->addRow(tr("GPU processing mode"), m_gpu);
    }

    void apply() override
    {
        QSettings settings;
        settings.setValue(QLatin1String(prefs::kStillCacheMiB), m_stillCache->value());
        if (settings.value(QLatin1String(prefs::kMemoryLimitGiB), 0).toInt() != m_memoryLimit->value())
            PreferencesDialog::restartNeededFor(tr("Limit Kinoklip memory usage to"));
        settings.setValue(QLatin1String(prefs::kMemoryLimitGiB), m_memoryLimit->value());
        if (settings.value(QLatin1String(prefs::kRenderBackend), QStringLiteral("auto"))
                != m_gpu->currentData())
            PreferencesDialog::restartNeededFor(tr("GPU processing mode"));
        settings.setValue(QLatin1String(prefs::kRenderBackend), m_gpu->currentData());
    }

private:
    QSpinBox* m_stillCache = nullptr;
    QSpinBox* m_memoryLimit = nullptr;
    QComboBox* m_gpu = nullptr;
};

// ---- System: Online Resources --------------------------------------------------------

/// The user's own Pexels key and the folder of downloaded stock media (spec 295).
class OnlinePage final : public SettingsPage
{
public:
    explicit OnlinePage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* form = makeForm(this);
        const QSettings settings;
        m_key = new QLineEdit(settings.value(QLatin1String(prefs::kPexelsKey)).toString());
        m_key->setObjectName(QStringLiteral("PexelsKey"));
        m_key->setEchoMode(QLineEdit::PasswordEchoOnEdit);
        m_key->setMaxLength(200);
        m_key->setToolTip(tr("Your own key, needed to search Pexels. It is kept in this "
                             "computer's settings and left out of settings export."));
        form->addRow(tr("Pexels API key"), m_key);
        auto* link = new QLabel(QStringLiteral("<a href=\"https://www.pexels.com/api/\">%1</a>")
                .arg(tr("Get a free key at pexels.com").toHtmlEscaped()));
        link->setOpenExternalLinks(true);
        form->addRow(QString(), link);
        m_folder = new QLineEdit(settings.value(QLatin1String(prefs::kOnlineFolder)).toString());
        m_folder->setObjectName(QStringLiteral("OnlineFolder"));
        m_folder->setPlaceholderText(tr("\"Online Media\" next to the project file"));
        m_folder->setToolTip(tr("Where downloaded stock media are saved (a full path). A "
                                "single-file project stores them in the project file instead."));
        form->addRow(tr("Download folder"), m_folder);
    }

    void apply() override
    {
        QSettings settings;
        settings.setValue(QLatin1String(prefs::kPexelsKey), m_key->text().trimmed());
        settings.setValue(QLatin1String(prefs::kOnlineFolder), m_folder->text().trimmed());
    }

private:
    QLineEdit* m_key = nullptr;
    QLineEdit* m_folder = nullptr;
};

// ---- System: Local Control -----------------------------------------------------------

/// The switch for live control of the open window by local tools (spec 55.8).
class ControlPage final : public SettingsPage
{
public:
    explicit ControlPage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* form = makeForm(this);
        m_enabled = new QCheckBox(tr("Let local tools control Kinoklip (MCP)"));
        m_enabled->setObjectName(QStringLiteral("LocalControl"));
        m_enabled->setToolTip(tr("Programs running as you on this computer, such as an AI "
                                 "assistant started with \"kinoklip mcp\", can edit the open "
                                 "project. Every call is one undo step."));
        m_enabled->setChecked(prefs::localControlEnabled());
        form->addRow(tr("Local tools"), m_enabled);
        hint(form, tr("Lets programs you run on this computer, such as an AI assistant started "
                    "with \"kinoklip mcp\", edit the project open in this window; each of their "
                    "changes is one step you can undo. Only your own user account can connect, "
                    "and nothing is opened on the network. Off by default."));
    }

    void apply() override { prefs::setLocalControlEnabled(m_enabled->isChecked()); }

private:
    QCheckBox* m_enabled = nullptr;
};

// ---- System: Media Storage -----------------------------------------------------------

class StoragePage final : public SettingsPage
{
public:
    explicit StoragePage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* form = makeForm(this);
        m_folder = new QLineEdit(prefs::cacheDirectory());
        m_folder->setObjectName(QStringLiteral("CacheDirectory"));
        m_folder->setPlaceholderText(QDir::toNativeSeparators(defaultCacheDirectory()));
        m_folder->setToolTip(tr("The folder where thumbnails and audio waveforms of imported "
                                "media are kept so projects open quickly. Empty uses the "
                                "default folder."));
        auto* browse = new QPushButton(tr("Browse"));
        browse->setToolTip(tr("Choose the folder for the cache files."));
        auto* reset = new QPushButton(tr("Default"));
        reset->setToolTip(tr("Go back to the default cache folder."));
        auto* row = new QWidget;
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(metrics::kSpaceS);
        layout->addWidget(m_folder, 1);
        layout->addWidget(browse);
        layout->addWidget(reset);
        form->addRow(tr("Cache files location"), row);
        hint(form, tr("Thumbnails and audio waveforms of imported media are kept here so "
                    "projects open quickly."));
        connect(browse, &QPushButton::clicked, this, [this] {
            const QString dir = platform::getExistingDirectory(this, tr("Cache Files Location"),
                QString(), m_folder->text().isEmpty() ? defaultCacheDirectory() : m_folder->text());
            if (!dir.isEmpty())
                m_folder->setText(QDir::toNativeSeparators(dir));
        });
        connect(reset, &QPushButton::clicked, m_folder, &QLineEdit::clear);

        // Proxy media folder (Resolve: "Proxy generation location"): portable proxies that
        // other projects find automatically; default inside the cache folder.
        m_proxyFolder = new QLineEdit(prefs::proxyDirectoryOverride());
        m_proxyFolder->setObjectName(QStringLiteral("ProxyDirectory"));
        m_proxyFolder->setPlaceholderText(tr("<cache files location>/ProxyMedia"));
        m_proxyFolder->setToolTip(tr("The folder where proxy media (small copies that play "
                                     "smoothly) is made. Empty keeps them inside the cache "
                                     "folder; a folder of your own lets other projects find "
                                     "the same proxies."));
        auto* proxyBrowse = new QPushButton(tr("Browse"));
        proxyBrowse->setToolTip(tr("Choose the folder for proxy media."));
        auto* proxyReset = new QPushButton(tr("Default"));
        proxyReset->setToolTip(tr("Keep the proxies inside the cache folder."));
        auto* proxyRow = new QWidget;
        auto* proxyLayout = new QHBoxLayout(proxyRow);
        proxyLayout->setContentsMargins(0, 0, 0, 0);
        proxyLayout->setSpacing(metrics::kSpaceS);
        proxyLayout->addWidget(m_proxyFolder, 1);
        proxyLayout->addWidget(proxyBrowse);
        proxyLayout->addWidget(proxyReset);
        form->addRow(tr("Proxy generation location"), proxyRow);
        connect(proxyBrowse, &QPushButton::clicked, this, [this] {
            const QString dir = platform::getExistingDirectory(this, tr("Proxy Media Location"),
                QString(),
                m_proxyFolder->text().isEmpty() ? prefs::proxyDirectory() : m_proxyFolder->text());
            if (!dir.isEmpty())
                m_proxyFolder->setText(QDir::toNativeSeparators(dir));
        });
        connect(proxyReset, &QPushButton::clicked, m_proxyFolder, &QLineEdit::clear);

        m_cacheLimit = new QSpinBox;
        m_cacheLimit->setObjectName(QStringLiteral("RenderCacheLimit"));
        m_cacheLimit->setRange(1, 4096);
        m_cacheLimit->setSuffix(tr(" GB"));
        m_cacheLimit->setValue(prefs::renderCacheLimitGiB());
        m_cacheLimit->setToolTip(tr("The most disk space optimized media and the render cache "
                                    "may use. The oldest cached frames are deleted first when "
                                    "it is reached."));
        form->addRow(tr("Render cache size limit"), m_cacheLimit);
    }

    void apply() override
    {
        QSettings settings;
        settings.setValue(
            QLatin1String(prefs::kCacheDirectory), QDir::fromNativeSeparators(m_folder->text()));
        settings.setValue(QLatin1String(prefs::kProxyDirectory),
            QDir::fromNativeSeparators(m_proxyFolder->text()));
        settings.setValue(QLatin1String(prefs::kRenderCacheLimitGiB), m_cacheLimit->value());
    }

private:
    QLineEdit* m_folder = nullptr;
    QLineEdit* m_proxyFolder = nullptr;
    QSpinBox* m_cacheLimit = nullptr;
};

// ---- System: Decode Options ----------------------------------------------------------

/// Hardware acceleration choice with the backends that work on this machine in a table
/// (one row per API; never a wrapped paragraph).
class DecodePage final : public SettingsPage
{
public:
    explicit DecodePage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* form = makeForm(this);
        m_hwAccel = new QComboBox;
        m_hwAccel->setObjectName(QStringLiteral("HwAccel"));
        for (const QString& id : prefs::hwAccelIds()) {
#ifdef Q_OS_MACOS
            // VideoToolbox is what "Automatic" uses; the other methods do not exist on a Mac.
            const prefs::HwAccel mode = prefs::hwAccelFromString(id);
            if (mode != prefs::HwAccel::Auto && mode != prefs::HwAccel::Off)
                continue;
#endif
            m_hwAccel->addItem(hwAccelLabel(prefs::hwAccelFromString(id)), id);
        }
        m_hwAccel->setCurrentIndex(m_hwAccel->findData(prefs::hwAccelToString(prefs::hwAccel())));
        for (int i = 0; i < m_hwAccel->count(); ++i) {
            QString tip;
            switch (prefs::hwAccelFromString(m_hwAccel->itemData(i).toString())) {
            case prefs::HwAccel::Auto:
                tip = tr("Use the first method that works on this computer.");
                break;
            case prefs::HwAccel::Off:
                tip = tr("Decode on the processor only. Slower, but works everywhere.");
                break;
            case prefs::HwAccel::Vaapi:
                tip = tr("Decode on the graphics chip through VA-API, the usual way on Intel "
                         "and AMD graphics.");
                break;
            case prefs::HwAccel::Cuda:
                tip = tr("Decode on an NVIDIA graphics card with CUDA / NVDEC.");
                break;
            case prefs::HwAccel::Qsv:
                tip = tr("Decode on Intel graphics. On Linux this uses the same path as VA-API.");
                break;
            case prefs::HwAccel::Vulkan:
                tip = tr("Decode through Vulkan Video. Still experimental: try it only if the "
                         "other methods do not work.");
                break;
            }
            itemTip(m_hwAccel, i, tip);
        }
        m_hwAccel->setToolTip(tr("Which part of the computer decodes video files. Automatic "
                                 "picks what works on this machine; Off decodes on the "
                                 "processor only, which is slower but always works. The table "
                                 "below shows what was found."));
        form->addRow(tr("Hardware decoding"), m_hwAccel);

        m_table = new QTreeWidget;
        m_table->setObjectName(QStringLiteral("HwInfo"));
        m_table->setRootIsDecorated(false);
        m_table->setSelectionMode(QAbstractItemView::NoSelection);
        m_table->setFocusPolicy(Qt::NoFocus);
        m_table->setHeaderLabels({tr("API"), tr("Status"), tr("Codecs")});
        m_table->header()->setStretchLastSection(true);
        m_table->setWordWrap(false);
        m_table->setTextElideMode(Qt::ElideRight);
        auto* checking = new QTreeWidgetItem(m_table, {QString(), tr("Checking…")});
        checking->setFirstColumnSpanned(true);
        m_table->setToolTip(tr("The decoding methods found on this computer, whether each one "
                               "works, and the video formats it can decode. Hover a row for "
                               "the details."));
        form->addRow(tr("Available hardware"), m_table);

        // Probing opens GPU devices (up to ~1 s the first time): never on the GUI thread.
        auto* watcher = new QFutureWatcher<QList<media::HwDeviceInfo>>(this);
        connect(watcher, &QFutureWatcher<QList<media::HwDeviceInfo>>::finished, this,
            [this, watcher] { fill(watcher->result()); });
        if (!SettingsPage::indexing(parent))
            watcher->setFuture(QtConcurrent::run([] { return media::hwCapabilities(); }));
        fitHeight();
    }

    void apply() override
    {
        prefs::setHwAccel(prefs::hwAccelFromString(m_hwAccel->currentData().toString()));
        applyHwAccelPreference();
    }

private:
    void fill(const QList<media::HwDeviceInfo>& devices)
    {
        m_table->clear();
        for (const media::HwDeviceInfo& info : devices) {
            QString status = info.available ? tr("Available") : tr("Not available");
            if (info.available && !info.device.isEmpty())
                status += QStringLiteral(" (%1)").arg(info.device);
            auto* item = new QTreeWidgetItem(
                m_table, {info.name, status, info.codecs.join(QStringLiteral(", "))});
            QString tip = info.available ? info.codecs.join(QStringLiteral(", ")) : info.error;
            for (int column = 0; column < m_table->columnCount(); ++column)
                item->setToolTip(column, tip);
            if (!info.available)
                item->setForeground(1, palette().brush(QPalette::PlaceholderText));
        }
        if (devices.isEmpty())
            new QTreeWidgetItem(m_table, {tr("None"), tr("No hardware decoders found")});
        m_table->resizeColumnToContents(0);
        m_table->resizeColumnToContents(1);
        fitHeight();
    }

    /// The table is as tall as its rows (3 APIs), so the section needs no inner scrolling.
    void fitHeight()
    {
        const int rows = std::max(1, m_table->topLevelItemCount());
        const int rowHeight = std::max(m_table->sizeHintForRow(0), fontMetrics().height() + 6);
        m_table->setFixedHeight(m_table->header()->sizeHint().height() + rows * rowHeight
            + 2 * m_table->frameWidth() + metrics::kSpaceXs);
    }

    QComboBox* m_hwAccel = nullptr;
    QTreeWidget* m_table = nullptr;
};

// ---- System: Audio I/O ---------------------------------------------------------------

class AudioIoPage final : public SettingsPage
{
public:
    explicit AudioIoPage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* form = makeForm(this);
        m_device = new QComboBox;
        m_device->setObjectName(QStringLiteral("AudioOutputDevice"));
        form->addRow(tr("Output device"), m_device);
        hint(form, tr("Playback uses 48 kHz stereo. Automatic follows the system's output device "
                    "(for example headphones connected while playing). A chosen device is "
                    "used as soon as it is saved; while it is not connected, the system's "
                    "device plays instead."));
        if (!SettingsPage::indexing(parent))
            fillDevices(prefs::audioOutputDevice());

        m_speakers = new QComboBox;
        m_speakers->setObjectName(QStringLiteral("AudioSpeakers"));
        m_speakers->addItem(tr("Automatic"), QString());
        m_speakers->addItem(tr("Stereo"), QStringLiteral("stereo"));
        m_speakers->setCurrentIndex(std::max(
            0, m_speakers->findData(QSettings().value(QLatin1String(kSpeakerSetting)).toString())));
        m_speakers->setToolTip(tr("Automatic plays a 5.1 or 7.1 timeline on 5.1 or 7.1 speakers "
                                  "when the output device has them. Stereo always plays a "
                                  "stereo mix."));
        form->addRow(tr("Speakers"), m_speakers);

        // Voice-over (spec 75).
        m_input = new QComboBox;
        m_input->setObjectName(QStringLiteral("AudioInputDevice"));
        m_input->setToolTip(tr("The microphone or line input that voice-over records from. "
                               "Automatic uses the system's default input."));
        form->addRow(tr("Input device"), m_input);
        m_countIn = new QSpinBox;
        m_countIn->setObjectName(QStringLiteral("VoiceOverCountIn"));
        m_countIn->setRange(0, 10);
        m_countIn->setSuffix(tr(" s"));
        m_countIn->setSpecialValueText(tr("None"));
        m_countIn->setValue(prefs::voiceOverCountInSeconds());
        m_countIn->setToolTip(tr("Seconds of lead-in before a voice-over take starts, so you "
                                 "can get ready. None starts recording at once."));
        form->addRow(tr("Voice-over count-in"), m_countIn);
        m_latency = new QSpinBox;
        m_latency->setObjectName(QStringLiteral("VoiceOverLatency"));
        m_latency->setRange(-1000, 1000);
        m_latency->setSuffix(tr(" ms"));
        m_latency->setValue(prefs::voiceOverLatencyMs());
        m_latency->setToolTip(tr("Milliseconds added on top of the input's own delay when a "
                                 "voice-over take is placed on the timeline. Raise it if your "
                                 "voice comes in late."));
        form->addRow(tr("Voice-over extra latency"), m_latency);
        m_bits = new QComboBox;
        m_bits->setObjectName(QStringLiteral("VoiceOverBits"));
        m_bits->addItem(tr("24-bit"), 24);
        m_bits->addItem(tr("16-bit"), 16);
        itemTip(m_bits, 0, tr("More detail, larger files."));
        itemTip(m_bits, 1, tr("Smaller files, a little less detail."));
        m_bits->setCurrentIndex(std::max(0, m_bits->findData(prefs::voiceOverBits())));
        m_bits->setToolTip(tr("The sample size of the WAV file a voice-over take is saved as. "
                              "24-bit keeps more detail; 16-bit makes smaller files."));
        form->addRow(tr("Voice-over WAV format"), m_bits);
        hint(form, tr("Voice-over records onto an armed audio track (the R button of the track) "
                    "while the timeline plays. The input is only heard if you switch on "
                    "Monitor Input (right-click R), so use headphones. Kinoklip measures the "
                    "delay of the sound devices to line the take up with "
                    "the picture; raise the extra latency if your voice comes in late."));
        if (SettingsPage::indexing(parent))
            return;
        fillInputs(prefs::audioInputDevice());
        // Devices connected or removed (and a new system default) while the dialog is open.
        connect(AudioDeviceMonitor::instance(), &AudioDeviceMonitor::outputsChanged, this,
            [this] { fillDevices(m_device->currentData().toString()); });
    }

    void apply() override
    {
        QSettings().setValue(QLatin1String(prefs::kAudioOutputDevice), m_device->currentData());
        QSettings().setValue(QLatin1String(kSpeakerSetting), m_speakers->currentData());
        QSettings s;
        s.setValue(QLatin1String(prefs::kAudioInputDevice), m_input->currentData());
        s.setValue(QLatin1String(prefs::kVoiceOverCountIn), m_countIn->value());
        s.setValue(QLatin1String(prefs::kVoiceOverLatencyMs), m_latency->value());
        s.setValue(QLatin1String(prefs::kVoiceOverBits), m_bits->currentData());
        // Every playback output switches now, also in the middle of a play.
        AudioDeviceMonitor::instance()->reloadPreference();
    }

private:
    /// Rebuilds the list from the connected outputs and selects @p selectedId ("" = Automatic).
    void fillDevices(const QString& selectedId)
    {
        const AudioDeviceMonitor* monitor = AudioDeviceMonitor::instance();
        const QSignalBlocker blocker(m_device);
        m_device->clear();
        const QAudioDevice systemDefault = monitor->systemDefault();
        m_device->addItem(systemDefault.isNull()
                ? tr("Automatic (no output device)")
                : tr("Automatic (%1)").arg(systemDefault.description()),
            QString());
        for (const QAudioDevice& device : monitor->outputs())
            m_device->addItem(device.description(), QString::fromUtf8(device.id()));
        int index = m_device->findData(selectedId);
        if (index < 0 && !selectedId.isEmpty()) {
            m_device->addItem(tr("%1 (not connected)").arg(selectedId), selectedId);
            index = m_device->count() - 1;
        }
        m_device->setCurrentIndex(std::max(0, index));
    }

    /// Rebuilds the recording input list; @p selectedId "" = the system's default input.
    void fillInputs(const QString& selectedId)
    {
        m_input->clear();
        const QList<AudioInputDevice> devices = systemAudioInputs();
        m_input->addItem(devices.isEmpty() ? tr("Automatic (no input device)")
                                           : tr("Automatic (%1)").arg(devices.first().description),
            QString());
        for (const AudioInputDevice& d : devices)
            m_input->addItem(d.description, QString::fromUtf8(d.id));
        int index = m_input->findData(selectedId);
        if (index < 0 && !selectedId.isEmpty()) {
            m_input->addItem(tr("%1 (not connected)").arg(selectedId), selectedId);
            index = m_input->count() - 1;
        }
        m_input->setCurrentIndex(std::max(0, index));
    }

    QComboBox* m_speakers = nullptr;
    QComboBox* m_device = nullptr;
    QComboBox* m_input = nullptr;
    QSpinBox* m_countIn = nullptr;
    QSpinBox* m_latency = nullptr;
    QComboBox* m_bits = nullptr;
};

// ---- User: UI Settings ---------------------------------------------------------------

/// Interface scale. Colour theme and widget style are on the "appearance" page registered by
/// the application's theme (src/app/Theme) into the same section.
class InterfacePage final : public SettingsPage
{
public:
    explicit InterfacePage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* form = makeForm(this);
        m_scale = new QComboBox;
        m_scale->setObjectName(QStringLiteral("UiScale"));
        m_scale->addItem(tr("Automatic (system)"), QStringLiteral("auto"));
        for (const QString& value : uiScaleFactors()) {
            m_scale->addItem(QStringLiteral("%1%").arg(qRound(value.toDouble() * 100)), value);
        }
        const QString scale
            = QSettings().value(QLatin1String(prefs::kUiScale), QStringLiteral("auto")).toString();
        m_scale->setCurrentIndex(std::max(0, m_scale->findData(scale)));
        itemTip(m_scale, 0, tr("Use the scale the system is set to."));
        m_scale->setToolTip(tr("Makes the whole window larger or smaller. Automatic follows "
                               "the system's setting. A change applies after a restart."));
        form->addRow(tr("Interface scale"), m_scale);

        // Resolve: Preferences > User > UI Settings > Language (also needs a restart).
        m_language = new QComboBox;
        m_language->setObjectName(QStringLiteral("Language"));
        m_language->addItem(tr("System default"), QStringLiteral("system"));
        for (const i18n::Language& language : i18n::languages())
            m_language->addItem(language.name, language.code); // each in its own language
        const QString language = QSettings()
                                     .value(QLatin1String(i18n::kLanguageKey), QStringLiteral("system"))
                                     .toString();
        m_language->setCurrentIndex(std::max(0, m_language->findData(language)));
        itemTip(m_language, 0, tr("Use the language of the computer, if Kinoklip has it."));
        m_language->setToolTip(tr("The language of menus and dialogs. System default follows "
                                  "the computer's language. A change applies after a restart."));
        form->addRow(tr("Language"), m_language);

        // Issue 78 (spec 282): the page a project opens on.
        m_startPage = new QComboBox;
        m_startPage->setObjectName(QStringLiteral("StartPage"));
        m_startPage->addItem(tr("Last used page"), QStringLiteral("last"));
        const std::pair<const char*, QString> startPages[] = {{"media", tr("Media")},
            {"cut", tr("Cut")}, {"edit", tr("Edit")}, {"compositing", tr("Compositing")},
            {"color", tr("Color")}, {"audio", tr("Audio")}, {"deliver", tr("Deliver")}};
        for (const auto& [id, name] : startPages)
            m_startPage->addItem(name, QLatin1String(id));
        m_startPage->setCurrentIndex(std::max(0, m_startPage->findData(prefs::startPage())));
        itemTip(m_startPage, 0, tr("A project opens on the page it was last on, as in DaVinci "
                                   "Resolve. The page is saved with the project."));
        m_startPage->setToolTip(tr("The page a project shows when it is opened. Last used page "
                                   "goes back to where you left the project; a page name always "
                                   "opens on that page."));
        form->addRow(tr("Open projects on"), m_startPage);

        // Our own (Resolve has one arrangement): shorter menus grouped by task (spec 82).
        m_menuLayout = new QComboBox;
        m_menuLayout->setObjectName(QStringLiteral("MenuLayout"));
        m_menuLayout->addItem(tr("Resolve"), menulayout::layoutId(menulayout::Layout::Resolve));
        m_menuLayout->addItem(
            tr("Streamlined"), menulayout::layoutId(menulayout::Layout::Streamlined));
        itemTip(m_menuLayout, 0, tr("The menus as in DaVinci Resolve."));
        itemTip(m_menuLayout, 1, tr("Shorter menus grouped by task, with plain names."));
        m_menuLayout->setCurrentIndex(
            std::max(0, m_menuLayout->findData(menulayout::layoutId(menulayout::layout()))));
        form->addRow(tr("Menu layout"), m_menuLayout);
        hint(form, tr("Resolve: the menus as in DaVinci Resolve. Streamlined: shorter menus, "
                    "grouped by task, with plain names. The commands and their keys are the "
                    "same."));

        // Interface font (spec 142): Open Sans as in Resolve, or the platform's font.
        m_interfaceFont = new QComboBox;
        m_interfaceFont->setObjectName(QStringLiteral("InterfaceFont"));
        m_interfaceFont->addItem(
            tr("Resolve (Open Sans)"), uifonts::choiceId(uifonts::Choice::Resolve));
        m_interfaceFont->addItem(tr("System font"), uifonts::choiceId(uifonts::Choice::System));
        itemTip(m_interfaceFont, 0, tr("Open Sans, the font of DaVinci Resolve, in Resolve's sizes."));
        itemTip(m_interfaceFont, 1, tr("The font the desktop is set to, as before."));
        m_interfaceFont->setCurrentIndex(std::max(
            0, m_interfaceFont->findData(uifonts::choiceId(uifonts::choice()))));
        m_interfaceFont->setToolTip(tr("The font of menus, panels, the timeline and the "
                                       "timecodes. Resolve uses Open Sans (included with "
                                       "Kinoklip). A change applies at once."));
        form->addRow(tr("Interface font"), m_interfaceFont);
        hint(form, tr("Resolve (Open Sans): the font and text sizes of DaVinci Resolve. System "
                    "font: the font the desktop is set to. The change applies at once; text "
                    "drawn into titles and exports is not affected."));

        // Issue 33: the text alone larger or smaller, without scaling the whole window.
        m_fontSize = new QComboBox;
        m_fontSize->setObjectName(QStringLiteral("InterfaceFontSize"));
        for (const int percent : {80, 90, 100, 110, 125, 150})
            m_fontSize->addItem(QStringLiteral("%1%").arg(percent), percent / 100.0);
        m_fontSize->setCurrentIndex(std::max(
            0, m_fontSize->findData(std::round(uifonts::sizeFactor() * 100) / 100.0)));
        m_fontSize->setToolTip(tr("The size of the text in menus, panels, the timeline and the "
                                  "timecodes, without changing the rest of the window (use "
                                  "Interface scale for that). A change applies at once."));
        form->addRow(tr("Interface font size"), m_fontSize);

        // Issue 40 (spec 267): the panel's title shares its toolbar row, one row less.
        m_compactHeaders = new QCheckBox(tr("Compact panel headers"));
        m_compactHeaders->setObjectName(QStringLiteral("CompactPanelHeaders"));
        m_compactHeaders->setChecked(PanelFrame::compactHeaders());
        m_compactHeaders->setToolTip(tr("Panels with a toolbar row of their own (the Media Pool) "
                                        "show their title in that row instead of a row of their "
                                        "own, which saves height. It applies while the panel is "
                                        "wide enough for both, so that every control stays "
                                        "reachable; a narrower panel keeps two rows."));
        form->addRow(tr("Panels"), m_compactHeaders);

        // Issue 68 (spec 270): light, eased motion in the whole interface.
        m_smooth = new QCheckBox(tr("Smooth motion"));
        m_smooth->setObjectName(QStringLiteral("SmoothMotion"));
        m_smooth->setChecked(prefs::smoothMotionEnabled());
        m_smooth->setToolTip(tr("Scrolling and zooming with the wheel ease in and out, Inspector "
                                "sections slide open and shut, buttons fade when the pointer "
                                "touches them and panels fade in. Turn it off for an interface "
                                "that moves at once. Off as well when the desktop asks for "
                                "reduced motion or KK_REDUCED_MOTION=1 is set."));
        form->addRow(tr("Motion"), m_smooth);

        // v2.2: small tweens of timeline edits (src/ui/common/UiAnimation.h).
        m_animate = new QCheckBox(tr("Animate timeline edits"));
        m_animate->setObjectName(QStringLiteral("AnimateTimelineEdits"));
        m_animate->setChecked(prefs::animationsEnabled());
        m_animate->setToolTip(tr("Clips slide, appear and fade after edits, cuts flash and the "
                                 "playhead glides on jumps. Turn it off for an instant "
                                 "timeline."));
        form->addRow(tr("Animations"), m_animate);
        m_speed = new QSlider(Qt::Horizontal);
        m_speed->setObjectName(QStringLiteral("AnimationSpeed"));
        // Steps of 0.25 from 0.5x (slower) to 2x (faster).
        m_speed->setRange(kMinSpeedStep, kMaxSpeedStep);
        m_speed->setPageStep(1);
        m_speed->setTickPosition(QSlider::TicksBelow);
        m_speed->setValue(int(std::lround(prefs::animationSpeed() / kSpeedStep)));
        m_speed->setEnabled(m_animate->isChecked());
        m_speed->setToolTip(tr("How fast the timeline animations run, from half speed to double "
                               "speed. Only used while animations are on."));
        auto* speedLabel = new QLabel;
        auto showSpeed = [this, speedLabel] {
            speedLabel->setText(tr("%1x").arg(m_speed->value() * kSpeedStep));
        };
        // A fixed width that fits the widest value, so the slider does not move while the
        // text changes between "2x" and "1.25x".
        int speedWidth = 0;
        for (int v = kMinSpeedStep; v <= kMaxSpeedStep; ++v)
            speedWidth = std::max(speedWidth, speedLabel->fontMetrics().horizontalAdvance(
                                                  tr("%1x").arg(v * kSpeedStep)));
        speedLabel->setFixedWidth(speedWidth + 2);
        speedLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        showSpeed();
        connect(m_speed, &QSlider::valueChanged, this, showSpeed);
        connect(m_animate, &QCheckBox::toggled, m_speed, &QWidget::setEnabled);
        auto* speedRow = new QHBoxLayout;
        speedRow->addWidget(m_speed, 1);
        speedRow->addWidget(speedLabel);
        form->addRow(tr("Animation speed"), speedRow);
        hint(form, tr("Clips slide, appear and fade after edits, cuts flash and the playhead "
                    "glides on jumps. The timeline itself changes at once. The desktop's "
                    "animation speed applies as well."));

        // Our own (Resolve has none): HandBrake-style "Render complete" (spec 45.5).
        m_renderNotify = new QCheckBox(tr("Show a system notification when renders finish"));
        m_renderNotify->setObjectName(QStringLiteral("RenderNotifications"));
        m_renderNotify->setChecked(prefs::renderNotificationsEnabled());
        m_renderNotify->setToolTip(tr("Shows a notification from the desktop when a render "
                                      "finishes, so you can work in another window meanwhile."));
        form->addRow(tr("Notifications"), m_renderNotify);
    }

    void apply() override
    {
        if (QSettings().value(QLatin1String(prefs::kUiScale), QStringLiteral("auto")).toString()
            != m_scale->currentData().toString())
            PreferencesDialog::restartNeededFor(tr("Interface scale"));
        QSettings().setValue(QLatin1String(prefs::kUiScale), m_scale->currentData().toString());
        const QString language = m_language->currentData().toString();
        const QString previous =
            QSettings().value(QLatin1String(i18n::kLanguageKey), QStringLiteral("system")).toString();
        QSettings().setValue(QLatin1String(i18n::kLanguageKey), language);
        if (language != previous)
            PreferencesDialog::restartNeededFor(tr("Language"));
        prefs::setStartPage(m_startPage->currentData().toString());
        menulayout::setLayout(menulayout::layoutFromId(m_menuLayout->currentData().toString()));
        if (m_interfaceFont->currentData().toString() != uifonts::choiceId(uifonts::choice()))
            uifonts::setChoice(uifonts::choiceFromId(m_interfaceFont->currentData().toString()));
        uifonts::setSizeFactor(m_fontSize->currentData().toDouble());
        if (m_compactHeaders->isChecked() != PanelFrame::compactHeaders())
            PanelFrame::setCompactHeaders(m_compactHeaders->isChecked());
        prefs::setSmoothMotionEnabled(m_smooth->isChecked());
        smoothmotion::reload(); // live
        prefs::setAnimationsEnabled(m_animate->isChecked());
        prefs::setAnimationSpeed(m_speed->value() * kSpeedStep);
        prefs::setRenderNotificationsEnabled(m_renderNotify->isChecked());
        uianim::reload(); // live: every timeline view follows at once
    }

private:
    static constexpr double kSpeedStep = 0.25;
    static constexpr int kMinSpeedStep = 2; ///< 0.5x
    static constexpr int kMaxSpeedStep = 8; ///< 2x
    QComboBox* m_scale = nullptr;
    QComboBox* m_language = nullptr;
    QComboBox* m_startPage = nullptr;
    QComboBox* m_menuLayout = nullptr;
    QComboBox* m_interfaceFont = nullptr;
    QComboBox* m_fontSize = nullptr;
    QCheckBox* m_compactHeaders = nullptr;
    QCheckBox* m_smooth = nullptr;
    QCheckBox* m_animate = nullptr;
    QSlider* m_speed = nullptr;
    QCheckBox* m_renderNotify = nullptr;
};

// ---- User: Project Save and Load -----------------------------------------------------

class ProjectSavePage final : public SettingsPage
{
public:
    explicit ProjectSavePage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* form = makeForm(this);
        m_autosave = new QSpinBox;
        m_autosave->setObjectName(QStringLiteral("AutosaveMinutes"));
        m_autosave->setRange(0, kMaxAutosaveMinutes);
        m_autosave->setSuffix(tr(" min"));
        m_autosave->setSpecialValueText(tr("Off"));
        m_autosave->setValue(prefs::autosaveMinutes());
        m_autosave->setToolTip(tr("How often the open project is saved to the autosave folder "
                                  "in the background. Off turns autosave off."));
        form->addRow(tr("Autosave every"), m_autosave);
        const QString folder = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + QStringLiteral("/autosave");
        auto* location = note(QDir::toNativeSeparators(folder));
        location->setTextInteractionFlags(Qt::TextSelectableByMouse);
        location->setToolTip(tr("The folder where autosaved copies of your projects are kept."));
        form->addRow(tr("Autosave location"), location);

        // Project library (the Project Manager's folder) and what start-up shows.
        m_library = new QLineEdit(prefs::projectLibraryDirectoryOverride());
        m_library->setObjectName(QStringLiteral("ProjectLibraryDirectory"));
        m_library->setPlaceholderText(
            QDir::toNativeSeparators(prefs::projectLibraryDefaultDirectory()));
        m_library->setToolTip(tr("The folder the Project Manager lists projects from, with its "
                                 "sub-folders. Empty uses the default folder."));
        auto* browse = new QPushButton(tr("Browse"));
        browse->setToolTip(tr("Choose the project library folder."));
        auto* reset = new QPushButton(tr("Default"));
        reset->setToolTip(tr("Go back to the default project library folder."));
        auto* row = new QWidget;
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(metrics::kSpaceS);
        layout->addWidget(m_library, 1);
        layout->addWidget(browse);
        layout->addWidget(reset);
        form->addRow(tr("Project library location"), row);
        hint(form, tr("The Project Manager lists the projects in this folder and its sub-folders. "
                    "Projects saved elsewhere appear under Recent Projects."));
        connect(browse, &QPushButton::clicked, this, [this] {
            const QString dir
                = platform::getExistingDirectory(this, tr("Project Library Location"), QString(),
                    m_library->text().isEmpty() ? prefs::projectLibraryDefaultDirectory()
                                                : m_library->text());
            if (!dir.isEmpty())
                m_library->setText(QDir::toNativeSeparators(dir));
        });
        connect(reset, &QPushButton::clicked, m_library, &QLineEdit::clear);
        m_startup = new QComboBox;
        m_startup->setObjectName(QStringLiteral("StartupAction"));
        m_startup->addItem(tr("Show the Project Manager"), int(prefs::StartupAction::ProjectManager));
        m_startup->addItem(tr("Reopen the last project"), int(prefs::StartupAction::LastProject));
        m_startup->addItem(tr("Start New Project"), int(prefs::StartupAction::NewProject));
        itemTip(m_startup, 0, tr("Start with the Project Manager, where you pick a project."));
        itemTip(m_startup, 1, tr("Start by opening the project you worked on last."));
        itemTip(m_startup, 2, tr("Start with a new, empty untitled project."));
        m_startup->setCurrentIndex(m_startup->findData(int(prefs::startupAction())));
        m_startup->setToolTip(tr("What Kinoklip does when it starts: show the Project Manager "
                                 "to pick a project, open the project you worked on last, or "
                                 "start a new project."));
        form->addRow(tr("At start-up"), m_startup);
    }

    void apply() override
    {
        prefs::setAutosaveMinutes(m_autosave->value());
        prefs::setProjectLibraryDirectory(QDir::fromNativeSeparators(m_library->text().trimmed()));
        prefs::setStartupAction(prefs::StartupAction(m_startup->currentData().toInt()));
    }

private:
    QSpinBox* m_autosave = nullptr;
    QLineEdit* m_library = nullptr;
    QComboBox* m_startup = nullptr;
};

// ---- User: Editing -------------------------------------------------------------------

/// The keys of core/EditBehaviour (group "edit/") plus the timeline zoom anchor.
class EditingPage final : public SettingsPage
{
public:
    explicit EditingPage(QWidget* parent)
        : SettingsPage(parent)
    {
        const EditBehaviour b = EditBehaviour::fromSettings();
        auto* form = makeForm(this);
        m_still = secondsSpin(b.stillSeconds);
        m_still->setObjectName(QStringLiteral("StillSeconds"));
        m_still->setToolTip(tr("How long a photo or other still image is when you put it on "
                               "the timeline."));
        form->addRow(tr("Standard still duration"), m_still);
        m_generator = secondsSpin(b.generatorSeconds);
        m_generator->setObjectName(QStringLiteral("GeneratorSeconds"));
        m_generator->setToolTip(tr("How long a new title or generator clip is when you add it "
                                   "to the timeline."));
        form->addRow(tr("Standard title and generator duration"), m_generator);
        m_transition = secondsSpin(b.transitionSeconds);
        m_transition->setObjectName(QStringLiteral("TransitionSeconds"));
        m_transition->setToolTip(
            tr("The starting value of new projects. Each project keeps its own "
               "standard transition and duration in Project Settings > "
               "General Options."));
        form->addRow(tr("Standard transition duration"), m_transition);
        m_newKeyInterp = new QComboBox;
        m_newKeyInterp->setObjectName(QStringLiteral("NewKeyInterp"));
        for (const auto& [interp, name] :
            {std::pair {Interp::Linear, tr("Linear")}, std::pair {Interp::EaseIn, tr("Ease In")},
                std::pair {Interp::EaseOut, tr("Ease Out")},
                std::pair {Interp::EaseInOut, tr("Ease In and Out")},
                std::pair {Interp::Smooth, tr("Smooth (Bezier)")},
                std::pair {Interp::Hold, tr("Static (Hold)")}})
            m_newKeyInterp->addItem(name, int(interp));
        for (int i = 0; i < m_newKeyInterp->count(); ++i)
            itemTip(m_newKeyInterp, i,
                tr("New keyframes use the \"%1\" curve between keyframes.")
                    .arg(m_newKeyInterp->itemText(i)));
        m_newKeyInterp->setCurrentIndex(
            std::max(0, m_newKeyInterp->findData(int(defaultKeyInterp()))));
        m_newKeyInterp->setToolTip(tr("The type of every keyframe you add. Right-click a "
                                      "keyframe and choose Set as Default for New Keyframes "
                                      "to change it from there."));
        form->addRow(tr("New keyframes"), m_newKeyInterp);
        m_nudge = new QSpinBox;
        m_nudge->setObjectName(QStringLiteral("MultiFrameNudge"));
        m_nudge->setRange(1, kMaxNudgeFrames);
        m_nudge->setSuffix(tr(" frames"));
        m_nudge->setValue(b.multiFrameNudge);
        m_nudge->setToolTip(tr("How many frames the fast nudge commands move a clip or a "
                               "trim at a time."));
        form->addRow(tr("Fast nudge"), m_nudge);
        m_holdTool = new QCheckBox(tr("Holding a tool key switches back on release"));
        m_holdTool->setObjectName(QStringLiteral("HoldToolKey"));
        m_holdTool->setChecked(EditBehaviour::holdToolKey());
        m_holdTool->setToolTip(tr("On: a short press of a tool's key selects the tool; holding "
                                  "the key uses it only until you let go. Off: every press "
                                  "selects the tool."));
        form->addRow(tr("Tools"), m_holdTool);

        m_zoom = new QComboBox;
        m_zoom->setObjectName(QStringLiteral("ZoomAnchor"));
        m_zoom->addItem(tr("Playhead"), QStringLiteral("playhead"));
        m_zoom->addItem(tr("Mouse pointer"), QStringLiteral("mouse"));
        m_zoom->setCurrentIndex(prefs::zoomAroundMouse() ? 1 : 0);
        m_zoom->setToolTip(tr("The point the timeline keeps in place when you zoom with the "
                              "mouse wheel: the playhead, or the spot under the mouse "
                              "pointer. Zooming with the keyboard always uses the playhead."));
        itemTip(m_zoom, 0, tr("The timeline zooms around the playhead."));
        itemTip(m_zoom, 1, tr("The timeline zooms around the spot under the mouse pointer."));
        form->addRow(tr("Timeline zooms around"), m_zoom);
        m_wheel = new QComboBox;
        m_wheel->setObjectName(QStringLiteral("WheelScheme"));
        m_wheel->addItem(tr("Resolve (Alt zooms, Ctrl scrolls time, Shift track height)"),
            int(WheelScheme::Resolve));
        m_wheel->addItem(tr("Classic (Ctrl zooms, Shift scrolls time)"), int(WheelScheme::Classic));
        m_wheel->addItem(
            tr("Zoom (wheel zooms, Ctrl scrolls time, Alt scrolls tracks)"), int(WheelScheme::Zoom));
        m_wheel->setCurrentIndex(m_wheel->findData(int(b.wheelScheme)));
        m_wheel->setToolTip(tr("Which keys change what the mouse wheel does in the timeline."));
        itemTip(m_wheel, 0, tr("As in DaVinci Resolve: Alt zooms, Ctrl scrolls in time, Shift "
                               "changes the track height."));
        itemTip(m_wheel, 1, tr("Ctrl zooms and Shift scrolls in time, as in most editors."));
        itemTip(m_wheel, 2,
            tr("The wheel alone zooms the timeline; Ctrl scrolls in time, Alt scrolls the tracks, "
               "Shift changes the track height."));
        form->addRow(tr("Mouse wheel"), m_wheel);

        m_threePoint = new QCheckBox(tr("Use timeline in and out points for source edits"));
        m_threePoint->setChecked(b.threePointEditing);
        m_threePoint->setToolTip(tr("On: Insert, Overwrite and the other source edits go "
                                    "between the timeline's in and out points when they are "
                                    "set. Off: they always go at the playhead."));
        form->addRow(tr("Three-point editing"), m_threePoint);
        m_rippleGap = new QCheckBox(tr("Close the gap under the playhead when nothing is "
                                       "selected"));
        m_rippleGap->setChecked(b.rippleDeleteGapAtPlayhead);
        m_rippleGap->setToolTip(tr("On: Ripple Delete with nothing selected closes the gap "
                                   "under the playhead. Off: it does nothing until you select "
                                   "the gap."));
        form->addRow(tr("Ripple delete"), m_rippleGap);
        // Off by default, keeping spec 10.5 (see 49.6 for what is known of Resolve).
        m_rippleClip = new QCheckBox(tr("Delete the clips under the playhead on the selected "
                                        "tracks when nothing is selected"));
        m_rippleClip->setObjectName(QStringLiteral("RippleDeleteClipAtPlayhead"));
        m_rippleClip->setChecked(b.rippleDeleteClipAtPlayhead);
        m_rippleClip->setToolTip(tr("On: Ripple Delete with nothing selected removes the clips "
                                    "under the playhead on the selected tracks and closes the "
                                    "gap. Off: it does nothing."));
        form->addRow(QString(), m_rippleClip);
        m_rollAtCut = new QCheckBox(tr("Selection tool rolls at the middle of an edit"));
        m_rollAtCut->setChecked(b.selectToolRollsAtCut);
        m_rollAtCut->setToolTip(tr("On: dragging exactly at the cut between two touching clips "
                                   "with the Selection tool moves the cut (a roll). Off: it "
                                   "trims only one side."));
        form->addRow(tr("Trimming"), m_rollAtCut);
        m_slideInName = new QCheckBox(tr("Trim tool slides in the clip name bar"));
        m_slideInName->setChecked(b.trimToolSlideInNameBar);
        m_slideInName->setToolTip(tr("On: with the Trim tool, dragging the upper part of a "
                                     "clip (its name bar) slides it and dragging the rest "
                                     "slips it. Off: the whole clip slips."));
        form->addRow(QString(), m_slideInName);
        m_twoUpLook = new QCheckBox(tr("Trim view shows effects and transforms (slower)"));
        m_twoUpLook->setObjectName(QStringLiteral("TwoUpProgramLook"));
        m_twoUpLook->setChecked(b.twoUpProgramLook);
        m_twoUpLook->setToolTip(tr("On: the two pictures of the trim view show the clips with "
                                   "their effects and transforms. This looks right but lags "
                                   "behind fast drags. Off: the plain pictures."));
        form->addRow(QString(), m_twoUpLook);
        m_syncLockNew = new QCheckBox(tr("Sync Lock on new tracks"));
        m_syncLockNew->setObjectName(QStringLiteral("SyncLockNewTracks"));
        m_syncLockNew->setChecked(EditBehaviour::syncLockNewTracks());
        m_syncLockNew->setToolTip(tr("Tracks you add from now on start with Sync Lock on, so "
                                     "their clips stay in step with the others when you ripple "
                                     "edit. Existing tracks keep their setting."));
        form->addRow(tr("Tracks"), m_syncLockNew);
        // Off by default: a transition is limited by the clips' handles (issue 45).
        m_transitionFreeze = new QCheckBox(tr("Transitions without enough media use freeze frames"));
        m_transitionFreeze->setObjectName(QStringLiteral("TransitionFreezeFrames"));
        m_transitionFreeze->setChecked(b.transitionFreezeFrames);
        m_transitionFreeze->setToolTip(tr("On: a transition may be longer than the media the "
                                          "clips have beyond the cut; the missing frames hold "
                                          "the outgoing clip's last frame and the incoming "
                                          "clip's first frame instead of showing the track "
                                          "below. Off: the clips are trimmed to make room, "
                                          "so both play through the transition."));
        form->addRow(tr("Transitions"), m_transitionFreeze);
        // Switching it changes how transitions made with the other setting play: they keep their
        // length, the frames beyond the media hold (on) or the track below shows (off). Said once
        // when the box is first toggled (#52).
        auto* freezeNotice = new QLabel(
            tr("Existing transitions keep their length. Where a clip has no media left, on holds "
               "its first or last frame; off shows the track below."));
        freezeNotice->setObjectName(QStringLiteral("TransitionFreezeNotice"));
        freezeNotice->setWordWrap(true);
        freezeNotice->hide();
        form->addRow(QString(), freezeNotice);
        connect(m_transitionFreeze, &QCheckBox::toggled, freezeNotice, &QLabel::show);
        m_transitionTrimAsk = new QCheckBox(tr("Ask before trimming clips for a transition"));
        m_transitionTrimAsk->setObjectName(QStringLiteral("TransitionTrimAsk"));
        m_transitionTrimAsk->setChecked(EditBehaviour::askBeforeTrimmingForTransition());
        m_transitionTrimAsk->setToolTip(tr("Off: clips with too little media beyond the cut are "
                                           "trimmed without asking when you add a transition."));
        form->addRow(QString(), m_transitionTrimAsk);
        m_overlapTransitions = new QCheckBox(tr("Overlap transitions (ripple following clips)"));
        m_overlapTransitions->setObjectName(QStringLiteral("OverlapTransitions"));
        m_overlapTransitions->setChecked(EditBehaviour::overlapTransitions());
        m_overlapTransitions->setToolTip(tr("On: the length of a transition is an overlap of the "
                                            "two clips. Making it longer pulls the second clip and "
                                            "everything after it to the left, making it shorter "
                                            "pushes them to the right, while you drag the edge or "
                                            "change the duration in the Inspector. Off: the "
                                            "length changes only the transition, as in DaVinci "
                                            "Resolve."));
        form->addRow(QString(), m_overlapTransitions);
    }

    void apply() override
    {
        QSettings s;
        s.setValue(QStringLiteral("edit/stillSeconds"), m_still->value());
        s.setValue(QStringLiteral("edit/generatorSeconds"), m_generator->value());
        s.setValue(QStringLiteral("edit/transitionSeconds"), m_transition->value());
        setDefaultKeyInterp(Interp(m_newKeyInterp->currentData().toInt()));
        s.setValue(QStringLiteral("edit/multiFrameNudge"), m_nudge->value());
        s.setValue(QStringLiteral("edit/threePointEditing"), m_threePoint->isChecked());
        s.setValue(QStringLiteral("edit/rippleDeleteGapAtPlayhead"), m_rippleGap->isChecked());
        s.setValue(QStringLiteral("edit/rippleDeleteClipAtPlayhead"), m_rippleClip->isChecked());
        s.setValue(QStringLiteral("edit/selectToolRollsAtCut"), m_rollAtCut->isChecked());
        s.setValue(QStringLiteral("edit/trimToolSlideInNameBar"), m_slideInName->isChecked());
        s.setValue(QStringLiteral("edit/twoUpProgramLook"), m_twoUpLook->isChecked());
        s.setValue(QStringLiteral("edit/syncLockNewTracks"), m_syncLockNew->isChecked());
        s.setValue(QStringLiteral("edit/transitionFreezeFrames"), m_transitionFreeze->isChecked());
        s.setValue(QStringLiteral("edit/transitionTrimAsk"), m_transitionTrimAsk->isChecked());
        s.setValue(QStringLiteral("edit/overlapTransitions"), m_overlapTransitions->isChecked());
        s.setValue(QStringLiteral("edit/holdToolKey"), m_holdTool->isChecked());
        EditBehaviour::setZoomAnchor(m_zoom->currentData().toString() == QLatin1String("mouse")
                ? ZoomAnchor::Cursor
                : ZoomAnchor::Playhead);
        EditBehaviour::setWheelScheme(WheelScheme(m_wheel->currentData().toInt()));
    }

private:
    QDoubleSpinBox* m_still = nullptr;
    QDoubleSpinBox* m_generator = nullptr;
    QDoubleSpinBox* m_transition = nullptr;
    QSpinBox* m_nudge = nullptr;
    QComboBox* m_newKeyInterp = nullptr;
    QComboBox* m_wheel = nullptr;
    QComboBox* m_zoom = nullptr;
    QCheckBox* m_holdTool = nullptr;
    QCheckBox* m_threePoint = nullptr;
    QCheckBox* m_twoUpLook = nullptr;
    QCheckBox* m_rippleGap = nullptr;
    QCheckBox* m_rippleClip = nullptr;
    QCheckBox* m_rollAtCut = nullptr;
    QCheckBox* m_slideInName = nullptr;
    QCheckBox* m_syncLockNew = nullptr;
    QCheckBox* m_transitionFreeze = nullptr;
    QCheckBox* m_transitionTrimAsk = nullptr;
    QCheckBox* m_overlapTransitions = nullptr;
};

// ---- User: Timeline and Media Pool ---------------------------------------------------

/// Timeline tabs, the ruler, the default smart bins and where imports go (split off the
/// Editing page so that one fits a 768 px high screen without a scroll bar).
class TimelinePage final : public SettingsPage
{
public:
    explicit TimelinePage(QWidget* parent)
        : SettingsPage(parent)
    {
        const EditBehaviour b = EditBehaviour::fromSettings();
        auto* form = makeForm(this);
        m_tabs = new QCheckBox(tr("Show open timelines as tabs"));
        m_tabs->setObjectName(QStringLiteral("TimelineTabs"));
        m_tabs->setToolTip(tr("Off: one timeline at a time, chosen from a drop-down above "
                              "the timeline"));
        m_tabs->setChecked(b.timelineTabs);
        form->addRow(tr("Timelines"), m_tabs);
        m_smartBins = new QCheckBox(tr("Show the default smart bins (Video, Audio, Stills, "
                                       "Timelines)"));
        m_smartBins->setObjectName(QStringLiteral("DefaultSmartBins"));
        m_smartBins->setChecked(prefs::showDefaultSmartBins());
        m_smartBins->setToolTip(tr("Shows the built-in smart bins that collect your Video, "
                                   "Audio, Stills and Timelines by themselves. Your own smart "
                                   "bins are not affected."));
        form->addRow(tr("Media pool"), m_smartBins);
        m_importTarget = new QComboBox;
        m_importTarget->setObjectName(QStringLiteral("ImportTarget"));
        m_importTarget->addItem(tr("Current bin"), false);
        m_importTarget->addItem(tr("Master bin"), true);
        m_importTarget->setToolTip(tr("Where File > Import, the Media page's Add to Media Pool, "
                                      "drops onto the media pool and timeline drops put new "
                                      "media. A drop onto a bin always goes into that bin."));
        itemTip(m_importTarget, 0, tr("New media goes into the bin that is open."));
        itemTip(m_importTarget, 1, tr("New media always goes into the Master bin."));
        m_importTarget->setCurrentIndex(prefs::importIntoMasterBin() ? 1 : 0);
        form->addRow(tr("Import new media into"), m_importTarget);
        m_rulerJumps = new QCheckBox(tr("Pressing the ruler moves the playhead there at once"));
        m_rulerJumps->setObjectName(QStringLiteral("RulerPressJumpsPlayhead"));
        m_rulerJumps->setToolTip(tr("On (Resolve): the playhead jumps to a press anywhere in "
                                    "the ruler and follows the drag. Off: only a click "
                                    "without moving the mouse jumps it; drag the playhead's "
                                    "head to scrub."));
        m_rulerJumps->setChecked(b.rulerPressJumpsPlayhead);
        form->addRow(tr("Timeline ruler"), m_rulerJumps);
    }

    void apply() override
    {
        EditBehaviour::setTimelineTabs(m_tabs->isChecked());
        prefs::setShowDefaultSmartBins(m_smartBins->isChecked());
        prefs::setImportIntoMasterBin(m_importTarget->currentData().toBool());
        EditBehaviour::setRulerPressJumpsPlayhead(m_rulerJumps->isChecked());
    }

private:
    QCheckBox* m_tabs = nullptr;
    QCheckBox* m_smartBins = nullptr;
    QComboBox* m_importTarget = nullptr;
    QCheckBox* m_rulerJumps = nullptr;
};

// ---- User: Playback Settings ---------------------------------------------------------

/// Preview quality and the PlaybackBehaviour keys ("playback/...").
class PlaybackPage final : public SettingsPage
{
public:
    explicit PlaybackPage(QWidget* parent)
        : SettingsPage(parent)
    {
        const PlaybackBehaviour b = PlaybackBehaviour::fromSettings();
        auto* form = makeForm(this);
        m_quality = new QComboBox;
        m_quality->setObjectName(QStringLiteral("PreviewQuality"));
        m_quality->addItem(
            tr("Full (skip frames rather than lose sharpness)"), QStringLiteral("full"));
        m_quality->addItem(tr("Half"), QStringLiteral("half"));
        m_quality->addItem(tr("Quarter"), QStringLiteral("quarter"));
        m_quality->addItem(
            tr("Automatic (Half while playback cannot keep up)"), QStringLiteral("auto"));
        m_quality->setCurrentIndex(std::max(0, m_quality->findData(prefs::previewQuality())));
        m_quality->setToolTip(PlaybackResolution::toolTip());
        itemTip(m_quality, 0, tr("Every frame at full resolution; frames are skipped if the "
                                 "computer cannot keep up."));
        itemTip(m_quality, 1, tr("Half of the timeline resolution: smoother playback, softer "
                                 "picture."));
        itemTip(m_quality, 2, tr("A quarter of the timeline resolution: the smoothest playback "
                                 "on a slow computer."));
        itemTip(m_quality, 3, tr("Full resolution, switching to half only while playback "
                                 "cannot keep up. Paused frames are always full."));
        form->addRow(tr("Playback resolution"), m_quality);
        m_preroll = new QDoubleSpinBox;
        m_postroll = new QDoubleSpinBox;
        for (QDoubleSpinBox* spin : {m_preroll, m_postroll}) {
            spin->setRange(0.0, double(kMaxRollMs) / kMsPerSecond);
            spin->setDecimals(1);
            spin->setSingleStep(0.5);
            spin->setSuffix(tr(" s"));
        }
        m_preroll->setObjectName(QStringLiteral("PrerollSeconds"));
        m_postroll->setObjectName(QStringLiteral("PostrollSeconds"));
        m_preroll->setValue(double(b.prerollMs) / kMsPerSecond);
        m_postroll->setValue(double(b.postrollMs) / kMsPerSecond);
        m_preroll->setToolTip(tr("How much of the timeline before the playhead is played "
                                 "when you play around the current frame."));
        m_postroll->setToolTip(tr("How much of the timeline after the playhead is played "
                                  "when you play around the current frame."));
        form->addRow(tr("Pre-roll"), m_preroll);
        form->addRow(tr("Post-roll"), m_postroll);
        m_return = new QCheckBox(tr("Return to the start position after playing around"));
        m_return->setChecked(b.returnAfterPlayAround);
        m_return->setToolTip(tr("On: the playhead goes back to where it was when playing "
                                "around the current frame or from in to out ends. Off: it "
                                "stays where playback stopped."));
        form->addRow(tr("Play around"), m_return);
        m_restart = new QCheckBox(tr("Play from the start when the playhead is at the end"));
        m_restart->setChecked(b.restartAtEnd);
        m_restart->setToolTip(tr("On: pressing Play with the playhead on the last frame starts "
                                 "again from the start. Off: nothing happens."));
        form->addRow(tr("At the end"), m_restart);
        m_stopOnMove = new QCheckBox(tr("Stop playback when the playhead is moved"));
        m_stopOnMove->setObjectName(QStringLiteral("StopOnPlayheadMove"));
        m_stopOnMove->setToolTip(tr("On: clicking or dragging in the ruler or the scrub bar, "
                                    "or jumping to an edit or a marker while playing pauses "
                                    "there (Premiere). Off: playback carries on from the new "
                                    "position (Resolve)."));
        m_stopOnMove->setChecked(b.stopOnPlayheadMove);
        form->addRow(tr("Moving the playhead"), m_stopOnMove);
        m_afterEdit = new QComboBox;
        m_afterEdit->setObjectName(QStringLiteral("AfterEditDuringPlayback"));
        m_afterEdit->addItem(tr("Keep playing"), false);
        m_afterEdit->addItem(tr("Stop playback"), true);
        m_afterEdit->setToolTip(tr("What playback does after an edit of the timeline while it "
                                   "plays (ripple delete, split, trim, move, insert, undo...). "
                                   "Changing values in the Inspector never stops it."));
        itemTip(m_afterEdit, 0, tr("Playback carries on after the edit."));
        itemTip(m_afterEdit, 1, tr("Playback stops when the edit is made."));
        m_afterEdit->setCurrentIndex(b.stopOnEdit ? 1 : 0);
        form->addRow(tr("After an edit during playback"), m_afterEdit);
        m_everyFrame = new QCheckBox(tr("Show every frame"));
        m_everyFrame->setObjectName(QStringLiteral("ShowEveryFrame"));
        m_everyFrame->setToolTip(tr("On: playback never skips a picture. If the computer cannot "
                                    "keep up, it plays slower and without sound until it can. "
                                    "Off: pictures are skipped to stay in time with the sound."));
        m_everyFrame->setChecked(b.everyFrame);
        form->addRow(tr("Playback is too slow"), m_everyFrame);
    }

    void apply() override
    {
        QSettings s;
        prefs::setPreviewQuality(m_quality->currentData().toString());
        s.setValue(QStringLiteral("playback/prerollMs"), qRound(m_preroll->value() * kMsPerSecond));
        s.setValue(
            QStringLiteral("playback/postrollMs"), qRound(m_postroll->value() * kMsPerSecond));
        s.setValue(QStringLiteral("playback/returnAfterPlayAround"), m_return->isChecked());
        s.setValue(QStringLiteral("playback/restartAtEnd"), m_restart->isChecked());
        PlaybackBehaviour::setStopOnPlayheadMove(m_stopOnMove->isChecked());
        s.setValue(QStringLiteral("playback/stopOnEdit"), m_afterEdit->currentData().toBool());
        s.setValue(QStringLiteral("playback/everyFrame"), m_everyFrame->isChecked());
    }

private:
    QComboBox* m_quality = nullptr;
    QDoubleSpinBox* m_preroll = nullptr;
    QDoubleSpinBox* m_postroll = nullptr;
    QCheckBox* m_return = nullptr;
    QCheckBox* m_restart = nullptr;
    QCheckBox* m_stopOnMove = nullptr;
    QCheckBox* m_everyFrame = nullptr;
    QComboBox* m_afterEdit = nullptr;
};

// ---- User: Keyboard ------------------------------------------------------------------

/// Entry point to the keyboard customization dialog (its own window, as in Resolve).
class KeyboardPage final : public SettingsPage
{
public:
    KeyboardPage(QAction* customize, QAction* vimMode, ActionRegistry* registry, QWidget* parent)
        : SettingsPage(parent)
        , m_vimAction(vimMode)
    {
        auto* form = makeForm(this);
        auto* button = new QPushButton(tr("Keyboard Customization…"));
        button->setObjectName(QStringLiteral("OpenKeyboardCustomization"));
        button->setEnabled(customize != nullptr);
        button->setToolTip(tr("Opens the keyboard shortcut editor.")); // with the key, below
        if (customize) {
            QPointer<QAction> action(customize);
            // The key named in the tooltip follows the action (it can be rebound in the
            // editor this button opens).
            auto updateTip = [button, action] {
                const QList<QKeySequence> keys
                    = action ? action->shortcuts() : QList<QKeySequence> {};
                button->setToolTip(keys.isEmpty()
                        ? tr("Opens the keyboard shortcut editor")
                        : tr("Opens the keyboard shortcut editor (%1)")
                              .arg(keys.first().toString(QKeySequence::NativeText)));
            };
            updateTip();
            connect(customize, &QAction::changed, button, updateTip);
            connect(button, &QPushButton::clicked, this, [action] {
                if (action)
                    action->trigger();
            });
        }
        auto* row = new QWidget;
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(button);
        layout->addStretch(1);
        form->addRow(tr("Shortcuts"), row);
        hint(form, tr("Search commands, record new keys, resolve conflicts and import or export "
                    "keyboard layouts."));

        // Off by default: a panel toggle leaves the focus where it was (spec 49.5).
        m_focusSearch
            = new QCheckBox(tr("Focus the search field when a panel is opened from the keyboard"));
        m_focusSearch->setObjectName(QStringLiteral("FocusSearchOnPanelKey"));
        m_focusSearch->setToolTip(tr("Media Pool, Effects and Edit Index: the shortcut that "
                                     "opens the panel puts the cursor into its search field"));
        m_focusSearch->setChecked(prefs::focusSearchOnPanelKey());
        form->addRow(tr("Panels"), m_focusSearch);

        // Vim mode (spec section 83): independent of the keyboard profile, off by default.
        m_vim = new QCheckBox(tr("Vim mode (Vim keys for the editor)"));
        m_vim->setObjectName(QStringLiteral("VimModeCheck"));
        m_vim->setToolTip(
            tr("Plain keys become Vim commands (NORMAL mode); i switches to INSERT, "
               "where your keyboard profile's shortcuts work as usual. Esc comes back."));
        m_vim->setChecked(m_vimAction ? m_vimAction->isChecked() : vimopts::enabled());
        if (m_vimAction) // the menu item can change it while this page is open
            connect(m_vimAction, &QAction::toggled, m_vim, &QCheckBox::setChecked);
        auto* vimRow = new QWidget;
        auto* vimLayout = new QHBoxLayout(vimRow);
        vimLayout->setContentsMargins(0, 0, 0, 0);
        vimLayout->addWidget(m_vim);
        auto* vimKeys = new QPushButton(tr("Vim keys…"));
        vimKeys->setObjectName(QStringLiteral("OpenVimKeys"));
        vimKeys->setEnabled(registry != nullptr);
        vimKeys->setToolTip(tr("Opens Keyboard Customization on the Vim keys tab"));
        vimLayout->addWidget(vimKeys);
        vimLayout->addStretch(1);
        connect(vimKeys, &QPushButton::clicked, this, [this, registry] {
            if (!registry)
                return;
            KeyboardCustomizationDialog dialog(*registry, window());
            dialog.showVimKeys();
            dialog.exec();
        });
        form->addRow(tr("Vim"), vimRow);
        hint(form, tr("Works with every keyboard profile. The mode, the keys typed so far and the "
                    "focused panel show at the left of the page bar."));
    }

    void apply() override
    {
        prefs::setFocusSearchOnPanelKey(m_focusSearch->isChecked());
        if (m_vimAction)
            m_vimAction->setChecked(m_vim->isChecked()); // stores vim/enabled
        else
            vimopts::setEnabled(m_vim->isChecked());
    }

private:
    QPointer<QAction> m_vimAction;
    QCheckBox* m_vim = nullptr;
    QCheckBox* m_focusSearch = nullptr;
};

} // namespace

void registerStandardSettingsPages(SettingsPageRegistry& registry, ActionRegistry* actions)
{
    const QString system = QStringLiteral("system");
    const QString user = QStringLiteral("user");
    auto add = [&registry](const char* id, const QString& title, const char* icon, int order,
                   const QString& group, std::function<SettingsPage*(QWidget*)> create) {
        SettingsPageInfo info {QLatin1String(id), title, QLatin1String(icon), order,
            std::move(create), group, QString()};
        registry.add(std::move(info));
    };
    // System (machine) sections, Resolve's order.
    add("memory", tr("Memory and GPU"), "cpu", 10, system,
        [](QWidget* parent) { return new MemoryPage(parent); });
    add("storage", tr("Media Storage"), "drive-harddisk", 20, system,
        [](QWidget* parent) { return new StoragePage(parent); });
    add("decode", tr("Decode Options"), "media-playback-start", 30, system,
        [](QWidget* parent) { return new DecodePage(parent); });
    add("audio_io", tr("Audio I/O"), "audio-card", 40, system,
        [](QWidget* parent) { return new AudioIoPage(parent); });
    add("online", tr("Online Resources"), "internet-web-browser", 45, system,
        [](QWidget* parent) { return new OnlinePage(parent); });
    add("control", tr("Local Control"), "network-disconnect", 50, system,
        [](QWidget* parent) { return new ControlPage(parent); });
    // User sections. "ui" also receives the theme's "appearance" page.
    add("ui", tr("UI Settings"), "preferences-desktop-display", 100, user,
        [](QWidget* parent) { return new InterfacePage(parent); });
    add("project", tr("Project Save and Load"), "document-save", 120, user,
        [](QWidget* parent) { return new ProjectSavePage(parent); });
    add("editing", tr("Editing"), "edit-cut", 130, user,
        [](QWidget* parent) { return new EditingPage(parent); });
    add("timeline", tr("Timeline and Media Pool"), "view-media-track", 135, user,
        [](QWidget* parent) { return new TimelinePage(parent); });
    add("playback", tr("Playback Settings"), "media-playback-start", 140, user,
        [](QWidget* parent) { return new PlaybackPage(parent); });
    QAction* keyboard = actions && actions->contains(QStringLiteral("edit.keyboard_customization"))
        ? actions->action(QStringLiteral("edit.keyboard_customization"))
        : nullptr;
    QAction* vimMode = actions && actions->contains(QLatin1String(vimopts::kActionId))
        ? actions->action(QLatin1String(vimopts::kActionId))
        : nullptr;
    add("keyboard", tr("Keyboard"), "input-keyboard", 150, user,
        [keyboard, vimMode, actions](
            QWidget* parent) { return new KeyboardPage(keyboard, vimMode, actions, parent); });
}

QString hwAccelDisplayName(prefs::HwAccel mode)
{
    return hwAccelLabel(mode);
}

QStringList uiScaleFactors()
{
    return {QStringLiteral("0.75"), QStringLiteral("0.9"), QStringLiteral("1"),
        QStringLiteral("1.25"), QStringLiteral("1.5"),
        QStringLiteral("1.75"), QStringLiteral("2")};
}

void applyHwAccelPreference()
{
    media::setPreferredHwAccel(toMediaMode(prefs::hwAccel()));
}

void applyStartupPreferences()
{
    // The compositor reads KINOKLIP_RENDER when it is created; an explicit environment
    // variable (debugging) still wins over the stored choice.
    if (prefs::forceCpuRendering() && !qEnvironmentVariableIsSet("KINOKLIP_RENDER"))
        qputenv("KINOKLIP_RENDER", "cpu");
    // The caches are sized from the memory budget when they are created.
    membudget::setLimitGiB(prefs::memoryLimitGiB());
    render::TargetPool::setProcessByteLimit(render::TargetPool::defaultProcessByteLimit());
    qInfo().noquote() << membudget::describe();
}

void applyRuntimePreferences(PlaybackEngine* playback)
{
    applyHwAccelPreference();
    uianim::reload();
    smoothmotion::reload();
    media::ImageLoader::setCacheLimitBytes(int64_t(prefs::stillCacheMiB()) * kBytesPerMiB);
    const QString cacheDir = prefs::cacheDirectory();
    media::MediaCache::instance().setCacheDirectory(
        cacheDir.isEmpty() ? defaultCacheDirectory() : cacheDir);
    if (playback)
        playback->setBehaviour(PlaybackBehaviour::fromSettings());
    // Playback resolution: the shared setting updates every viewer, its engine and the menu.
    PlaybackResolution::instance().load();
    if (playback)
        playback->setQualityMode(PlaybackResolution::instance().mode());
}

} // namespace kk
