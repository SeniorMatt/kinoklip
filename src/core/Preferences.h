// SPDX-License-Identifier: GPL-3.0-or-later
// Preferences — catalogue of user preference keys (QSettings) with typed accessors.
// Lives in core so every module (app, playback, media, export) can read the same keys.
#pragma once

#include <QString>
#include <QStringList>

namespace kk::prefs {

// ---- QSettings keys (the single place where preference key strings are spelled) ----
inline constexpr char kWidgetStyle[] = "ui/widgetStyle"; ///< style key ("Kinoklip", "Breeze", "Fusion", ...), default "Kinoklip"
/// bool, "Resolve look": the Kinoklip widget style, colour scheme and icon set plus the Resolve 21
/// page layouts, all together. Default false (the user's own style, colours and icons). Read once
/// at start; a change applies after a restart.
inline constexpr char kResolveLook[] = "ui/resolveLook";
inline constexpr char kColorScheme[]
    = "ui/colorScheme"; ///< KDE colour scheme id, default "BreezeDark"
/// Legacy bool (before the KDE colour schemes): true is migrated to the system scheme.
inline constexpr char kUseSystemColors[] = "ui/useSystemColors";
inline constexpr char kHwAccel[] = "playback/hwaccel"; ///< HwAccel id string, default "auto"
inline constexpr char kAutosaveMinutes[] = "project/autosaveMinutes"; ///< int, 0 = off; default 2
/// Folder of the project library (Project Manager); "" = projectLibraryDefaultDirectory().
inline constexpr char kProjectLibraryDirectory[] = "project/libraryDirectory";
/// What happens at start-up without a project argument: "manager" (default: show the Project
/// Manager) or "last" (reopen the most recent project).
inline constexpr char kStartupAction[] = "project/startupAction";
/// int MiB, memory budget of the decoded still image cache (media::ImageLoader), default 256.
inline constexpr char kStillCacheMiB[] = "system/stillCacheMiB";
/// int GiB, "Limit Kinoklip memory usage to" (Preferences > System > Memory and GPU); 0 = Auto
/// (the machine's RAM). The caches are scaled to it (core/MemoryBudget.h); read at start.
inline constexpr char kMemoryLimitGiB[] = "system/memoryLimitGiB";
/// "auto" (OpenGL compositor when available) or "cpu" (QPainter compositor); start-up only.
inline constexpr char kRenderBackend[] = "system/renderBackend";
/// Folder of the thumbnail / waveform cache ("" = the platform cache folder + "/media").
inline constexpr char kCacheDirectory[] = "system/cacheDirectory";
/// The user's own Pexels API key (Online Resources, spec 295). Never exported or logged.
inline constexpr char kPexelsKey[] = "online/pexelsKey";
/// Folder of downloaded stock media; "" = "Online Media" next to the project file.
inline constexpr char kOnlineFolder[] = "online/downloadFolder";
/// Folder of generated proxy media ("" = "<cache folder>/ProxyMedia", see proxyDirectory()).
inline constexpr char kProxyDirectory[] = "system/proxyDirectory";
/// int GiB, disk budget of the render cache (oldest chunks are deleted first), default 20.
inline constexpr char kRenderCacheLimitGiB[] = "system/renderCacheLimitGiB";
/// QAudioDevice id (UTF-8 bytes as a string) of the playback output; "" = system default.
inline constexpr char kAudioOutputDevice[] = "system/audioOutputDevice";
/// QAudioDevice id of the recording input (voice-over); "" = the system's default input.
inline constexpr char kAudioInputDevice[] = "system/audioInputDevice";
/// int seconds counted down before a voice-over starts (0 = none), default 3.
inline constexpr char kVoiceOverCountIn[] = "voiceOver/countInSeconds";
/// int ms added to the input's reported latency when a voice-over take is placed, default 0.
inline constexpr char kVoiceOverLatencyMs[] = "voiceOver/latencyOffsetMs";
/// bool: the timeline's sound is muted while a voice-over take records, default false.
inline constexpr char kVoiceOverMute[] = "voiceOver/muteTimeline";
/// int bit depth of voice-over WAV files: 16 or 24 (default).
inline constexpr char kVoiceOverBits[] = "voiceOver/bitDepth";
/// Playback resolution (Playback > Playback Resolution, the viewers' resolution combo,
/// Preferences > Playback): "full" (default), "half", "quarter" or "auto".
inline constexpr char kPreviewQuality[] = "playback/previewQuality";
/// Settings revision of kPreviewQuality (int). Below 2, a stored "auto" (the alpha.1/alpha.2
/// default, which lowered the resolution too eagerly) is migrated to "full" once.
inline constexpr char kPreviewQualityRevision[] = "playback/previewQualityRevision";
/// Mouse-wheel / slider zoom anchor of the timeline: "playhead" (Resolve, default) or "mouse".
inline constexpr char kZoomAnchor[] = "edit/zoomAnchor";
/// bool: show the default smart bins (Video, Audio, Stills, Timelines) in the bin list;
/// default false (Preferences > Editing).
inline constexpr char kDefaultSmartBins[] = "mediaPool/defaultSmartBins";
/// Where newly imported media go: "current" (the bin shown in the media pool; Resolve, default)
/// or "master" (always the root bin). Preferences > Editing > "Import new media into".
inline constexpr char kImportTarget[] = "mediaPool/importTarget";
/// bool: small tweened animations of timeline edits, the playhead and the snap indicator
/// (Preferences > UI Settings > "Animate timeline edits"); default true (v2.2).
inline constexpr char kAnimations[] = "ui/animations";
/// bool: smooth motion of the interface (eased wheel scrolling and zoom, Inspector groups that
/// slide shut, hover fades, panels that fade in); Preferences > UI Settings > "Smooth motion",
/// default true (issue 68, spec 270).
inline constexpr char kSmoothMotion[] = "ui/smoothMotion";
/// Compact panel headers: a panel's title shares its toolbar row (default off, spec 267).
inline constexpr char kCompactPanelHeaders[] = "ui/compactPanelHeaders";
/// double: speed factor of those animations (0.5 = twice as long .. 2 = half as long);
/// default 1.
inline constexpr char kAnimationSpeed[] = "ui/animationSpeed";
/// Interface font (Preferences > UI Settings): "resolve" (Open Sans as DaVinci Resolve,
/// default) or "system" (the platform font, as before v1.12). Applies at once.
inline constexpr char kInterfaceFont[] = "ui/interfaceFont";
/// Timeline View Options: video clip pictures, "filmstrip" (default), "headtail" or "none".
inline constexpr char kTimelineThumbnails[] = "timeline/thumbnails";
/// Timeline View Options: bool, audio clips draw waveforms (default true).
inline constexpr char kTimelineWaveforms[] = "timeline/waveforms";
inline constexpr char kTimelineColorStrip[] = "timeline/colorStrip";
inline constexpr char kTimelinePitchColors[] = "timeline/pitchColors";
/// Colour of new markers: a markerColorPalette() id chosen in the marker button's menu
/// (default "blue"; spec 18.17).
inline constexpr char kNewMarkerColor[] = "timeline/markerColor";
/// Flag of the tool bar's flag button (Clip > Flag Clip): a flagPalette() id chosen in its
/// menu (default "blue"; spec 33.36).
inline constexpr char kToolBarFlag[] = "timeline/flagColor";
/// Timeline View Options > Show Source Timecode (bool, default false; spec 12.14).
inline constexpr char kTimelineSourceTimecode[] = "timeline/sourceTimecode";
/// Edit Index column chooser (spec 18.10): QStringList of the hidden column keys
/// (EditIndexModel::columnKey()), one value per mode: this prefix + "/edits" or "/markers".
inline constexpr char kEditIndexHiddenColumns[] = "editIndex/hiddenColumns";
/// string: the page a project opens on (Preferences > UI Settings > "Open projects on", issue
/// 78): "last" (default; Resolve: the page the project was last on, saved with the project) or
/// one of media, cut, edit, compositing, color, audio, deliver.
inline constexpr char kStartPage[] = "ui/startPage";
/// bool: a desktop notification when the render queue finishes (Preferences > UI Settings >
/// "Show a system notification when renders finish"); default true (spec 45.5).
inline constexpr char kRenderNotifications[] = "deliver/notifyWhenFinished";
/// bool: the Effects library's Live Preview (its options menu; spec 47): hovering an entry
/// shows it applied in the timeline viewer; default true, as in Resolve.
inline constexpr char kEffectsLivePreview[] = "effects/livePreview";
inline constexpr char kMediaLivePreview[] = "mediapool/livePreview";
/// bool: a panel opened with its toggle's keyboard shortcut (Media Pool, Effects, Edit Index)
/// gives its search field the focus (Preferences > Keyboard; spec 49.5). Default false: a
/// panel toggle leaves the focus where it was (no Resolve behaviour to the contrary is known).
inline constexpr char kFocusSearchOnPanelKey[] = "ui/focusSearchOnPanelKey";

/// bool: local tools (an AI assistant through `kinoklip mcp`, or `kinoklip <command> --live`) may
/// control the open window over a per-user local socket (Preferences > Local Control; spec
/// 55.8). Default false: nothing listens.
inline constexpr char kLocalControl[] = "control/localTools";

/// Hardware video acceleration choice for decode/encode (consumed by src/media, src/playback
/// and src/export; the GPU compositor is always used when OpenGL 3.3 is available).
enum class HwAccel {
    Auto, ///< pick the best available API for the GPU (VA-API, NVDEC/NVENC, QSV), else CPU
    Off, ///< software decode/encode only
    Vaapi, ///< VA-API (Intel, AMD; Mesa)
    Cuda, ///< NVIDIA NVDEC/NVENC
    Qsv, ///< Intel Quick Sync Video
    Vulkan ///< Vulkan video (experimental drivers)
};

/// Stable id stored in the settings ("auto", "off", "vaapi", "cuda", "qsv", "vulkan").
[[nodiscard]] QString hwAccelToString(HwAccel mode);
/// Parses a stored id; unknown values map to HwAccel::Auto.
[[nodiscard]] HwAccel hwAccelFromString(const QString& id);
/// All ids in UI order (for a Preferences combo box).
[[nodiscard]] QStringList hwAccelIds();

/// Current hardware acceleration preference (default Auto).
[[nodiscard]] HwAccel hwAccel();
/// Stores the hardware acceleration preference.
void setHwAccel(HwAccel mode);

/// Autosave interval in minutes (0 = disabled, default 2).
[[nodiscard]] int autosaveMinutes();
/// Stores the autosave interval.
void setAutosaveMinutes(int minutes);

/// Configured project library folder, or empty for the default.
[[nodiscard]] QString projectLibraryDirectoryOverride();
/// Default project library folder: "<Videos>/Kinoklip Projects" (QStandardPaths::MoviesLocation).
[[nodiscard]] QString projectLibraryDefaultDirectory();
/// Project library folder in use (the override, or the default).
[[nodiscard]] QString projectLibraryDirectory();
/// Stores the project library folder ("" = the default).
void setProjectLibraryDirectory(const QString& dir);
/// What start-up does (Preferences > Project Save and Load > At start-up).
enum class StartupAction {
    ProjectManager, ///< show the Project Manager (default)
    LastProject, ///< reopen the last project
    NewProject, ///< start with a fresh untitled project
};
/// The stored start-up choice (see kStartupAction).
[[nodiscard]] StartupAction startupAction();
/// Stores the start-up choice.
void setStartupAction(StartupAction action);
/// True (default) if start-up shows the Project Manager.
[[nodiscard]] bool startupShowsProjectManager();
/// Stores the start-up choice: true = the Project Manager, false = reopen the last project.
void setStartupShowsProjectManager(bool show);

/// Still image cache budget in MiB (default 256, scaled down on machines under 8 GB; at least 16).
[[nodiscard]] int stillCacheMiB();
/// The memory limit in GiB (0 = Auto).
[[nodiscard]] int memoryLimitGiB();
/// True if the user asked for the CPU compositor (takes effect at the next start).
[[nodiscard]] bool forceCpuRendering();
/// Configured cache folder, or empty for the default.
[[nodiscard]] QString cacheDirectory();
/// Cache folder in use: cacheDirectory(), or the default "<platform cache>/media".
[[nodiscard]] QString effectiveCacheDirectory();
/// Configured proxy folder, or empty for the default.
[[nodiscard]] QString proxyDirectoryOverride();
/// Proxy folder in use: kProxyDirectory, or "<effective cache folder>/ProxyMedia".
[[nodiscard]] QString proxyDirectory();
/// Optimized media folder (managed by Kinoklip): "<effective cache folder>/OptimizedMedia".
[[nodiscard]] QString optimizedMediaDirectory();
/// Render cache folder: "<effective cache folder>/RenderCache".
[[nodiscard]] QString renderCacheDirectory();
/// Render cache disk budget in GiB (default 20, at least 1).
[[nodiscard]] int renderCacheLimitGiB();
/// Configured audio output device id, or empty for the system default.
[[nodiscard]] QString audioOutputDevice();
/// Configured recording input id, or empty for the system default input.
[[nodiscard]] QString audioInputDevice();
/// Voice-over count-in in seconds (0 to 10, default 3).
[[nodiscard]] int voiceOverCountInSeconds();
/// Manual voice-over offset in ms (-1000 to 1000, default 0): added to the measured delay.
[[nodiscard]] int voiceOverLatencyMs();
/// Voice-over WAV bit depth: 16 or 24 (default).
[[nodiscard]] int voiceOverBits();
/// Playback resolution id ("full", "half", "quarter", "auto"; default "full"). The first call
/// migrates a stored "auto" from before revision 2 to "full" (see kPreviewQualityRevision).
[[nodiscard]] QString previewQuality();
/// Stores the playback resolution id.
void setPreviewQuality(const QString& id);
/// True if the timeline zooms around the mouse pointer instead of the playhead.
[[nodiscard]] bool zoomAroundMouse();
/// True if the media pool shows the default smart bins (kDefaultSmartBins).
[[nodiscard]] bool showDefaultSmartBins();
/// Stores kDefaultSmartBins.
void setShowDefaultSmartBins(bool show);
/// True if imports go into the Master bin instead of the current bin (kImportTarget).
[[nodiscard]] bool importIntoMasterBin();
/// Stores kImportTarget ("master" when @p master, else "current").
void setImportIntoMasterBin(bool master);
/// True if timeline animations are on (kAnimations, default true).
[[nodiscard]] bool animationsEnabled();
/// Stores kAnimations.
void setAnimationsEnabled(bool on);
/// True if the interface's smooth motion is on (kSmoothMotion, default true).
[[nodiscard]] bool smoothMotionEnabled();
/// Stores kSmoothMotion.
void setSmoothMotionEnabled(bool on);
/// Animation speed factor (kAnimationSpeed), clamped to [0.5, 2], default 1.
[[nodiscard]] double animationSpeed();
/// Stores kAnimationSpeed (clamped to [0.5, 2]).
void setAnimationSpeed(double factor);
/// True if panels merge their title into their toolbar row (kCompactPanelHeaders, default false).
[[nodiscard]] bool compactPanelHeaders();
/// Stores kCompactPanelHeaders.
void setCompactPanelHeaders(bool on);
/// kStartPage: "last" or a page id (anything else reads as "last").
[[nodiscard]] QString startPage();
/// The page ids startPage() accepts besides "last", in the bar's order.
[[nodiscard]] QStringList startPageIds();
/// Stores kStartPage.
void setStartPage(const QString& page);
/// True if finished renders show a system notification (kRenderNotifications, default true).
[[nodiscard]] bool renderNotificationsEnabled();
/// Stores kRenderNotifications.
void setRenderNotificationsEnabled(bool on);
/// kEffectsLivePreview (default true).
[[nodiscard]] bool effectsLivePreview();
/// Stores kEffectsLivePreview.
void setEffectsLivePreview(bool on);
/// kMediaLivePreview: hovering a Media Pool thumbnail previews the clip in the source viewer
/// (default true).
[[nodiscard]] bool mediaLivePreview();
/// Stores kMediaLivePreview.
void setMediaLivePreview(bool on);
/// kLocalControl (default false).
[[nodiscard]] bool localControlEnabled();
/// Stores kLocalControl.
void setLocalControlEnabled(bool on);
/// kFocusSearchOnPanelKey (default false).
[[nodiscard]] bool focusSearchOnPanelKey();
/// Stores kFocusSearchOnPanelKey.
void setFocusSearchOnPanelKey(bool on);

} // namespace kk::prefs
