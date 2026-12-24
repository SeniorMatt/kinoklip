// SPDX-License-Identifier: GPL-3.0-or-later
// Typed accessors for preference keys stored in QSettings.
#include "core/MemoryBudget.h"
#include "core/Preferences.h"

#include <QSettings>
#include <QStandardPaths>

#include <algorithm>

namespace kk::prefs {

namespace {
constexpr int kDefaultAutosaveMinutes = 2;
constexpr int kDefaultStillCacheMiB = 256; ///< media::ImageLoader's own default
constexpr int kMinStillCacheMiB = 16;
constexpr int kDefaultRenderCacheGiB = 20;
constexpr double kMinAnimationSpeed = 0.5;
constexpr double kMaxAnimationSpeed = 2.0;

struct HwAccelName
{
    HwAccel mode;
    const char* id;
};

constexpr HwAccelName kHwAccelNames[] = {
    {HwAccel::Auto, "auto"},
    {HwAccel::Off, "off"},
    {HwAccel::Vaapi, "vaapi"},
    {HwAccel::Cuda, "cuda"},
    {HwAccel::Qsv, "qsv"},
    {HwAccel::Vulkan, "vulkan"},
};
} // namespace

QString hwAccelToString(HwAccel mode)
{
    for (const HwAccelName& n : kHwAccelNames) {
        if (n.mode == mode)
            return QLatin1String(n.id);
    }
    return QStringLiteral("auto");
}

HwAccel hwAccelFromString(const QString& id)
{
    for (const HwAccelName& n : kHwAccelNames) {
        if (id == QLatin1String(n.id))
            return n.mode;
    }
    return HwAccel::Auto;
}

QStringList hwAccelIds()
{
    QStringList ids;
    for (const HwAccelName& n : kHwAccelNames)
        ids.append(QLatin1String(n.id));
    return ids;
}

HwAccel hwAccel()
{
    return hwAccelFromString(QSettings().value(QLatin1String(kHwAccel)).toString());
}

void setHwAccel(HwAccel mode)
{
    QSettings().setValue(QLatin1String(kHwAccel), hwAccelToString(mode));
}

int autosaveMinutes()
{
    return QSettings().value(QLatin1String(kAutosaveMinutes), kDefaultAutosaveMinutes).toInt();
}

void setAutosaveMinutes(int minutes)
{
    QSettings().setValue(QLatin1String(kAutosaveMinutes), qMax(0, minutes));
}

QString projectLibraryDirectoryOverride()
{
    return QSettings().value(QLatin1String(kProjectLibraryDirectory)).toString();
}

QString projectLibraryDefaultDirectory()
{
    QString videos = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (videos.isEmpty())
        videos = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    return videos + QStringLiteral("/" KK_APP_NAME " Projects");
}

QString projectLibraryDirectory()
{
    const QString dir = projectLibraryDirectoryOverride();
    return dir.isEmpty() ? projectLibraryDefaultDirectory() : dir;
}

void setProjectLibraryDirectory(const QString& dir)
{
    if (dir.isEmpty() || dir == projectLibraryDefaultDirectory())
        QSettings().remove(QLatin1String(kProjectLibraryDirectory));
    else
        QSettings().setValue(QLatin1String(kProjectLibraryDirectory), dir);
}

StartupAction startupAction()
{
    const QString value = QSettings().value(QLatin1String(kStartupAction)).toString();
    if (value == QLatin1String("last"))
        return StartupAction::LastProject;
    if (value == QLatin1String("new"))
        return StartupAction::NewProject;
    return StartupAction::ProjectManager;
}

void setStartupAction(StartupAction action)
{
    const char* value = action == StartupAction::LastProject ? "last"
        : action == StartupAction::NewProject                ? "new"
                                                             : "manager";
    QSettings().setValue(QLatin1String(kStartupAction), QLatin1String(value));
}

bool startupShowsProjectManager()
{
    return startupAction() == StartupAction::ProjectManager;
}

void setStartupShowsProjectManager(bool show)
{
    setStartupAction(show ? StartupAction::ProjectManager : StartupAction::LastProject);
}

int stillCacheMiB()
{
    const int scaledDefault
        = int(membudget::scaledBytes(int64_t(kDefaultStillCacheMiB) << 20, 32LL << 20) >> 20);
    return qMax(kMinStillCacheMiB,
        QSettings().value(QLatin1String(kStillCacheMiB), scaledDefault).toInt());
}

int memoryLimitGiB()
{
    return qMax(0, QSettings().value(QLatin1String(kMemoryLimitGiB), 0).toInt());
}

bool forceCpuRendering()
{
    return QSettings().value(QLatin1String(kRenderBackend)).toString() == QLatin1String("cpu");
}

QString cacheDirectory()
{
    return QSettings().value(QLatin1String(kCacheDirectory)).toString();
}

QString effectiveCacheDirectory()
{
    const QString dir = cacheDirectory();
    if (!dir.isEmpty())
        return dir;
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
        + QStringLiteral("/media");
}

QString proxyDirectoryOverride()
{
    return QSettings().value(QLatin1String(kProxyDirectory)).toString();
}

QString proxyDirectory()
{
    const QString dir = proxyDirectoryOverride();
    return dir.isEmpty() ? effectiveCacheDirectory() + QStringLiteral("/ProxyMedia") : dir;
}

QString optimizedMediaDirectory()
{
    return effectiveCacheDirectory() + QStringLiteral("/OptimizedMedia");
}

QString renderCacheDirectory()
{
    return effectiveCacheDirectory() + QStringLiteral("/RenderCache");
}

int renderCacheLimitGiB()
{
    return std::max(
        1, QSettings().value(QLatin1String(kRenderCacheLimitGiB), kDefaultRenderCacheGiB).toInt());
}

QString audioOutputDevice()
{
    return QSettings().value(QLatin1String(kAudioOutputDevice)).toString();
}

QString audioInputDevice()
{
    return QSettings().value(QLatin1String(kAudioInputDevice)).toString();
}

int voiceOverCountInSeconds()
{
    return std::clamp(QSettings().value(QLatin1String(kVoiceOverCountIn), 3).toInt(), 0, 10);
}

int voiceOverLatencyMs()
{
    return std::clamp(QSettings().value(QLatin1String(kVoiceOverLatencyMs), 0).toInt(), -1000, 1000);
}

int voiceOverBits()
{
    return QSettings().value(QLatin1String(kVoiceOverBits), 24).toInt() == 16 ? 16 : 24;
}

QString previewQuality()
{
    QSettings settings;
    constexpr int kRevision = 2;
    if (settings.value(QLatin1String(kPreviewQualityRevision), 0).toInt() < kRevision) {
        // Alpha.1/alpha.2 defaulted to "auto", which dropped to a quarter of the viewer size
        // while playing: everyone starts at Full once; Auto stays available as an option.
        if (settings.value(QLatin1String(kPreviewQuality)).toString() == QLatin1String("auto"))
            settings.setValue(QLatin1String(kPreviewQuality), QStringLiteral("full"));
        settings.setValue(QLatin1String(kPreviewQualityRevision), kRevision);
    }
    return settings.value(QLatin1String(kPreviewQuality), QStringLiteral("full")).toString();
}

void setPreviewQuality(const QString& id)
{
    QSettings settings;
    settings.setValue(QLatin1String(kPreviewQuality), id);
    settings.setValue(QLatin1String(kPreviewQualityRevision), 2);
}

bool zoomAroundMouse()
{
    // Default: the mouse cursor (the frame under the pointer stays put, like Kdenlive / Premiere).
    return QSettings().value(QLatin1String(kZoomAnchor)).toString() != QLatin1String("playhead");
}

bool showDefaultSmartBins()
{
    return QSettings().value(QLatin1String(kDefaultSmartBins), false).toBool();
}

void setShowDefaultSmartBins(bool show)
{
    QSettings().setValue(QLatin1String(kDefaultSmartBins), show);
}

bool importIntoMasterBin()
{
    return QSettings().value(QLatin1String(kImportTarget)).toString() == QLatin1String("master");
}

void setImportIntoMasterBin(bool master)
{
    QSettings().setValue(QLatin1String(kImportTarget),
        master ? QStringLiteral("master") : QStringLiteral("current"));
}

bool animationsEnabled()
{
    return QSettings().value(QLatin1String(kAnimations), true).toBool();
}

void setAnimationsEnabled(bool on)
{
    QSettings().setValue(QLatin1String(kAnimations), on);
}

bool smoothMotionEnabled()
{
    return QSettings().value(QLatin1String(kSmoothMotion), true).toBool();
}

void setSmoothMotionEnabled(bool on)
{
    QSettings().setValue(QLatin1String(kSmoothMotion), on);
}

bool compactPanelHeaders()
{
    return QSettings().value(QLatin1String(kCompactPanelHeaders), false).toBool();
}

void setCompactPanelHeaders(bool on)
{
    QSettings().setValue(QLatin1String(kCompactPanelHeaders), on);
}

QStringList startPageIds()
{
    return {QStringLiteral("media"), QStringLiteral("cut"), QStringLiteral("edit"),
        QStringLiteral("compositing"), QStringLiteral("color"), QStringLiteral("audio"),
        QStringLiteral("deliver")};
}

QString startPage()
{
    const QString v = QSettings().value(QLatin1String(kStartPage), QStringLiteral("last")).toString();
    return startPageIds().contains(v) ? v : QStringLiteral("last");
}

void setStartPage(const QString& page)
{
    QSettings().setValue(QLatin1String(kStartPage),
        startPageIds().contains(page) ? page : QStringLiteral("last"));
}

bool renderNotificationsEnabled()
{
    return QSettings().value(QLatin1String(kRenderNotifications), true).toBool();
}

void setRenderNotificationsEnabled(bool on)
{
    QSettings().setValue(QLatin1String(kRenderNotifications), on);
}

double animationSpeed()
{
    return std::clamp(QSettings().value(QLatin1String(kAnimationSpeed), 1.0).toDouble(),
        kMinAnimationSpeed, kMaxAnimationSpeed);
}

void setAnimationSpeed(double factor)
{
    QSettings().setValue(
        QLatin1String(kAnimationSpeed), std::clamp(factor, kMinAnimationSpeed, kMaxAnimationSpeed));
}

bool effectsLivePreview()
{
    return QSettings().value(QLatin1String(kEffectsLivePreview), true).toBool();
}

void setEffectsLivePreview(bool on)
{
    QSettings().setValue(QLatin1String(kEffectsLivePreview), on);
}

bool mediaLivePreview()
{
    return QSettings().value(QLatin1String(kMediaLivePreview), true).toBool();
}

void setMediaLivePreview(bool on)
{
    QSettings().setValue(QLatin1String(kMediaLivePreview), on);
}

bool localControlEnabled()
{
    return QSettings().value(QLatin1String(kLocalControl), false).toBool();
}

void setLocalControlEnabled(bool on)
{
    QSettings().setValue(QLatin1String(kLocalControl), on);
}

bool focusSearchOnPanelKey()
{
    return QSettings().value(QLatin1String(kFocusSearchOnPanelKey), false).toBool();
}

void setFocusSearchOnPanelKey(bool on)
{
    QSettings().setValue(QLatin1String(kFocusSearchOnPanelKey), on);
}

} // namespace kk::prefs
