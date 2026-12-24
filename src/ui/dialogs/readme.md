# src/ui/dialogs — application dialogs

Owned by the panels agent.

| File | What |
|---|---|
| `ProjectSettingsDialog.h` | Resolve-style section list: Master Settings (resolution presets + custom, pixel aspect, timeline / playback frame rate, video monitoring), Image Scaling, Audio, General Options (name, autosave), Optimized Media and Render Cache (proxy / optimized resolution and format, render cache format, background caching, User mode options -> `Project::setCacheSettings()`, not undoable); applied with `Project::setSettings()` = one undo step |
| `PreferencesDialog.h` | Resolve-style window: System / User tabs, section list, the registered `SettingsPage`s of a section stacked under headings; Save / Cancel |
| `MediaSelectionWidget.h` | "Only used media" / "trim with handles" choices (Export Project Archive, Media Management) |
| `PluginsPage.*` | Preferences > Plugins (docs/plugins/installing-plugins.md): the installed plugins, install / uninstall / enable (a plugin with scripts asks first) / reload, details with problems and permissions |
| `PresetsPage.*` | Preferences > Presets (spec 275, #74): the global Inspector presets, the Inspector rows on a stand-in clip to edit the selected one, the question to update the clips that use it, Delete Preset |
| `PreferencePages.cpp` | the standard pages + `applyStartupPreferences()` / `applyRuntimePreferences()` (see the table below) |
| `KeyboardCustomizationDialog.h` | searchable command/shortcut table over `ActionRegistry`, `ShortcutRecorder`, conflict detection with reassign, reset one/all, import/export JSON, Cancel restores; two tabs: Shortcuts and Vim keys |
| `VimKeysTab.h` | the "Vim keys" tab of Keyboard Customization (spec 83): the Vim key table as a tree by context, add / change / remove / reset, conflict and prefix checks, import / export, Open vimrc; edits the `VimKeymap` directly |
| `DialogActions.h` | `connectDialogActions(ctx, window, onPreferencesChanged)` — the one call the main window makes |
| `HistoryWindow.h` | Edit > History > Open History Window (spec 17.6): non-modal `QUndoView` over the project's undo stack, redo steps dimmed (`SchemeColors::textDisabled`), clicks ignored while an edit is open |
| `NormalizeAudioDialog.h` | Clip > Normalize Audio Levels (spec 37.35): mode, target, relative / independent; measures on a worker thread (progress bar, Cancel), then sets the clip volumes in one undo step; `normalizeTargets()` |

## Wiring
`MainWindow::connectAppActions()` calls `connectDialogActions()`, which connects
`file.project_settings`, `edit.keyboard_customization` and `edit.preferences` and applies the
stored hardware-acceleration preference to `media::setPreferredHwAccel()` at start-up (QSV maps
to VA-API, Intel's decode path on Linux). The callback restarts the autosave timer after the
Preferences dialog stored new values.

## Preferences and where they go

| Section | Setting | Key | Applied by |
|---|---|---|---|
| System > Memory and GPU | still image cache | `system/stillCacheMiB` | `media::ImageLoader::setCacheLimitBytes()` (live) |
| | GPU processing mode | `system/renderBackend` | `KINOKLIP_RENDER=cpu` before the compositor exists (next start) |
| System > Media Storage | cache files location | `system/cacheDirectory` | `media::MediaCache::setCacheDirectory()` (live) |
| | proxy generation location, render cache size limit | `system/proxyDirectory`, `system/renderCacheLimitGiB` | `MediaManagement::preferencesChanged()` (live; optimized media and render cache live in the cache folder) |
| System > Decode Options | hardware decoding (+ API table) | `playback/hwaccel` | `media::setPreferredHwAccel()` (new decoders) |
| System > Audio I/O | output device ("Automatic (<system device>)" or a device; the list follows devices being connected) | `system/audioOutputDevice` | `playback/AudioDeviceMonitor::reloadPreference()` on Save: every output switches at once, also while playing |
| | voice-over: input device (machine specific), count-in 0 to 10 s (3), extra latency 0 to 1000 ms (0), WAV bit depth (24) | `system/audioInputDevice`, `voiceOver/countInSeconds`, `voiceOver/latencyOffsetMs`, `voiceOver/bitDepth` | read when a track is armed and when a take is recorded (`ui/audio/VoiceOverController`) |
| User > UI Settings | colour theme, widget style (theme page), interface scale, smooth motion, animate timeline edits + animation speed | `ui/colorScheme`, `ui/widgetStyle`, `ui/scaleFactor`, `ui/smoothMotion`, `ui/animations`, `ui/animationSpeed` | theme actions (live), `main()` (next start), `uianim::reload()` (live) |
| User > Project Save and Load | autosave interval | `project/autosaveMinutes` | `AutosaveController` (live) |
| User > Editing | still / title+generator / transition durations, fast nudge, three-point editing, ripple delete gap, trim behaviour, ruler press jumps the playhead (48.1) | `edit/*` (`core/EditBehaviour.h`) | read at each edit (live) |
| | timeline zooms around playhead / mouse | `edit/zoomAnchor` (`prefs::zoomAroundMouse()`) | timeline wheel zoom (timeline module) |
| User > Playback Settings | playback resolution (Full default / Half / Quarter / Automatic), pre/post-roll, return after play around, restart at end, stop playback when the playhead is moved (48.2) | `playback/previewQuality` (+ `previewQualityRevision`), `playback/*` (`PlaybackBehaviour`) | `PlaybackResolution::load()` (menu, viewer combos, engines) + `PlaybackEngine::setBehaviour()` (live) |
| User > Keyboard | opens Keyboard Customization | — | `edit.keyboard_customization` |

## Notes and known gaps
- **UI scale** is stored as `ui/scaleFactor` ("auto" or a factor like "1.25", constant
  `prefs::kUiScale` in `PreferencesDialog.h`). It needs `main()` to set `QT_SCALE_FACTOR` from
  it before creating `QApplication` (app owner) — until then the setting has no effect.
- **Settings pages are registered** (`ui/common/SettingsPages.h`, docs/archive/plan.md 5.9 rule 4): each
  page names its group ("system" / "user") and section; the dialog lists the sections.
  Standard pages: `registerStandardSettingsPages()`; the app's theme adds "appearance"
  (colour theme + widget style) to the "ui" section, which applies through the
  `settings.color_scheme.*` / `settings.style.*` actions so the theme code stays the only
  place that applies themes. To add a page: subclass `SettingsPage` (read values in the
  constructor, store them in `apply()`) and `registry.add({id, title, icon, order, factory})`
  with `group` / `section` set.
- **Frame-rate changes** keep clip positions in frames (see `Project::setSettings()`); the dialog
  warns when the timeline has clips.
- Keyboard changes apply live so they can be tried; Cancel restores the state from when the
  dialog opened. A recorded key replaces the command's *primary* shortcut and keeps secondary
  ones (e.g. Ripple Delete's Shift+Backspace).

## How to extend
- **A new preference:** add the key and typed accessors to `src/core/Preferences.h` (core
  owner), a control in the matching group of `PreferencesDialog`, load it in the constructor and
  store it in `apply()`. If something must react immediately, connect to
  `PreferencesDialog::preferencesChanged` (or extend the callback in `connectDialogActions()`).
- **A new project setting:** extend `ProjectSettings` (core), then add the control here and
  map it in `settings()` / `setSettings()`.
- **A new dialog opened from a menu:** add the action (see `src/ui/common/readme.md`), then
  connect it in `connectDialogActions()`.

## Clip Attributes (attrs branch)
`RelinkDialog.h`: Media Pool > Relink: folder, options (subfolders, case, extension, closest name,
find / replace) and the preview table of `relink::plan()`; `MediaPoolPanel::relinkRows()` applies
`result()` as one undo step.
`ClipAttributesDialog.h`: Video / Audio / Timecode tabs (spec 31.6 - 31.8);
`clipattributes::edit()` / `apply()` (one undo step on the media pool items),
`timelineTargets()`. `clip.attributes` is connected in `connectDialogActions()`: the media of
the selected timeline clips, else the media pool selection (published into the action's data
by MediaPoolPanel).

Every dialog here ends its constructor with `dialogsizing::fit()` (`ui/common/DialogSizing.h`, spec 73): minimum and opening size come from the content and are capped to the screen; pages of a settings dialog sit in `PageScrollArea` so the dialog asks for the widest and tallest page.
