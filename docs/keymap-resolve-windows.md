# Keymap: DaVinci Resolve (Windows)

The built-in default keyboard profile (`resources/keymaps/resolve-windows.json`, profile id
`resolve-windows`). It reproduces the default Windows shortcuts of DaVinci Resolve's Edit page and
its global commands, written from general knowledge of how Resolve behaves (nothing copied from
Resolve's documentation).

**Confidence** says how sure we are that the key is Resolve's default:
- **sure**: well-known default, used daily;
- **likely**: believed correct, not verified against a running Resolve;
- **unsure**: best guess; please correct in the keymap file (and here) if it differs.

Counts: 469 commands; sure 108, likely 143, unsure 218.

Mouse (EditBehaviour, Preferences > Editing): wheel scrolls the tracks vertically, Ctrl+wheel
scrolls the timeline horizontally, Alt+wheel zooms the timeline (around the playhead by default;
"Zoom around: Mouse cursor" anchors it at the pointer), Shift+wheel changes the track height.
Confidence: likely.

To change a default: edit the table in `scripts/keymap-resolve-windows.py` and run it (it writes
the JSON file and this page); `test_actionregistry` checks
that every command has an entry and that no key is used twice.


## File and project

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| New Project | `file.new` | (none) | unsure | no known default (projects are created in Resolve's Project Manager); Ctrl+N is New Timeline |
| New Timeline | `timeline.new` | `Ctrl+N` | likely | File > New Timeline in Resolve; the dialog asks for the name |
| Project Manager | `file.project_manager` | `Shift+1` | likely | Shift+1 opens Resolve's Project Manager |
| Open Project (file dialog) | `file.open` | `Ctrl+O` | unsure | Ctrl+O unsure: Resolve opens projects from its Project Manager |
| Save Project | `file.save` | `Ctrl+S` | sure |  |
| Save Project As | `file.save_as` | `Ctrl+Shift+S` | sure |  |
| Pack Project (copy the project and its media into one single-file project) | `file.pack_project` | (none) | unsure | Kinoklip's own single-file projects; Resolve has no equivalent command, so no key |
| Unpack Project (write a single-file project's media to a folder, continue linked) | `file.unpack_project` | (none) | unsure | Kinoklip's own; no Resolve equivalent, no key |
| Compact Project (remove unused media and old saves from a single-file project) | `file.compact_project` | (none) | unsure | Kinoklip's own; no Resolve equivalent, no key |
| Verify Project File (check a single-file project; Repair after a crash) | `file.verify_project` | (none) | unsure | Kinoklip's own; no Resolve equivalent, no key |
| Import Media | `file.import_media` | `Ctrl+I` | sure |  |
| Import Media Folder (a folder and optionally its subfolders, as bins) | `file.import_media_folder` | (none) | likely | Resolve offers Add Folder (and SubFolders) into Media Pool from its media storage and media pool menus; no default key known |
| Import Timeline (OpenTimelineIO .otio file as a new timeline) | `file.import_timeline` | (none) | likely | File > Import > Timeline in Resolve (AAF, EDL, XML, OTIO among the formats); no default key known |
| Export Project Archive (the project and its media into one .dra folder) | `file.export_archive` | (none) | likely | File > Project Tools in Resolve; no default key known |
| Restore Project Archive (copy an archive folder back and open it) | `file.restore_archive` | (none) | likely | File > Project Tools in Resolve; no default key known |
| Merge Project Changes (bring in what another copy of the project changed) | `file.merge_changes` | (none) | likely | Kinoklip's own |
| Media Management (copy, move or transcode the media of the project) | `file.media_management` | (none) | likely | File > Media Management in Resolve; no default key known |
| Export Metadata (clip metadata of the media pool to a CSV file) | `file.export_metadata` | (none) | likely | File > Export > Metadata in Resolve; no default key known |
| Copy Credits (author and licence of the online media in the timeline) | `file.copy_credits` | (none) | unsure | Kinoklip's own; no default key |
| Import Metadata (clip metadata of the media pool from a CSV file) | `file.import_metadata` | (none) | likely | File > Import > Metadata in Resolve; no default key known |
| Save Layout as Preset | `settings.layout_save` | (none) | likely | Workspace > Layout Presets in Resolve; no default key known |
| Import Layout Preset (a .kklayout file) | `settings.layout_import` | (none) | unsure | Kinoklip's own; Resolve's layout presets have no import command here, so no key |
| Bounce Mix to Track | `timeline.bounce_mix` | (none) | likely | Timeline menu in Resolve; no default key known |
| Bounce Selected Tracks | `timeline.bounce_tracks` | (none) | likely | Timeline menu in Resolve; no default key known |
| Import Subtitle | `file.import_subtitle` | (none) | likely | File > Import > Subtitle in Resolve; no default key known |
| Quick Export | `file.quick_export` | (none) | likely | File > Quick Export in Resolve; no default key known |
| Export Timeline as EDL (CMX3600: V, A, A2, dissolves, M2 speed) | `file.export_edl` | (none) | likely | File > Export > Timeline in Resolve (EDL among the formats); no default key known |
| Export Timeline as OpenTimelineIO (.otio) | `file.export_otio` | (none) | likely | File > Export > Timeline in Resolve (OTIO among the formats); no default key known |
| Export Timeline Markers to EDL | `file.export_markers_edl` | (none) | likely | Resolve exports timeline markers to an EDL from its menus; no default key known |
| Export Timeline Markers to CSV | `file.export_markers_csv` | (none) | unsure | a marker list as CSV; no default key known |
| Project Settings | `file.project_settings` | `Shift+9` | sure |  |
| Quit | `file.quit` | `Ctrl+Q` | sure |  |

## Edit

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Undo | `edit.undo` | `Ctrl+Z` | sure |  |
| Redo | `edit.redo` | `Ctrl+Shift+Z` | sure |  |
| Open History Window (the undo steps by name; click one to go back or forward to it) | `edit.history_window` | (none) | likely | Edit > History > Open History Window in Resolve; no default key known |
| Cut | `edit.cut` | `Ctrl+X` | sure |  |
| Copy | `edit.copy` | `Ctrl+C` | sure |  |
| Paste | `edit.paste` | `Ctrl+V` | sure |  |
| Paste Insert | `edit.paste_insert` | `Ctrl+Shift+V` | sure |  |
| Paste Attributes | `edit.paste_attributes` | `Alt+V` | sure |  |
| Ripple Cut | `edit.ripple_cut` | `Ctrl+Shift+X` | sure |  |
| Delete Selected (lift, leaves a gap) | `edit.delete` | `Backspace` | sure |  |
| Ripple Delete | `edit.ripple_delete` | `Del` / `Shift+Backspace` | sure |  |
| Delete Gaps | `edit.delete_gaps` | (none) | likely | menu command without a default key |
| Ripple Delete Silence (cut the silent parts out of the selected audio clips and their linked clips) | `edit.ripple_delete_silence` | (none) | likely | Resolve 20 offers Ripple Delete Silence on the timeline clip menu; no default key known |
| Select All | `edit.select_all` | `Ctrl+A` | sure |  |
| Deselect All | `edit.deselect_all` | `Ctrl+Shift+A` | sure |  |
| Select Clips Forward (auto-select tracks) | `edit.select_forward` | `Y` | unsure |  |
| Select Clips Backward (auto-select tracks) | `edit.select_backward` | `Ctrl+Y` | unsure |  |
| Select Clips Forward on All Tracks | `edit.select_forward_all` | `Alt+Y` | unsure |  |
| Select Clips Backward on All Tracks | `edit.select_backward_all` | `Ctrl+Alt+Y` | unsure |  |
| Insert Clip | `edit.insert` | `F9` | sure |  |
| Overwrite Clip | `edit.overwrite` | `F10` | sure |  |
| Ripple Overwrite | `edit.ripple_overwrite` | `Shift+F10` | likely |  |
| Replace Clip | `edit.replace` | `F11` | sure |  |
| Fit to Fill | `edit.fit_to_fill` | `Shift+F11` | sure |  |
| Place on Top | `edit.place_on_top` | `F12` | sure |  |
| Append at End | `edit.append_at_end` | `Shift+F12` | sure |  |
| Keyboard Customization | `edit.keyboard_customization` | `Ctrl+Alt+K` | sure |  |
| Preferences | `edit.preferences` | `Ctrl+,` | likely |  |
| Vim Mode | `settings.vim_mode` | (none) | unsure | Kinoklip's own option (Vim keys); Resolve has no counterpart |

## Tools and trimming

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Selection Mode | `tool.select` | `A` | sure |  |
| Trim Edit Mode | `tool.trim` | `T` | sure |  |
| Blade Edit Mode | `tool.blade` | `B` | sure |  |
| Dynamic Trim Mode (J/K/L trim the selected edit) | `trim.dynamic` | `W` | sure |  |
| Nudge / Trim One Frame Left | `trim.nudge_left` | `,` | sure |  |
| Nudge / Trim One Frame Right | `trim.nudge_right` | `.` | sure |  |
| Nudge / Trim Several Frames Left | `trim.nudge_left_multi` | `Shift+,` | sure |  |
| Nudge / Trim Several Frames Right | `trim.nudge_right_multi` | `Shift+.` | sure |  |
| Slip Clip Left One Frame | `trim.slip_left` | `Alt+,` | unsure | slips the selected clips; works in any tool |
| Slip Clip Right One Frame | `trim.slip_right` | `Alt+.` | unsure | slips the selected clips; works in any tool |
| Slide Clip Left One Frame | `trim.slide_left` | `Ctrl+Alt+,` | unsure | slides the selected clips between their neighbours |
| Slide Clip Right One Frame | `trim.slide_right` | `Ctrl+Alt+.` | unsure | slides the selected clips between their neighbours |
| Trim Start to Playhead (leaves a gap) | `trim.trim_start` | `Shift+[` | sure |  |
| Trim End to Playhead (leaves a gap) | `trim.trim_end` | `Shift+]` | sure |  |
| Ripple Trim Start to Playhead (closes the gap) | `trim.ripple_trim_start` | `Ctrl+Shift+[` | sure | On a US layout Qt may deliver Ctrl+Shift+{; the timeline accepts both (spec 8.10). |
| Ripple Trim End to Playhead (closes the gap) | `trim.ripple_trim_end` | `Ctrl+Shift+]` | sure | On a US layout Qt may deliver Ctrl+Shift+}; the timeline accepts both (spec 8.10). |
| Extend Edit to Playhead | `trim.extend_edit` | `E` | sure |  |
| Toggle Edit Point Side (out / roll / in) | `trim.cycle_edit` | `U` | sure |  |
| Select Nearest Edit Point | `trim.select_nearest_edit` | `V` | sure |  |
| Select Nearest Clip or Gap | `trim.select_nearest_clip` | `Shift+V` | likely |  |
| Swap Clip with Previous | `trim.swap_left` | `Ctrl+Shift+,` | likely |  |
| Swap Clip with Next | `trim.swap_right` | `Ctrl+Shift+.` | likely |  |
| Move Clips Up a Track (video clips of the selection, else its audio) | `trim.move_up` | `Alt+Up` | unsure | Kinoklip binds Alt+Up / Alt+Down; Resolve's default for moving clips between tracks is not confirmed |
| Move Clips Down a Track | `trim.move_down` | `Alt+Down` | unsure |  |
| Trim Editor (the frames on both sides of the selected edit point, with trim buttons) | `trim.trim_editor` | (none) | unsure | Kinoklip's menu entry for Resolve's Trim Editor; no default key known |

## Timeline

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Split Clip (Razor) at Playhead | `edit.split` | `Ctrl+\` | sure | Ctrl+B is not a default (owner feedback alpha.1 #8). |
| Join Clips (remove a through edit) | `edit.join` | `Alt+\` | likely | Resolve's Join Clips sits beside Split Clip (Ctrl+\) on Alt+\ |
| Add Default Transition | `timeline.add_transition` | `Ctrl+T` | sure |  |
| Snapping | `timeline.snapping` | `N` | sure |  |
| Linked Selection | `timeline.linked_selection` | `Ctrl+Shift+L` | sure |  |
| Audio Scrubbing (a short sound while the playhead is dragged or stepped) | `timeline.audio_scrubbing` | `Shift+S` | sure |  |
| Zoom In | `timeline.zoom_in` | `Ctrl+=` | sure |  |
| Zoom Out | `timeline.zoom_out` | `Ctrl+-` | sure |  |
| Zoom to Fit | `timeline.zoom_fit` | `Shift+Z` | sure |  |
| Detect Scene Cuts… | `timeline.detect_scene_cuts` | (none) | unsure |  |
| Add Video Track | `timeline.add_video_track` | (none) | likely |  |
| Add Audio Track | `timeline.add_audio_track` | (none) | likely |  |
| Add Subtitle Track | `timeline.add_subtitle_track` | (none) | likely | Timeline > Add Track > Subtitle Track in Resolve; no default key known |
| Add Subtitle (caption at the playhead) | `timeline.add_subtitle` | (none) | unsure | Resolve adds captions from the subtitle track's right-click menu; no default key known |
| Create Subtitles from Audio… | `timeline.create_subtitles` | (none) | unsure | Timeline > Create Subtitles from Audio in Resolve; no default key known |
| Delete Empty Tracks | `timeline.delete_empty_tracks` | (none) | likely | track header context menu command without a default key |
| Lock All Tracks | `timeline.lock_all_tracks` | (none) | likely | track header context menu command without a default key |
| Unlock All Tracks | `timeline.unlock_all_tracks` | (none) | likely | track header context menu command without a default key |
| Duplicate Timeline | `timeline.duplicate` | (none) | likely | media pool / Timeline menu command without a default key |
| New Reframed Timeline… | `timeline.reframe_copy` | (none) | likely | Timeline context menu > New Timeline with another aspect ratio (Smart Reframe); no default key known |
| Delete Timeline | `timeline.delete` | (none) | likely | media pool command without a default key (Delete in the media pool deletes the selected timeline item) |
| Timeline Settings | `timeline.settings` | (none) | unsure | no known default key |
| Next Timeline Tab | `timeline.next_tab` | `Ctrl+Tab` | unsure | Kinoklip addition (browser-style); no known Resolve default |
| Previous Timeline Tab | `timeline.prev_tab` | `Ctrl+Shift+Tab` | unsure | Kinoklip addition (browser-style); no known Resolve default |
| Close Timeline Tab | `timeline.close_tab` | (none) | unsure | no known Resolve default; the tab's close button or its context menu |

## Track destination and auto track selectors

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Video Destination V1 | `timeline.target_video_1` | `Alt+1` | likely |  |
| Video Destination V2 | `timeline.target_video_2` | `Alt+2` | likely |  |
| Video Destination V3 | `timeline.target_video_3` | `Alt+3` | likely |  |
| Video Destination V4 | `timeline.target_video_4` | `Alt+4` | likely |  |
| Video Destination V5 | `timeline.target_video_5` | `Alt+5` | likely |  |
| Video Destination V6 | `timeline.target_video_6` | `Alt+6` | likely |  |
| Video Destination V7 | `timeline.target_video_7` | `Alt+7` | likely |  |
| Video Destination V8 | `timeline.target_video_8` | `Alt+8` | likely |  |
| Audio Destination A1 | `timeline.target_audio_1` | `Ctrl+Alt+1` | likely | Timeline > Track Destination Selection in Resolve: Alt+n for video, Ctrl+Alt+n for audio |
| Audio Destination A2 | `timeline.target_audio_2` | `Ctrl+Alt+2` | likely |  |
| Audio Destination A3 | `timeline.target_audio_3` | `Ctrl+Alt+3` | likely |  |
| Audio Destination A4 | `timeline.target_audio_4` | `Ctrl+Alt+4` | likely |  |
| Audio Destination A5 | `timeline.target_audio_5` | `Ctrl+Alt+5` | likely |  |
| Audio Destination A6 | `timeline.target_audio_6` | `Ctrl+Alt+6` | likely |  |
| Audio Destination A7 | `timeline.target_audio_7` | `Ctrl+Alt+7` | likely |  |
| Audio Destination A8 | `timeline.target_audio_8` | `Ctrl+Alt+8` | likely |  |
| Toggle Auto Select V1 | `timeline.auto_select_video_1` | `Ctrl+1` | likely |  |
| Toggle Auto Select V2 | `timeline.auto_select_video_2` | `Ctrl+2` | likely |  |
| Toggle Auto Select V3 | `timeline.auto_select_video_3` | `Ctrl+3` | likely |  |
| Toggle Auto Select V4 | `timeline.auto_select_video_4` | `Ctrl+4` | likely |  |
| Toggle Auto Select V5 | `timeline.auto_select_video_5` | `Ctrl+5` | likely |  |
| Toggle Auto Select V6 | `timeline.auto_select_video_6` | `Ctrl+6` | likely |  |
| Toggle Auto Select V7 | `timeline.auto_select_video_7` | `Ctrl+7` | likely |  |
| Toggle Auto Select V8 | `timeline.auto_select_video_8` | `Ctrl+8` | likely |  |
| Toggle Auto Select A1 | `timeline.auto_select_audio_1` | `Ctrl+Shift+1` | unsure |  |
| Toggle Auto Select A2 | `timeline.auto_select_audio_2` | `Ctrl+Shift+2` | unsure |  |
| Toggle Auto Select A3 | `timeline.auto_select_audio_3` | `Ctrl+Shift+3` | unsure |  |
| Toggle Auto Select A4 | `timeline.auto_select_audio_4` | `Ctrl+Shift+4` | unsure |  |
| Toggle Auto Select A5 | `timeline.auto_select_audio_5` | `Ctrl+Shift+5` | unsure |  |
| Toggle Auto Select A6 | `timeline.auto_select_audio_6` | `Ctrl+Shift+6` | unsure |  |
| Toggle Auto Select A7 | `timeline.auto_select_audio_7` | `Ctrl+Shift+7` | unsure |  |
| Toggle Auto Select A8 | `timeline.auto_select_audio_8` | `Ctrl+Shift+8` | unsure |  |

## Clip

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Enable / Disable Clip | `clip.toggle_enabled` | `D` | sure |  |
| Flag Clip (toggles the flag colour picked in the tool bar's flag menu on the selected clips' media) | `clip.flag` | (none) | likely | Resolve's timeline tool bar flag button with its colour drop-down; no default key known |
| Match Frame (load the source at this frame) | `clip.match_frame` | `F` | sure |  |
| Change Clip Duration | `clip.change_duration` | `Ctrl+D` | sure |  |
| Change Clip Speed | `clip.change_speed` | `R` | likely |  |
| Retime Controls (speed bar on the selected clips) | `clip.retime_controls` | `Ctrl+R` | sure |  |
| Elastic Wave (stretch parts of a sound on the clip) | `clip.elastic_wave` | (none) | unsure | right-click a clip in Resolve; no default key known |
| Normalize Audio Levels (sample peak, true peak or BS.1770 loudness; relative or independent) | `clip.normalize_audio` | (none) | likely | Resolve's clip context menu / Clip menu command; no default key known |
| Remix Music (shorten or lengthen a song at its own beats) | `clip.remix_music` | (none) | unsure | Kinoklip's own; no default key |
| Increase Clip Speed by 10% (percentage points: 100 % -> 110 %) | `clip.speed_increase` | (none) | unsure | no Resolve default key is known; assign one in Keyboard Customization |
| Decrease Clip Speed by 10% (percentage points, at least 10 %) | `clip.speed_decrease` | (none) | unsure | no Resolve default key is known; assign one in Keyboard Customization |
| Freeze Frame (the clip shows the frame at the playhead) | `clip.freeze_frame` | `Shift+R` | sure |  |
| Reset Clip Speed | `clip.reset_speed` | (none) | likely | Retime Controls menu command without a default key |
| Retime Curve (opens the clip's retime curve in the curve editor) | `clip.retime_curve` | `Ctrl+Shift+R` | likely |  |
| New Compound Clip | `clip.new_compound` | (none) | likely | Clip menu / clip context menu command without a default key in Resolve |
| New Fusion Clip | `clip.new_fusion` | (none) | likely | Clip menu / clip context menu command without a default key in Resolve |
| Open in Timeline (compound clip) | `clip.open_in_timeline` | (none) | likely | context menu command without a default key |
| Decompose in Place (compound clip) | `clip.decompose` | (none) | likely | context menu command without a default key |
| Open in Compositing Page (the clip's node graph) | `clip.open_in_compositing` | (none) | likely | timeline clip context menu command without a default key |
| Reset Composition (remove the clip's node graph) | `clip.reset_composition` | (none) | likely | timeline clip context menu command without a default key |
| Link / Unlink Clips | `clip.link` | `Ctrl+Alt+L` | likely | Resolve has one toggle; Kinoklip's Link toggles too. |
| Unlink Clips | `clip.unlink` | (none) | likely |  |
| Add Keyframe (inspector) | `clip.add_keyframe` | `Alt+K` | unsure | toggles a key on the last touched inspector parameter; Resolve default not confirmed |
| Add Rectangle Mask | `mask.add_rectangle` | (none) | unsure | Clip > Add Mask; no Resolve default key known, none assigned. In the viewer, editing keys (Delete, Backspace, Enter, Esc) act on the active mask while the viewer has focus. |
| Add Ellipse Mask | `mask.add_ellipse` | (none) | unsure | no default key known |
| Add Polygon Mask (click points in the viewer) | `mask.add_polygon` | (none) | unsure | no default key known |
| Add Bezier Mask (pen: click corners, drag smooth points) | `mask.add_bezier` | (none) | unsure | no default key known |
| Add Freehand Mask (draw in the viewer) | `mask.add_freehand` | (none) | unsure | no default key known |
| Previous Keyframe | `clip.prev_keyframe` | `[` | likely |  |
| Next Keyframe | `clip.next_keyframe` | `]` | likely |  |
| Delete Keyframes | `clip.delete_keyframe` | (none) | unsure | no known default; Delete / Backspace act on selected keys while the keyframe or curve editor has focus |
| Copy Keyframes | `clip.copy_keyframes` | (none) | unsure | no known default; Ctrl+C acts on selected keys while the keyframe or curve editor has focus |
| Paste Keyframes | `clip.paste_keyframes` | (none) | unsure | no known default; Ctrl+V pastes keys at the playhead while the keyframe or curve editor has focus |
| Keyframe Linear (selected keys, else the keys at the playhead of the selected clips) | `clip.keyframe_linear` | (none) | unsure | Fusion Spline editor key L works only while a Keyframes or Spline panel has the focus (its own key, not a global one) |
| Keyframe Ease In (selected keys, else the keys at the playhead of the selected clips) | `clip.keyframe_ease_in` | (none) | unsure | no default key known |
| Keyframe Ease Out (selected keys, else the keys at the playhead of the selected clips) | `clip.keyframe_ease_out` | (none) | unsure | no default key known |
| Keyframe Ease In and Out (selected keys, else the keys at the playhead of the selected clips) | `clip.keyframe_ease_in_out` | (none) | unsure | Fusion Spline editor key T works only while a Keyframes or Spline panel has the focus (its own key) |
| Keyframe Smooth | `clip.keyframe_smooth` | (none) | unsure | no global key: the Keyframes and Spline panels have their own S / I / O / V / F keys while focused |
| Keyframe Step In | `clip.keyframe_step_in` | (none) | unsure | no global key: the Keyframes and Spline panels have their own S / I / O / V / F keys while focused |
| Keyframe Step Out | `clip.keyframe_step_out` | (none) | unsure | no global key: the Keyframes and Spline panels have their own S / I / O / V / F keys while focused |
| Set Loop (after the last keyframe) | `clip.keyframe_loop` | (none) | unsure | Fusion's Set Loop is a spline editor button and context menu entry; no key |
| Set Ping-Pong (after the last keyframe) | `clip.keyframe_ping_pong` | (none) | unsure | Fusion's Set Ping-Pong is a spline editor button and context menu entry; no key |
| Set Relative (after the last keyframe) | `clip.keyframe_relative` | (none) | unsure | Fusion's Set Relative is a spline editor button and context menu entry; no key |
| Linear Extrapolation (after the last keyframe) | `clip.keyframe_extrapolate_linear` | (none) | unsure | Kinoklip's own, no key |
| Remove Loop (hold the last value) | `clip.keyframe_no_loop` | (none) | unsure | no key |
| Set Pre-Loop (before the first keyframe) | `clip.keyframe_pre_loop` | (none) | unsure | Fusion lists Pre-Loop in the spline editor context menu only; no key |
| Set Pre-Ping-Pong | `clip.keyframe_pre_ping_pong` | (none) | unsure | context menu only in Fusion; no key |
| Set Pre-Relative | `clip.keyframe_pre_relative` | (none) | unsure | context menu only in Fusion; no key |
| Linear Extrapolation Before the first keyframe | `clip.keyframe_pre_extrapolate_linear` | (none) | unsure | Kinoklip's own, no key |
| Remove Pre-Loop | `clip.keyframe_pre_no_loop` | (none) | unsure | no key |
| Reverse Keyframes (mirror the selected keys in time) | `clip.keyframe_reverse` | (none) | unsure | no global key: the Keyframes and Spline panels have their own S / I / O / V / F keys while focused |
| Fit Keyframe Editor to Curves | `clip.keyframe_fit` | (none) | unsure | no global key: the Keyframes and Spline panels have their own S / I / O / V / F keys while focused |
| Show Keyframe Editor | `clip.toggle_keyframe_editor` | (none) | likely | Resolve uses the clip's keyframe button; no default key |
| Show Curve Editor | `clip.toggle_curve_editor` | (none) | likely | Resolve uses the clip's curve button; no default key |

## Marking and markers

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Mark In | `mark.in` | `I` | sure |  |
| Mark Out | `mark.out` | `O` | sure |  |
| Mark Clip | `mark.clip` | `X` | sure |  |
| Mark Selection | `mark.selection` | `Shift+A` | sure |  |
| Make Subclip (the marked part of the source clip) | `mark.make_subclip` | `Alt+B` | sure |  |
| Clear In | `mark.clear_in` | `Alt+I` | sure |  |
| Clear Out | `mark.clear_out` | `Alt+O` | sure |  |
| Clear In and Out | `mark.clear_both` | `Alt+X` | sure |  |
| Go to In | `mark.go_to_in` | `Shift+I` | sure |  |
| Go to Out | `mark.go_to_out` | `Shift+O` | sure |  |
| Add Marker (on the selected clip: clip marker) | `mark.add_marker` | `M` | sure |  |
| Add and Modify Marker | `mark.modify_marker` | `Ctrl+M` | sure |  |
| Delete Marker | `mark.delete_marker` | `Alt+M` | likely |  |
| Delete All Markers | `mark.delete_all_markers` | (none) | likely | Markers menu command without a default key |

## Pages and view

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Boring Detector | `view.boring_detector` | (none) | unsure | timeline view option in Resolve; no default key known |
| Boring Detector Limits | `view.boring_detector_limits` | (none) | unsure | no default key known |
| Expand View (the timeline viewer over the full height) | `view.expand_viewer` | (none) | unsure | no default key known |
| Sync Bin (all cameras at the playhead, Cut page) | `cut.sync_bin` | (none) | unsure | a button in Resolve's Cut page; no default key known |
| Metronome on / off (Fairlight) | `audio.metronome` | (none) | unsure | no default key known |
| Metronome Settings | `audio.metronome_settings` | (none) | unsure | no default key known |
| Remove Attributes | `edit.remove_attributes` | (none) | likely | Edit > Remove Attributes in Resolve; no default key known |
| Apply Grade from One Clip Prior | `color.grade_prior_1` | `=` | likely | Resolve's Color page key |
| Apply Grade from Two Clips Prior | `color.grade_prior_2` | `-` | likely | Resolve's Color page key |
| Data Burn-In | `view.data_burn_in` | (none) | unsure | Workspace > Data Burn-In in Resolve; no default key known |
| Media Page | `view.page_media` | `Shift+2` | sure |  |
| Cut Page | `view.page_cut` | `Shift+3` | sure |  |
| Edit Page | `view.page_edit` | `Shift+4` | sure |  |
| Compositing Page (node compositing of the selected clip) | `view.page_compositing` | `Shift+5` | sure |  |
| Color Page (grade the clip under the playhead) | `view.page_color` | `Shift+6` | sure |  |
| Audio Page | `view.page_audio` | `Shift+7` | sure |  |
| Deliver Page | `view.page_deliver` | `Shift+8` | sure |  |
| Media Pool panel | `view.toggle_media_pool` | (none) | likely |  |
| Effects panel | `view.toggle_effects` | (none) | likely |  |
| Edit Index panel | `view.toggle_edit_index` | (none) | likely |  |
| Transcript panel (edit by text) | `view.toggle_transcript` | (none) | likely |  |
| Spline panel (Compositing page curves of the selected nodes) | `view.toggle_spline` | (none) | unsure | interface bar toggle; no default key known, none assigned |
| Nodes panel (Compositing page node editor) | `view.toggle_nodes` | (none) | unsure | interface bar toggle; no default key known, none assigned |
| Keyframes panel (keyframe editor window) | `view.toggle_keyframes` | (none) | unsure | Kinoklip's large keyframe editor; no default key is known, none assigned. |
| Online Resources panel (free stock media) | `view.toggle_online_resources` | (none) | unsure | Kinoklip's own; no default key |
| Keyframes Panel: Toggle Keyframe / Curve | `view.keyframes_panel_toggle_view` | (none) | unsure | Third-party guides name a Toggle Keyframe/Curve command in Resolve's Keyboard Customization, with no default key; none assigned. |
| Gallery panel (Color page stills) | `view.toggle_gallery` | (none) | unsure | Color page interface bar toggle; no default key known, none assigned |
| LUTs | `view.show_luts` | (none) | unsure |  |
| Clips panel (Color page thumbnail strip) | `view.toggle_clips` | (none) | unsure | Color page interface bar toggle; no default key known, none assigned |
| Timeline panel (Color page mini timeline) | `view.toggle_color_timeline` | (none) | unsure | Color page interface bar toggle; no default key known, none assigned |
| Scopes panel (Color page scopes) | `view.toggle_scopes` | (none) | unsure | Color page interface bar toggle (Resolve docks the scopes in a Color page palette); no default key known |
| Stacked Timelines (two timelines one above the other) | `view.stacked_timelines` | (none) | likely | a timeline view option in Resolve; no default key known |
| Mixer panel | `view.toggle_mixer` | (none) | likely |  |
| Metadata panel | `view.toggle_metadata` | (none) | likely |  |
| Inspector panel | `view.toggle_inspector` | (none) | likely |  |
| Single Viewer Mode | `view.single_viewer` | (none) | unsure |  |
| Full Height Left Column | `view.left_column_full_height` | (none) | unsure |  |
| Full Height Right Column | `view.right_column_full_height` | (none) | unsure |  |
| Toggle Source / Timeline Viewer | `view.toggle_source_timeline` | `Q` | sure |  |
| Viewer Full Screen | `view.fullscreen_viewer` | `Ctrl+F` | likely |  |
| Viewer Zoom to Fit (the viewer under the pointer, else the one with focus, else all) | `view.viewer_zoom_fit` | `Z` | unsure | owner request on 0.4.1; Shift+Z (Zoom to Fit) also fits a viewer that has focus. |
| On-Screen Transform Controls (viewer on-screen controls: Transform) | `view.onscreen_transform` | (none) | unsure | Resolve picks the viewer overlay from the on-screen controls menu; no default key is known, none assigned. |
| On-Screen Mask Controls (viewer on-screen controls: Mask) | `view.onscreen_masks` | (none) | unsure | Resolve picks the viewer overlay from the on-screen controls menu; no default key is known, none assigned. |
| On-Screen Crop Controls (viewer on-screen controls: Crop) | `view.onscreen_crop` | (none) | unsure | Resolve picks the viewer overlay from the on-screen controls menu; no default key is known, none assigned. |
| On-Screen Dynamic Zoom Controls (viewer on-screen controls: Dynamic Zoom) | `view.onscreen_dynamic_zoom` | (none) | unsure | Resolve picks the viewer overlay from the on-screen controls menu; no default key is known, none assigned. |
| Full Screen Window | `view.fullscreen` | `Ctrl+Shift+F` | unsure |  |
| Reset UI Layout (Workspace menu: the default panels and sizes of every page) | `view.reset_ui_layout` | (none) | unsure | no default key is known, none assigned. |
| Dual Screen: On (Workspace menu: viewers and scopes on the second screen) | `view.dual_screen_on` | (none) | unsure | no default key is known, none assigned. |
| Dual Screen: Off (every floating panel docks) | `view.dual_screen_off` | (none) | unsure | no default key is known, none assigned. |
| Swap Screens (Workspace > Dual Screen) | `view.swap_screens` | (none) | unsure | no default key is known, none assigned. |
| Resolve Look | `view.resolve_look` | (none) | unsure |  |
| Show Interface Toolbar | `view.show_interface_toolbar` | (none) | unsure |  |
| Show Page Navigation | `view.show_page_navigation` | (none) | unsure |  |
| Show Icons and Labels | `view.page_bar_labels` | (none) | unsure |  |
| Show Icons Only | `view.page_bar_icons` | (none) | unsure |  |
| Page Bar at the Bottom | `view.page_bar_bottom` | (none) | unsure |  |
| Page Switcher in the Menu Bar | `view.page_bar_menu` | (none) | unsure |  |
| Plugins... (Workspace menu: opens Preferences > Plugins) | `settings.plugins` | (none) | unsure | Kinoklip's own; Resolve has no such command; no default key |
| Show Rulers (pixel rulers along the viewer's top and left edges) | `view.show_rulers` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Show Guides (viewer guide lines, never rendered) | `view.guides_show` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Lock Guides | `view.guides_lock` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Snap to Guides (on-screen transform drags) | `view.guides_snap` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Add Horizontal Guide (through the picture centre) | `view.guide_add_horizontal` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Add Vertical Guide (through the picture centre) | `view.guide_add_vertical` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Clear Guides | `view.guides_clear` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Guide Color | `view.guide_color` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Save Guides as Preset | `view.guide_save_preset` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Safe Area: Action Safe (90 %) | `view.safe_action` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Safe Area: Title Safe (80 %) | `view.safe_title` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Safe Area: Centre Mark | `view.safe_centre` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Aspect Marker: None | `view.aspect_none` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Aspect Marker: 2.39:1 | `view.aspect_2_39` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Aspect Marker: 1.85:1 | `view.aspect_1_85` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Aspect Marker: 4:3 | `view.aspect_4_3` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Aspect Marker: 1:1 | `view.aspect_1_1` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Aspect Marker: 4:5 | `view.aspect_4_5` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Aspect Marker: 9:16 | `view.aspect_9_16` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Show Grid | `view.grid_show` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Grid: Rule of Thirds | `view.grid_thirds` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Grid: 4 x 4 | `view.grid_quarters` | (none) | unsure | viewer overlay; no default key is known, none assigned. |
| Grid: Custom N x N | `view.grid_custom` | (none) | unsure | viewer overlay; no default key is known, none assigned. |

## Playback and navigation

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Play / Stop | `transport.play_pause` | `Space` | sure |  |
| Play Reverse | `transport.play_reverse` | `Shift+Space` | likely |  |
| Shuttle Reverse (J, again = faster) | `transport.shuttle_reverse` | `J` | sure |  |
| Stop (K; K+J / K+L step and slow play) | `transport.shuttle_stop` | `K` | sure |  |
| Shuttle Forward (L, again = faster) | `transport.shuttle_forward` | `L` | sure |  |
| Record Voice-Over (count-in, then record the armed audio track while the timeline plays) | `transport.record` | `Ctrl+Alt+R` | unsure | Resolve records from the armed track of the Fairlight page; its key is not known, so Kinoklip's own free key is used |
| Previous Frame | `transport.prev_frame` | `Left` | sure |  |
| Next Frame | `transport.next_frame` | `Right` | sure |  |
| Back One Second | `transport.back_1s` | `Shift+Left` | sure |  |
| Forward One Second | `transport.forward_1s` | `Shift+Right` | sure |  |
| Previous Edit | `transport.prev_edit` | `Up` | sure |  |
| Next Edit | `transport.next_edit` | `Down` | sure |  |
| Go to Timeline Start | `transport.go_to_start` | `Home` | sure |  |
| Go to Timeline End | `transport.go_to_end` | `End` | sure |  |
| Previous Marker | `transport.prev_marker` | `Shift+Up` | sure |  |
| Next Marker | `transport.next_marker` | `Shift+Down` | sure |  |
| Loop | `transport.loop` | `Ctrl+/` | sure |  |
| Ping Pong Playback | `transport.ping_pong` | (none) | unsure | Kinoklip's own second playback mode; no key |
| Play In to Out | `transport.play_in_out` | `Alt+/` | sure |  |
| Play Around Current Frame | `transport.play_around` | `/` | sure |  |
| Timeline Proxy Resolution: Full | `playback.resolution_full` | (none) | sure | menu command without a default key |
| Timeline Proxy Resolution: Half | `playback.resolution_half` | (none) | sure | menu command without a default key |
| Timeline Proxy Resolution: Quarter | `playback.resolution_quarter` | (none) | sure | menu command without a default key |
| Automatic proxy resolution (Kinoklip) | `playback.resolution_auto` | (none) | sure | no Resolve equivalent; Resolve's closest is Performance Mode |
| Proxy Handling: Prefer Proxies | `playback.proxy_prefer` | (none) | likely | menu command without a default key (Playback > Proxy Handling) |
| Proxy Handling: Prefer Camera Originals | `playback.proxy_originals` | (none) | likely | menu command without a default key |
| Proxy Handling: Disable All Proxies | `playback.proxy_disable` | (none) | likely | menu command without a default key |
| Use Proxy Media If Available | `playback.use_proxy` | (none) | unsure | no default key known; toggles between Prefer Proxies and Disable All Proxies |
| Use Optimized Media If Available | `playback.use_optimized` | (none) | likely | menu command without a default key |
| Render Cache: None | `playback.render_cache_none` | (none) | likely | menu command without a default key |
| Render Cache: Smart | `playback.render_cache_smart` | (none) | likely | menu command without a default key |
| Render Cache: User | `playback.render_cache_user` | (none) | likely | menu command without a default key |
| Delete Render Cache (all) | `playback.delete_render_cache` | (none) | unsure | Resolve offers All / Unused / Selected Clips; Kinoklip deletes all |
| Render Cache Clip Output | `clip.render_cache_output` | (none) | likely | clip context menu command without a default key |
| Clip Attributes (pixel aspect, data levels, field order, rotation, audio channels, start timecode) | `clip.attributes` | (none) | likely | media pool / timeline clip context menu command; no default key known |
| Smart Reframe… | `clip.smart_reframe` | (none) | likely | Clip > Smart Reframe in Resolve; no default key known |

## Media pool

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Generate Optimized Media | `mediapool.generate_optimized` | (none) | likely | media pool context menu, no default key |
| Generate Proxy Media | `mediapool.generate_proxy` | (none) | likely | media pool context menu, no default key |
| Stop generating proxy / optimized media | `mediapool.stop_generation` | (none) | unsure | Resolve stops from its progress dialog; Kinoklip from the context menu |
| Link Proxy Media | `mediapool.link_proxy` | (none) | likely | media pool context menu, no default key |
| Unlink Proxy Media | `mediapool.unlink_proxy` | (none) | likely | media pool context menu, no default key |
| Delete Proxy Media | `mediapool.delete_proxy` | (none) | likely | media pool context menu, no default key |
| Delete Optimized Media | `mediapool.delete_optimized` | (none) | likely | media pool context menu, no default key |
| New Bin | `mediapool.new_bin` | `Ctrl+Shift+N` | likely | File > New Bin |
| New Smart Bin | `mediapool.new_smart_bin` | (none) | likely | File menu / bin list context menu, no default key |
| Transcribe (media pool selection) | `mediapool.transcribe` | (none) | unsure | media pool context menu; Kinoklip's own |
| Select Clips in Timeline (media pool selection) | `mediapool.select_in_timeline` | (none) | unsure | media pool context menu; Kinoklip's wording |
| Save a Copy to Computer (media pool, stored media) | `mediapool.save_copy` | (none) | unsure | media pool context menu; Kinoklip's wording |
| Remove Unused Clips | `mediapool.remove_unused` | (none) | likely | media pool context menu, asks first, no default key |
| Show Bin List (media pool sidebar) | `view.show_bin_list` | (none) | likely | media pool toolbar button, no default key |
| Video Scopes (floating window: waveform, parade, vectorscope, histogram) | `view.video_scopes` | `Ctrl+Shift+W` | likely | Workspace > Video Scopes in Resolve; Kinoklip's window shows two scopes of the program picture |
| Find in Media Pool (timeline clip) | `timeline.find_in_media_pool` | `Alt+F` | likely | timeline clip context menu |

## Multicam and sync

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Create New Multicam Clip Using Selected Clips (media pool) | `mediapool.new_multicam` | (none) | likely | media pool context menu command without a default key in Resolve |
| New Fusion Composition (media pool) | `mediapool.new_fusion_composition` | (none) | likely | media pool context menu command without a default key in Resolve |
| New Fusion Clip (media pool) | `mediapool.new_fusion_clip` | (none) | likely | media pool context menu command without a default key in Resolve |
| Sync and Place on Timeline: Based on Waveform | `mediapool.sync_waveform` | (none) | unsure | Kinoklip's command (Resolve's closest is Auto Sync Audio > Based on Waveform in the media pool); no default key |
| Sync and Place on Timeline: Based on Timecode | `mediapool.sync_timecode` | (none) | unsure | Kinoklip's command (Resolve: Auto Sync Audio > Based on Timecode); no default key |
| Sync and Place on Timeline: Based on In Points | `mediapool.sync_in_points` | (none) | unsure | Kinoklip's command (Resolve: Auto Sync Audio > Based on In Points); no default key |
| Auto Align Clips: Based on Waveform (timeline clip menu) | `clip.auto_align_waveform` | (none) | likely | timeline context menu command without a default key in Resolve |
| Auto Align Clips: Based on Timecode (timeline clip menu) | `clip.auto_align_timecode` | (none) | likely | timeline context menu command without a default key in Resolve |
| Multicam Viewer (source viewer mode: Multicam) | `view.multicam_viewer` | (none) | likely | Resolve picks Multicam in the source viewer's mode menu; no default key is known, none assigned |
| Flatten Multicam Clip | `multicam.flatten` | (none) | likely | timeline context menu command without a default key |
| Multicam Cut Mode | `multicam.mode_cut` | (none) | unsure | Resolve switches cut / switch with buttons above the multicam viewer; no default key is known |
| Multicam Switch Mode | `multicam.mode_switch` | (none) | unsure | see Multicam Cut Mode |
| Multicam: Video and Audio | `multicam.target_both` | (none) | unsure | Resolve's video / audio / both buttons of the multicam viewer; no default key is known |
| Multicam: Video Only | `multicam.target_video` | (none) | unsure | see Multicam: Video and Audio |
| Multicam: Audio Only | `multicam.target_audio` | (none) | unsure | see Multicam: Video and Audio |
| Previous Multicam Angle Page | `multicam.prev_page` | (none) | unsure | no default key is known |
| Next Multicam Angle Page | `multicam.next_page` | (none) | unsure | no default key is known |
| Cut / Switch to Multicam Angle 1 | `multicam.angle_1` | `1` | likely | number keys cut to the angle while the multicam viewer is shown (Resolve's multicam editing); acts on the multicam clip under the timeline playhead |
| Cut / Switch to Multicam Angle 2 | `multicam.angle_2` | `2` | likely |  |
| Cut / Switch to Multicam Angle 3 | `multicam.angle_3` | `3` | likely |  |
| Cut / Switch to Multicam Angle 4 | `multicam.angle_4` | `4` | likely |  |
| Cut / Switch to Multicam Angle 5 | `multicam.angle_5` | `5` | likely |  |
| Cut / Switch to Multicam Angle 6 | `multicam.angle_6` | `6` | likely |  |
| Cut / Switch to Multicam Angle 7 | `multicam.angle_7` | `7` | likely |  |
| Cut / Switch to Multicam Angle 8 | `multicam.angle_8` | `8` | likely |  |
| Cut / Switch to Multicam Angle 9 | `multicam.angle_9` | `9` | likely |  |

## Cut page

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Smart Insert (insert at the edit point nearest to the playhead) | `cut.smart_insert` | (none) | unsure | Cut page edit button; no own key is known. While the Cut page is shown, Insert Clip (F9) runs Smart Insert (Kinoklip's routing). |
| Append (after the last clip) | `cut.append` | (none) | unsure | Cut page edit button; while the Cut page is shown, Append at End (Shift+F12) runs it. |
| Ripple Overwrite (replace the clip under the playhead) | `cut.ripple_overwrite` | (none) | unsure | Cut page edit button; while the Cut page is shown, Ripple Overwrite (Shift+F10) runs it. |
| Close Up (zoomed cutaway on the track above) | `cut.close_up` | (none) | unsure | Cut page edit button; no default key known, none assigned |
| Place on Top (Cut page) | `cut.place_on_top` | (none) | unsure | Cut page edit button; while the Cut page is shown, Place on Top (F12) runs it. |
| Source Overwrite (on the track above, lined up by timecode) | `cut.source_overwrite` | (none) | unsure | Cut page edit button; no default key known, none assigned |
| Fast Review (play faster, longer clips faster) | `cut.fast_review` | (none) | unsure | Cut page viewer button; no default key known, none assigned |
| Cut Viewer: Source Clip | `cut.viewer_source_clip` | (none) | unsure | Cut page viewer mode button; Q switches between the source and the timeline there |
| Cut Viewer: Source Tape (all clips of the bin back to back) | `cut.viewer_source_tape` | (none) | unsure | Cut page viewer mode button; no default key known |
| Cut Viewer: Timeline | `cut.viewer_timeline` | (none) | unsure | Cut page viewer mode button; Q switches between the source and the timeline there |

## Compositing page node editor

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Add Node (searchable Select Node list; adds after the selected node) | `comp.select_node` | `Shift+Space` | sure | acts while the node editor has focus |
| Add Note (text box in the node editor) | `comp.add_note` | (none) | unsure | no default key known, none assigned |
| Cut Nodes | `comp.cut` | `Ctrl+X` | likely | acts while the node editor has focus |
| Copy Nodes | `comp.copy` | `Ctrl+C` | sure | acts while the node editor has focus |
| Paste Nodes | `comp.paste` | `Ctrl+V` | sure | acts while the node editor has focus |
| Duplicate Nodes | `comp.duplicate` | `Ctrl+D` | unsure | acts while the node editor has focus; Resolve's default not confirmed |
| Delete Nodes | `comp.delete` | `Del` / `Backspace` | sure | acts while the node editor has focus |
| Select All Nodes | `comp.select_all` | `Ctrl+A` | likely | acts while the node editor has focus |
| Rename Node | `comp.rename` | `F2` | likely | acts while the node editor has focus |
| Pass Through (disable the node: its main input goes straight through) | `comp.pass_through` | `Ctrl+P` | likely | acts while the node editor has focus |
| Lock Node (parameters cannot be edited) | `comp.lock` | (none) | unsure | no default key known, none assigned |
| Swap Inputs (background and foreground of Merge / Dissolve) | `comp.swap_inputs` | `Ctrl+T` | likely | acts while the node editor has focus |
| View Node in Left Viewer | `comp.view_left` | `1` | sure | acts while the node editor has focus |
| View Node in Right Viewer | `comp.view_right` | `2` | sure | acts while the node editor has focus |
| Fit Nodes to View | `comp.fit` | `Shift+F` | unsure | acts while the node editor has focus; Resolve's default not confirmed |
| Snap Nodes to Grid | `comp.snap_grid` | (none) | unsure | node editor context menu option; no default key known |

## Color page

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Add Serial Node (after the current node) | `color.add_serial` | `Alt+S` | sure | acts on the Color page |
| Add Parallel Node (with a Parallel mixer) | `color.add_parallel` | `Alt+P` | sure | acts on the Color page |
| Add Layer Node (with a Layer mixer) | `color.add_layer` | `Alt+L` | sure | acts on the Color page |
| Add Serial Node Before (the current node) | `color.add_serial_before` | `Shift+S` | likely | acts on the Color page |
| Add Outside Node (keyed with the inverse of the current node's key) | `color.add_outside` | `Alt+O` | sure | acts on the Color page |
| Add Key Mixer (combines the keys of several nodes) | `color.add_key_mixer` | (none) | unsure | Kinoklip's menu command; Resolve's Add Node menu has no key for it |
| Add Splitter / Combiner (red, green and blue graded apart) | `color.add_splitter_combiner` | (none) | unsure | Kinoklip's menu command; Resolve's Add Node menu has no key for it |
| Add Alpha Output (its key becomes the clip's alpha) | `color.add_alpha_output` | (none) | unsure | Kinoklip's menu command; Resolve's Add Node menu has no key for it |
| Create Compound Node (from the selected nodes) | `color.group_nodes` | (none) | unsure | Resolve has the command in the node menu, no key |
| Decompose Compound Node | `color.ungroup_nodes` | (none) | unsure | Resolve has the command in the node menu, no key |
| Open Compound Node (show the nodes inside) | `color.open_compound` | (none) | unsure | Double-click on the node; no key |
| Close Compound Node (back to the level above) | `color.close_compound` | (none) | unsure | Esc or double-click on the background in the node editor; no key |
| Delete Node (the current node) | `color.delete_node` | `Del` / `Backspace` | likely | acts on the Color page; Delete in Resolve's node editor |
| Enable / Disable Current Node | `color.bypass_node` | `Ctrl+D` | sure | acts on the Color page |
| Bypass All Grades (viewer only; the render keeps them) | `color.bypass_all` | `Shift+D` | sure | acts on the Color page |
| Reset Node Grade (the current node's corrections) | `color.reset_node` | `Shift+Home` | unsure | acts on the Color page; Resolve's reset of the selected node as we remember it, not confirmed |
| Reset Clip Grade (back to one empty node 01) | `color.reset_grade` | `Ctrl+Home` | unsure | acts on the Color page; Resolve's reset of grades and nodes as we remember it, not confirmed |
| Add / Remove Keyframe (every value of the current node at the playhead) | `color.keyframe` | (none) | unsure | Resolve keys a node in the Color page's Keyframes panel; no default key known |
| Grade the Timeline (edit the timeline grade instead of the clip's) | `color.timeline_grade` | (none) | unsure | Resolve switches between clip and timeline nodes in the node editor; no default key known |
| Grab Still (the current frame and grade into the gallery) | `color.grab_still` | `Ctrl+Alt+G` | sure | acts on the Color page |
| Apply Grade from Still (the selected gallery still to the clip) | `color.apply_still` | (none) | unsure | middle-click on a still in Resolve; no default key known |
| Append Node Graph from Still (the selected gallery still's nodes after the clip's) | `color.append_still` | (none) | unsure | context menu of a still in Resolve; no default key known |
| Import Still (a picture or grade file into the gallery album) | `color.import_still` | (none) | unsure | context menu of the gallery in Resolve; no default key known |
| Export Still (the selected still as a picture with its grade file) | `color.export_still` | (none) | unsure | context menu of a still in Resolve; no default key known |
| Save Memory A (the current grade) | `color.memory_save_a` | `Alt+1` | unsure | acts on the Color page; Resolve saves memories A to H with a number key; the exact modifier is not confirmed |
| Save Memory B (the current grade) | `color.memory_save_b` | `Alt+2` | unsure | acts on the Color page; Resolve saves memories A to H with a number key; the exact modifier is not confirmed |
| Save Memory C (the current grade) | `color.memory_save_c` | `Alt+3` | unsure | acts on the Color page; Resolve saves memories A to H with a number key; the exact modifier is not confirmed |
| Save Memory D (the current grade) | `color.memory_save_d` | `Alt+4` | unsure | acts on the Color page; Resolve saves memories A to H with a number key; the exact modifier is not confirmed |
| Save Memory E (the current grade) | `color.memory_save_e` | `Alt+5` | unsure | acts on the Color page; Resolve saves memories A to H with a number key; the exact modifier is not confirmed |
| Save Memory F (the current grade) | `color.memory_save_f` | `Alt+6` | unsure | acts on the Color page; Resolve saves memories A to H with a number key; the exact modifier is not confirmed |
| Save Memory G (the current grade) | `color.memory_save_g` | `Alt+7` | unsure | acts on the Color page; Resolve saves memories A to H with a number key; the exact modifier is not confirmed |
| Save Memory H (the current grade) | `color.memory_save_h` | `Alt+8` | unsure | acts on the Color page; Resolve saves memories A to H with a number key; the exact modifier is not confirmed |
| Apply Memory A (to the clip) | `color.memory_apply_a` | `Ctrl+1` | unsure | acts on the Color page; Resolve applies memories A to H with a number key; the exact modifier is not confirmed |
| Apply Memory B (to the clip) | `color.memory_apply_b` | `Ctrl+2` | unsure | acts on the Color page; Resolve applies memories A to H with a number key; the exact modifier is not confirmed |
| Apply Memory C (to the clip) | `color.memory_apply_c` | `Ctrl+3` | unsure | acts on the Color page; Resolve applies memories A to H with a number key; the exact modifier is not confirmed |
| Apply Memory D (to the clip) | `color.memory_apply_d` | `Ctrl+4` | unsure | acts on the Color page; Resolve applies memories A to H with a number key; the exact modifier is not confirmed |
| Apply Memory E (to the clip) | `color.memory_apply_e` | `Ctrl+5` | unsure | acts on the Color page; Resolve applies memories A to H with a number key; the exact modifier is not confirmed |
| Apply Memory F (to the clip) | `color.memory_apply_f` | `Ctrl+6` | unsure | acts on the Color page; Resolve applies memories A to H with a number key; the exact modifier is not confirmed |
| Apply Memory G (to the clip) | `color.memory_apply_g` | `Ctrl+7` | unsure | acts on the Color page; Resolve applies memories A to H with a number key; the exact modifier is not confirmed |
| Apply Memory H (to the clip) | `color.memory_apply_h` | `Ctrl+8` | unsure | acts on the Color page; Resolve applies memories A to H with a number key; the exact modifier is not confirmed |
| Copy Grade (of the current clip) | `color.copy_grade` | `Ctrl+C` | likely | acts on the Color page; the Edit page's Copy rests while the Color page is shown |
| Paste Grade (to the selected clips of the clips strip) | `color.paste_grade` | `Ctrl+V` | likely | acts on the Color page; middle-click on a thumbnail copies that clip's grade to the selected clips |
| Highlight (show the current node's key in the viewer) | `color.highlight` | `Shift+H` | likely | acts on the Color page |
| Wipe with Still (split the viewer with the selected gallery still) | `color.wipe` | `Ctrl+W` | likely | acts on the Color page; Ctrl+W toggles the viewer wipe in Resolve's Color page |
| Split Screen (turn the viewer's split screen on or off, in the mode last used) | `color.split_screen` | `Ctrl+Alt+W` | likely | acts on the Color page; View > Split Screen in Resolve |
| Split Screen: Selected Clips (the clips selected in the clips strip, graded, side by side) | `color.split_selected` | (none) | unsure | acts on the Color page; Resolve picks the mode from the viewer's split screen menu; no default key known |
| Split Screen: Timeline (the clip under the playhead and its neighbours in vertical strips) | `color.split_timeline` | (none) | unsure | acts on the Color page; Resolve picks the mode from the viewer's split screen menu; no default key known |
| Lightbox (a grid of the graded thumbnails of every clip on the timeline) | `color.lightbox` | `Ctrl+Alt+L` | likely | acts on the Color page; View > Lightbox in Resolve |
| Output Blanking: Off | `timeline.blanking_off` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |
| Output Blanking: 1.33 | `timeline.blanking_1_33` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |
| Output Blanking: 1.66 | `timeline.blanking_1_66` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |
| Output Blanking: 1.78 | `timeline.blanking_1_78` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |
| Output Blanking: 1.85 | `timeline.blanking_1_85` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |
| Output Blanking: 2.00 | `timeline.blanking_2_00` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |
| Output Blanking: 2.35 | `timeline.blanking_2_35` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |
| Output Blanking: 2.39 | `timeline.blanking_2_39` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |
| Output Blanking: 2.40 | `timeline.blanking_2_40` | (none) | unsure | Timeline > Output Blanking in Resolve; no default key known |

## Audio page

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Add Bus (stereo; mono from the bus strip's menu) | `audio.add_bus` | (none) | unsure | Audio page mixer command; no default key known, none assigned |
| Add VCA Group (one fader for several tracks) | `audio.add_vca` | (none) | unsure | Audio page mixer command; no default key known |
| Reset Loudness Meter (integrated loudness, true peak max) | `audio.reset_loudness` | (none) | unsure | loudness meter reset button; no default key known, none assigned |
| Float Viewer (Audio page) | `audio.float_viewer` | (none) | unsure | the Audio page viewer as a small floating window; no default key known, none assigned |

## Help

| Command | Action id | Key | Confidence | Note |
|---|---|---|---|---|
| Help for This (opens the user guide's article for the effect, panel or page you are on) | `help.guide_context` | `F1` | unsure | Kinoklip's in-app help; F1 is the usual help key and is free in Resolve's Windows defaults as we know them |
| Guide (search the user guide's articles) | `help.guide` | (none) | unsure | Kinoklip's in-app help; no default key |
| Getting Started (the guide's first article) | `help.getting_started` | (none) | unsure | Kinoklip's in-app help; no default key |
| Welcome (opens the first-start window that sets the choices Kinoklip offers beyond Resolve) | `help.welcome` | (none) | unsure | Kinoklip's own; Resolve has no such command; no default key |
| Check for Updates (opt-in; nothing is sent before you open it) | `help.checkupdates` | (none) | unsure | Kinoklip's own; Resolve has no such command; no default key |
| Report a Bug or Inconsistency (opens GitHub's report form, system info only if you choose) | `help.report_bug` | (none) | unsure | Kinoklip's own; Resolve has no such command; no default key |
| Export Log File (saves the session's messages, decoders and playback statistics as a text file for a bug report) | `help.export_log` | (none) | unsure | Kinoklip's own; Resolve has no such command; no default key |
| Join the Community on Discord (opens the invite in the browser) | `help.community` | (none) | unsure | Kinoklip's own; Resolve has no such command; no default key |
| Command Palette (search every command and run it) | `help.command_palette` | `Ctrl+Shift+P` | unsure | Kinoklip's own; Resolve has no such command |
| Support Kinoklip on Ko-fi (opens the Ko-fi page in the browser) | `help.support` | (none) | unsure | Kinoklip's own; Resolve has no such command; no default key |
| About | `help.about` | (none) | sure |  |
| About Qt | `help.about_qt` | (none) | sure |  |
