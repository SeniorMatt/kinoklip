467 menu entries in 13 menus; 71 panels

# Menu and panel reference

Written by Kinoklip itself (`kinoklip --menu-reference <file>`) from the tables its menus are built from and from the description every panel carries, so it cannot go stale: the test `check_menu_reference` fails when this file differs from what the program writes. Do not edit it by hand; run `scripts/menu-reference.sh` after adding or renaming a menu entry or a panel.

Shortcuts are the defaults of the Resolve keymap (Windows); another keyboard profile or your own changes (Keyboard Customization) do not show here. Entries are listed in menu bar order; a submenu entry is written as `Submenu > Entry`. "(toggle)" entries switch on and off, "(choice)" entries are one of a group. Menus that list files (Open Recent, guide presets) are one row. Commands without a menu entry are in the last menu table. The context menus of the timeline, the media pool and other panels offer the same commands as these menus and are not listed again. The Resolve layout is listed first; the Streamlined layout follows the panels.

## Kinoklip

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| About Kinoklip |  | Shows the version of Kinoklip, its licence and the libraries it uses. |
| About Qt |  | Shows which version of the Qt toolkit this build uses. |
| Keyboard Customization… | Ctrl+Alt+K | Opens the keyboard settings: pick a keyboard profile, change or clear the key of any command. |
| Preferences… | Ctrl+, | Opens the Preferences window (user settings such as editing, playback, interface and local control). |
| Quit Kinoklip | Ctrl+Q | Closes Kinoklip, asking first whether to save unsaved changes. |

## File

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Project Manager… | Shift+1 | Opens the Project Manager, where projects are created, opened, renamed and deleted. |
| New Project |  | Starts a new, empty project after asking about unsaved changes in the open one. |
| New Timeline… | Ctrl+N | Creates a new timeline in the project, asking for its name and settings. |
| New Reframed Timeline… |  | Makes a copy of the current timeline in another shape, such as vertical, with every video clip reframed. |
| New Bin | Ctrl+Shift+N | Adds a new bin (folder) to the media pool. |
| New Smart Bin… |  | Adds a smart bin: a bin that fills itself with the clips matching rules you set. |
| Open Project… | Ctrl+O | Opens a project file from disk. |
| Open Recent |  | Lists the projects opened lately, newest first; choosing one opens it. |
| Save Project | Ctrl+S | Saves the open project; asks for a file name if it has none yet. |
| Save Project As… | Ctrl+Shift+S | Saves the open project under another name or as another kind (linked or single file). |
| Pack Project… |  | Packs a linked project and all the media it uses into one single-file project. |
| Unpack Project… |  | Writes the media of a single-file project to a folder and continues with a linked project. |
| Compact Project… |  | Rewrites a single-file project without unused media and old versions, to make it smaller. |
| Verify Project File |  | Checks every byte of a single-file project and offers to repair a damaged one. |
| Media Management… |  | Copies, moves or transcodes the media of the project, of timelines or of selected clips into a folder, all of it or only what is used. |
| Export Project Archive… |  | Copies the project and every media file it uses into one archive folder (.dra): all media or only what the timelines use, trimmed with handles if you wish, with the proxy media, optimized media and render cache if you ask for them. |
| Restore Project Archive… |  | Copies a project archive folder (.dra) to a new folder and opens the project in it. |
| Merge Project Changes… |  | Brings the changes another person made to a copy of this project into it; where both changed the same thing, you choose. |
| Import > Media… | Ctrl+I | Adds media files to the media pool. |
| Import > Media Folder… |  | Adds a whole folder of media to the media pool, keeping its sub-folders as bins. |
| Import > Timeline… |  | Reads a timeline from an OpenTimelineIO file into the project as a new timeline. |
| Import > Subtitle… |  | Adds a SubRip (.srt) or WebVTT (.vtt) subtitle file to the media pool. |
| Import > Metadata To Media Pool… |  | Reads a CSV file and sets the description, comments, keywords, scene, shot, take, camera, angle, good take, rating, clip color and flags of the media pool clips with the same file name. |
| Export > Quick Export… |  | Renders the timeline with a preset to a file name and folder you choose, without opening the Deliver page. |
| Export > Timeline as EDL… |  | Writes the timeline as an edit decision list (EDL) file. |
| Export > Timeline as OpenTimelineIO (.otio)… |  | Writes the timeline as an OpenTimelineIO file for other editors. |
| Export > Timeline Markers to EDL… |  | Writes the timeline markers to an EDL file. |
| Export > Timeline Markers to CSV… |  | Writes the timeline markers to a CSV file that opens in a spreadsheet. |
| Export > Metadata From Media Pool… |  | Writes the metadata of every media pool clip to a CSV file that opens in a spreadsheet. |
| Export > Copy Credits |  | Copies the author and licence of everything from online used in the current timeline, ready to paste into a description. |
| Proxy and Optimized Media > Generate Optimized Media |  | Creates optimized media (a file that is easier to play) for the selected clips. |
| Proxy and Optimized Media > Generate Proxy Media |  | Creates proxy media (small, fast copies) for the selected clips. |
| Proxy and Optimized Media > Stop Generating |  | Stops making proxy and optimized media. |
| Proxy and Optimized Media > Link Proxy Media… |  | Links an existing file as the proxy of the selected clip. |
| Proxy and Optimized Media > Unlink Proxy Media |  | Removes the link to the proxy of the selected clips; the file stays. |
| Proxy and Optimized Media > Delete Proxy Media… |  | Deletes the proxy files of the selected clips after asking. |
| Proxy and Optimized Media > Delete Optimized Media… |  | Deletes the optimized media files of the selected clips after asking. |
| Media Pool > Transcribe |  | Writes down what is said in the selected clips, one after another, for the Transcript panel. |
| Media Pool > Separate Stems (AI)… |  | Makes vocals, drums, bass and the rest of the selected clips as new sound files in the media pool, with an optional local AI model. |
| Media Pool > New Timeline from Script… |  | Builds a timeline in the order of a written script from the transcribed clips: the best take of every line, other takes above it. |
| Media Pool > Select Clips in Timeline |  | Selects the timeline clips that come from the selected media pool clips. |
| Media Pool > Save a Copy to Computer… |  | Saves the original file of media stored in the project file to your computer; the project stays as it is. |
| Media Pool > Remove Unused Clips… |  | Removes the media pool clips that no timeline uses, after asking. |
| Project Settings… | Shift+9 | Opens the project settings: timeline resolution, frame rate, colour and other project-wide choices. |

## Edit

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Undo | Ctrl+Z | Takes back the last edit; the entry names the edit. |
| Redo | Ctrl+Shift+Z | Does again the edit that was just taken back. |
| History > Open History Window… |  | Opens a floating list of all undo steps; clicking one goes back or forward to it at once. |
| Cut | Ctrl+X | Removes the selection and keeps it on the clipboard. |
| Copy | Ctrl+C | Copies the selection to the clipboard. |
| Paste | Ctrl+V | Puts the clipboard clips at the playhead, replacing what is there. With the Media Pool focused it imports the files or picture on the clipboard into the current bin. |
| Paste Insert | Ctrl+Shift+V | Puts the clipboard clips at the playhead, pushing later clips along. |
| Paste Attributes… | Alt+V | Opens a dialog to copy chosen attributes (transform, effects, volume, pan, speed) from the clipboard clip to the selected clips. |
| Ripple Cut | Ctrl+Shift+X | Cuts the selection to the clipboard and closes the gap it leaves. |
| Delete Selected | Backspace | Deletes the selected clips and leaves a gap. |
| Ripple Delete | Del, Shift+Backspace | Deletes the selection and closes the gap it leaves. |
| Delete Gaps |  | Removes the gaps common to the auto-select tracks, keeping them in sync. |
| Ripple Delete Silence… |  | Finds the silent parts of the selected audio clips and cuts them out, together with the clips linked to them. Sets the threshold, the shortest silence, the padding kept around speech and the fades at the cuts; one undo step. |
| Select All | Ctrl+A | Selects every clip of the timeline. |
| Deselect All | Ctrl+Shift+A | Clears the selection. |
| Select Clips Forward | Y | Selects every clip from the playhead to the end on the auto-select tracks. |
| Select Clips Backward | Ctrl+Y | Selects every clip from the start to the playhead on the auto-select tracks. |
| Select Clips Forward on All Tracks | Alt+Y | Selects every clip from the playhead to the end on all unlocked tracks. |
| Select Clips Backward on All Tracks | Ctrl+Alt+Y | Selects every clip from the start to the playhead on all unlocked tracks. |
| Insert Clip | F9 | Puts the source clip into the timeline at the playhead, pushing later clips along. |
| Overwrite Clip | F10 | Puts the source clip into the timeline at the playhead, replacing what is there. |
| Ripple Overwrite | Shift+F10 | Replaces the in-to-out range of the timeline with the source and shifts later clips by the difference in length. |
| Place on Top | F12 | Puts the source clip on the first free track above the destination track at the playhead. |
| Replace Clip | F11 | Replaces the clip under the playhead with the source clip, keeping its position and length. |
| Fit to Fill | Shift+F11 | Changes the speed of the source range so it fills exactly the timeline in-to-out range. |
| Append at End | Shift+F12 | Adds the source clip after the last clip of the timeline. |
| Cut Page > Smart Insert |  | Cut page: inserts the source at the edit point nearest the playhead, so no clip is split. |
| Cut Page > Append |  | Cut page: adds the source after the last clip. |
| Cut Page > Ripple Overwrite |  | Cut page: replaces the range around the playhead with the source and shifts later clips. |
| Cut Page > Close Up |  | Cut page: puts the source on top at the playhead, zoomed in on the centre. |
| Cut Page > Place on Top |  | Cut page: puts the source on the track above at the playhead. |
| Cut Page > Source Overwrite |  | Cut page: puts the source on the track above so its timecode matches the clip under the playhead. |
| Cut Page > Fast Review (toggle) |  | Cut page: plays the timeline faster, each shot at a speed that depends on its length. |
| Cut Page > Viewer: Source Clip (choice) |  | Cut page: shows one source clip in the viewer. |
| Cut Page > Viewer: Source Tape (choice) |  | Cut page: shows all source clips as one continuous tape in the viewer. |
| Cut Page > Viewer: Timeline (choice) |  | Cut page: shows the timeline in the viewer. |
| Compositing Page > Add Node… | Shift+Space | Compositing page: opens the node chooser to add a node. |
| Compositing Page > Add Note |  | Compositing page: adds a note to the node graph. |
| Compositing Page > Cut Nodes | Ctrl+X | Compositing page: cuts the selected nodes to the clipboard. |
| Compositing Page > Copy Nodes | Ctrl+C | Compositing page: copies the selected nodes. |
| Compositing Page > Paste Nodes | Ctrl+V | Compositing page: pastes the copied nodes. |
| Compositing Page > Duplicate Nodes | Ctrl+D | Compositing page: duplicates the selected nodes. |
| Compositing Page > Delete Nodes | Del, Backspace | Compositing page: deletes the selected nodes. |
| Compositing Page > Select All Nodes | Ctrl+A | Compositing page: selects all nodes. |
| Compositing Page > Rename Node | F2 | Compositing page: renames the selected node. |
| Compositing Page > Pass Through (toggle) | Ctrl+P | Compositing page: makes the selected node pass its input through unchanged. |
| Compositing Page > Lock Node (toggle) |  | Compositing page: locks the selected node so its settings cannot be changed. |
| Compositing Page > Swap Inputs | Ctrl+T | Compositing page: swaps the two main inputs of the current node. |
| Compositing Page > View in Left Viewer | 1 | Compositing page: shows the selected node in the left viewer. |
| Compositing Page > View in Right Viewer | 2 | Compositing page: shows the selected node in the right viewer. |
| Compositing Page > Fit Nodes to View | Shift+F | Compositing page: fits all nodes into the node editor. |
| Compositing Page > Snap Nodes to Grid (toggle) |  | Compositing page: makes dragged nodes snap to a grid. |
| Color Page > Add Serial Node | Alt+S | Color page: adds a serial node after the current node. |
| Color Page > Add Parallel Node | Alt+P | Color page: adds a parallel node next to the current node. |
| Color Page > Add Layer Node | Alt+L | Color page: adds a layer node above the current node. |
| Color Page > Add Serial Node Before | Shift+S | Color page: adds a serial node before the current node. |
| Color Page > Add Outside Node | Alt+O | Color page: adds an Outside node after the current node, keyed with the inverse of the current node's key. |
| Color Page > Add Key Mixer |  | Color page: adds a Key Mixer that combines the keys of several nodes into one key. |
| Color Page > Add Splitter / Combiner |  | Color page: adds a Splitter and a Combiner after the current node, to grade the red, green and blue channels apart. |
| Color Page > Add Alpha Output |  | Color page: adds the Alpha Output, whose key becomes the alpha of the clip. |
| Color Page > Create Compound Node |  | Color page: groups the selected nodes into one Compound node. |
| Color Page > Decompose Compound Node |  | Color page: dissolves the current Compound node into its nodes. |
| Color Page > Open Compound Node |  | Color page: shows the nodes inside the current Compound node. |
| Color Page > Close Compound Node |  | Color page: leaves the open Compound node and shows the level above. |
| Color Page > Delete Node | Del, Backspace | Color page: deletes the current node. |
| Color Page > Enable / Disable Current Node | Ctrl+D | Color page: switches the grade of the current node off or on. |
| Color Page > Bypass All Grades (toggle) | Shift+D | Color page: switches all grades of the clip off or on, to compare with the original. |
| Color Page > Reset Node Grade | Shift+Home | Color page: resets the grade of the current node. |
| Color Page > Reset Clip Grade | Ctrl+Home | Color page: resets the whole grade of the clip. |
| Color Page > Grade the Timeline (toggle) |  | Color page: grades the whole timeline instead of the clip. |
| Color Page > Add / Remove Keyframe |  | Color page: adds or removes a keyframe at the playhead for the current node. |
| Color Page > Grab Still | Ctrl+Alt+G | Color page: saves the viewer picture with its grade as a still in the gallery. |
| Color Page > Apply Grade from Still |  | Color page: gives the current clip the grade of the selected gallery still. |
| Color Page > Append Node Graph from Still |  | Color page: adds the node graph of the selected gallery still after the nodes of the clip (the selected clips). |
| Color Page > Import Still… |  | Color page: adds a picture or a Kinoklip grade file to the gallery album being shown. |
| Color Page > Export Still… |  | Color page: saves the selected gallery still as a picture (PNG, TIFF, JPEG or DPX) with its grade file beside it. |
| Color Page > Save Memory A | Alt+1 | Color page: saves the current grade into gallery memory A. |
| Color Page > Save Memory B | Alt+2 | Color page: saves the current grade into gallery memory B. |
| Color Page > Save Memory C | Alt+3 | Color page: saves the current grade into gallery memory C. |
| Color Page > Save Memory D | Alt+4 | Color page: saves the current grade into gallery memory D. |
| Color Page > Save Memory E | Alt+5 | Color page: saves the current grade into gallery memory E. |
| Color Page > Save Memory F | Alt+6 | Color page: saves the current grade into gallery memory F. |
| Color Page > Save Memory G | Alt+7 | Color page: saves the current grade into gallery memory G. |
| Color Page > Save Memory H | Alt+8 | Color page: saves the current grade into gallery memory H. |
| Color Page > Apply Memory A | Ctrl+1 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory A. |
| Color Page > Apply Memory B | Ctrl+2 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory B. |
| Color Page > Apply Memory C | Ctrl+3 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory C. |
| Color Page > Apply Memory D | Ctrl+4 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory D. |
| Color Page > Apply Memory E | Ctrl+5 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory E. |
| Color Page > Apply Memory F | Ctrl+6 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory F. |
| Color Page > Apply Memory G | Ctrl+7 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory G. |
| Color Page > Apply Memory H | Ctrl+8 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory H. |
| Color Page > Wipe with Still (toggle) | Ctrl+W | Color page: splits the viewer to compare with the selected gallery still. |
| Color Page > Highlight (toggle) | Shift+H | Color page: shows in the viewer what the current node's key selects. |
| Color Page > Split Screen (toggle) | Ctrl+Alt+W | Color page: turns the viewer's split screen on or off, in the mode last used. |
| Color Page > Split Screen: Selected Clips (toggle) |  | Color page: shows the graded frames of the clips selected in the clips strip side by side in the viewer. |
| Color Page > Split Screen: Timeline (toggle) |  | Color page: shows the clip under the playhead and its neighbours on the timeline in vertical strips, to match shots. |
| Color Page > Lightbox (toggle) | Ctrl+Alt+L | Color page: replaces the viewer with a grid of the graded thumbnails of every clip on the timeline; click one to go to it. |
| Color Page > Copy Grade | Ctrl+C | Color page: copies the grade of the current clip. |
| Color Page > Paste Grade | Ctrl+V | Color page: pastes the copied grade onto the current clip. |

## Trim

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Selection Mode (choice) | A | Selection tool: click and drag clips to select and move them. |
| Trim Edit Mode (choice) | T | Trim tool: drag clip edges to trim, roll or ripple, and slip or slide clips. |
| Blade Edit Mode (choice) | B | Blade tool: click a clip to cut it in two at that point. |
| Dynamic Trim Mode (toggle) | W | Dynamic trim: with an edit point selected, playback moves the edit point along with the playhead. |
| Nudge One Frame Left | , | Moves the selected clips or edit point one frame to the left. |
| Nudge One Frame Right | . | Moves the selected clips or edit point one frame to the right. |
| Nudge Several Frames Left | Shift+, | Moves the selected clips or edit point several frames to the left (the number is set in Preferences). |
| Nudge Several Frames Right | Shift+. | Moves the selected clips or edit point several frames to the right (the number is set in Preferences). |
| Slip Clip Left One Frame | Alt+, | Slips the selected clips one frame to the left: the clip stays in place and shows material from one frame later. |
| Slip Clip Right One Frame | Alt+. | Slips the selected clips one frame to the right: the clip stays in place and shows material from one frame earlier. |
| Slide Clip Left One Frame | Ctrl+Alt+, | Slides the selected clips one frame to the left between their neighbours, which are trimmed to follow. |
| Slide Clip Right One Frame | Ctrl+Alt+. | Slides the selected clips one frame to the right between their neighbours, which are trimmed to follow. |
| Trim Start to Playhead | Shift+[ | Trims the start of the clip under the playhead to the playhead, leaving a gap. |
| Trim End to Playhead | Shift+] | Trims the end of the clip under the playhead to the playhead, leaving a gap. |
| Ripple Trim Start to Playhead | Ctrl+Shift+[ | Trims the start of the clip to the playhead and closes the gap. |
| Ripple Trim End to Playhead | Ctrl+Shift+] | Trims the end of the clip to the playhead and closes the gap. |
| Extend Edit to Playhead | E | Moves the selected edit point to the playhead. |
| Cycle Edit Point Side | U | Cycles the selected edit point between the outgoing side, both sides (roll) and the incoming side. |
| Select Nearest Edit Point | V | Selects the edit point nearest to the playhead; at a cut both sides are selected. |
| Select Nearest Clip or Gap | Shift+V | Selects the clip under the playhead, or the gap if there is no clip. |
| Swap Clip with Previous | Ctrl+Shift+, | Swaps the selected clip with the clip before it. |
| Swap Clip with Next | Ctrl+Shift+. | Swaps the selected clip with the clip after it. |
| Move Clips Up a Track | Alt+Up | Moves the selected clips one track up, replacing what is there. |
| Move Clips Down a Track | Alt+Down | Moves the selected clips one track down, replacing what is there. |
| Trim Editor… |  | Opens the Trim Editor: the frames on both sides of the selected edit point side by side, with buttons that trim the outgoing side, the roll or the incoming side. |

## Timeline

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Detect Scene Cuts… |  | Splits the selected clips (or the clips on the Auto Select tracks) into their shots, where the picture jumps. |
| Split Clip at Playhead | Ctrl+\ | Cuts the clip under the playhead in two (all auto-select tracks when nothing is selected). |
| Join Clips | Alt+\ | Joins the selected edit point or touching clips that continue each other back into one clip. |
| Add Default Transition | Ctrl+T | Adds the project's standard transition (Project Settings; Set as Standard Transition in the Effects library) at the selected edit point or the clip edge nearest the playhead. |
| Snapping (toggle) | N | Makes clips and the playhead snap to edit points, markers and the playhead while dragging. |
| Linked Selection (toggle) | Ctrl+Shift+L | Makes clips that are linked (such as picture and sound) be selected and moved together. |
| Audio Scrubbing (toggle) | Shift+S | Play a short piece of the sound while the playhead is dragged or stepped |
| Zoom In | Ctrl+= | Zooms the timeline in. |
| Zoom Out | Ctrl+- | Zooms the timeline out. |
| Zoom to Fit | Shift+Z | Zooms the timeline so all of it is visible. |
| Add Video Track |  | Adds a video track to the timeline. |
| Add Audio Track |  | Adds an audio track to the timeline. |
| Add Subtitle Track |  | Adds a subtitle track to the timeline. |
| Add Subtitle |  | Adds a 3-second caption at the playhead on the subtitle track. |
| Create Subtitles from Audio… |  | Listens to the timeline's audio on this computer and writes the speech as a new subtitle track, with the time of every word. |
| Delete Empty Tracks |  | Removes every track that has no clips (keeping one video and one audio track and locked tracks). |
| Lock All Tracks |  | Locks every track of the timeline so nothing on it can be changed. |
| Unlock All Tracks |  | Unlocks every track of the timeline. |
| Bounce Mix to Track |  | Renders the whole audio mix, as it is heard and exported, into a new audio track as one clip. |
| Bounce Selected Tracks |  | Renders each audio track with a selected clip (or with its track selector on), with its effects and fader, into a new audio track of its own. |
| Duplicate Timeline |  | Makes a copy of the current timeline in the project. |
| Delete Timeline |  | Deletes the current timeline from the project. |
| Timeline Settings… |  | Opens the settings of the current timeline. |
| Output Blanking Off (toggle) |  | Removes the Output Blanking bars of the current timeline. |
| Output Blanking 1.33 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 1.33:1 aspect ratio. |
| Output Blanking 1.66 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 1.66:1 aspect ratio. |
| Output Blanking 1.78 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 1.78:1 aspect ratio. |
| Output Blanking 1.85 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 1.85:1 aspect ratio. |
| Output Blanking 2.00 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 2.00:1 aspect ratio. |
| Output Blanking 2.35 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 2.35:1 aspect ratio. |
| Output Blanking 2.39 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 2.39:1 aspect ratio. |
| Output Blanking 2.40 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 2.40:1 aspect ratio. |
| Next Timeline Tab | Ctrl+Tab | Shows the next open timeline. |
| Previous Timeline Tab | Ctrl+Shift+Tab | Shows the previous open timeline. |
| Close Timeline Tab |  | Closes the tab of the current timeline (the timeline stays in the project). |
| Track Destination and Auto Select > Video Destination V1 | Alt+1 | Makes video track V1 the destination of source edits. |
| Track Destination and Auto Select > Video Destination V2 | Alt+2 | Makes video track V2 the destination of source edits. |
| Track Destination and Auto Select > Video Destination V3 | Alt+3 | Makes video track V3 the destination of source edits. |
| Track Destination and Auto Select > Video Destination V4 | Alt+4 | Makes video track V4 the destination of source edits. |
| Track Destination and Auto Select > Video Destination V5 | Alt+5 | Makes video track V5 the destination of source edits. |
| Track Destination and Auto Select > Video Destination V6 | Alt+6 | Makes video track V6 the destination of source edits. |
| Track Destination and Auto Select > Video Destination V7 | Alt+7 | Makes video track V7 the destination of source edits. |
| Track Destination and Auto Select > Video Destination V8 | Alt+8 | Makes video track V8 the destination of source edits. |
| Track Destination and Auto Select > Audio Destination A1 | Ctrl+Alt+1 | Makes audio track A1 the destination of source edits. |
| Track Destination and Auto Select > Audio Destination A2 | Ctrl+Alt+2 | Makes audio track A2 the destination of source edits. |
| Track Destination and Auto Select > Audio Destination A3 | Ctrl+Alt+3 | Makes audio track A3 the destination of source edits. |
| Track Destination and Auto Select > Audio Destination A4 | Ctrl+Alt+4 | Makes audio track A4 the destination of source edits. |
| Track Destination and Auto Select > Audio Destination A5 | Ctrl+Alt+5 | Makes audio track A5 the destination of source edits. |
| Track Destination and Auto Select > Audio Destination A6 | Ctrl+Alt+6 | Makes audio track A6 the destination of source edits. |
| Track Destination and Auto Select > Audio Destination A7 | Ctrl+Alt+7 | Makes audio track A7 the destination of source edits. |
| Track Destination and Auto Select > Audio Destination A8 | Ctrl+Alt+8 | Makes audio track A8 the destination of source edits. |
| Track Destination and Auto Select > Toggle Auto Select V1 | Ctrl+1 | Switches auto select on or off for video track V1. |
| Track Destination and Auto Select > Toggle Auto Select V2 | Ctrl+2 | Switches auto select on or off for video track V2. |
| Track Destination and Auto Select > Toggle Auto Select V3 | Ctrl+3 | Switches auto select on or off for video track V3. |
| Track Destination and Auto Select > Toggle Auto Select V4 | Ctrl+4 | Switches auto select on or off for video track V4. |
| Track Destination and Auto Select > Toggle Auto Select V5 | Ctrl+5 | Switches auto select on or off for video track V5. |
| Track Destination and Auto Select > Toggle Auto Select V6 | Ctrl+6 | Switches auto select on or off for video track V6. |
| Track Destination and Auto Select > Toggle Auto Select V7 | Ctrl+7 | Switches auto select on or off for video track V7. |
| Track Destination and Auto Select > Toggle Auto Select V8 | Ctrl+8 | Switches auto select on or off for video track V8. |
| Track Destination and Auto Select > Toggle Auto Select A1 | Ctrl+Shift+1 | Switches auto select on or off for audio track A1. |
| Track Destination and Auto Select > Toggle Auto Select A2 | Ctrl+Shift+2 | Switches auto select on or off for audio track A2. |
| Track Destination and Auto Select > Toggle Auto Select A3 | Ctrl+Shift+3 | Switches auto select on or off for audio track A3. |
| Track Destination and Auto Select > Toggle Auto Select A4 | Ctrl+Shift+4 | Switches auto select on or off for audio track A4. |
| Track Destination and Auto Select > Toggle Auto Select A5 | Ctrl+Shift+5 | Switches auto select on or off for audio track A5. |
| Track Destination and Auto Select > Toggle Auto Select A6 | Ctrl+Shift+6 | Switches auto select on or off for audio track A6. |
| Track Destination and Auto Select > Toggle Auto Select A7 | Ctrl+Shift+7 | Switches auto select on or off for audio track A7. |
| Track Destination and Auto Select > Toggle Auto Select A8 | Ctrl+Shift+8 | Switches auto select on or off for audio track A8. |

## Clip

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Enable / Disable Clip | D | Switches the selected clips off or on without deleting them. |
| Flag Clip |  | Adds or removes a coloured flag on the selected clips (the colour is chosen in the timeline tool bar). |
| Match Frame | F | Loads the source of the clip under the playhead into the source viewer at the same frame. |
| Find in Media Pool | Alt+F | Selects the media pool item that the selected clip comes from. |
| Change Clip Duration… | Ctrl+D | Opens a box to set the length of the selected clips. |
| Change Clip Speed… | R | Opens a box to set the speed of the selected clips. |
| Retime > Retime Controls | Ctrl+R | Shows the retime controls on the selected clips for changing speed along the clip. |
| Retime > Elastic Wave |  | Shows warp points on the selected sound clips: drag them to stretch or squeeze the sound without changing its pitch. |
| Retime > Increase Clip Speed by 10% |  | Makes the selected clips 10 percentage points faster. |
| Retime > Decrease Clip Speed by 10% |  | Makes the selected clips 10 percentage points slower. |
| Retime > Freeze Frame | Shift+R | Makes the selected clips hold the frame under the playhead as a still. |
| Retime > Reset Clip Speed |  | Sets the selected clips back to normal speed (100 %, forward), removing speed changes, ramps and freezes. |
| Retime > Retime Curve | Ctrl+Shift+R | Opens the retime curve of the selected clip, to change its speed over time. |
| New Compound Clip… |  | Combines the selected clips into one compound clip with its own timeline inside. |
| New Fusion Clip… |  | Combines the selected clips into one Fusion clip and opens its graph on the Compositing page. |
| New Fusion Composition |  | Adds an empty Fusion composition to the media pool, ready to build on the Compositing page. |
| New Fusion Clip Using Selected Media |  | Makes a Fusion clip from the selected media pool clips, one layer per clip. |
| Open in Timeline |  | Opens the timeline inside a compound or nested clip. |
| Decompose in Place |  | Replaces a compound clip by the clips it contains, in the same place. |
| Clip Attributes… |  | Opens the attributes of the selected clip (such as Super Scale, start timecode and audio levels). |
| Smart Reframe… |  | Zooms the selected video clips to fill the frame and keys their position so the picture follows the subject. |
| Open in Compositing Page |  | Opens the selected clip on the Compositing page. |
| Reset Composition |  | Removes the Compositing page node graph from the selected clips. |
| Normalize Audio Levels… |  | Opens a box to change the sound level of the selected clips to a target level. |
| Remix Music |  | Finds the bars of the selected music clip so its end can be dragged to a new length. |
| Separate Stems (AI)… |  | Splits the sound of the selected clips into vocals, drums, bass and the rest on four new audio tracks, with an optional local AI model. |
| Render Cache Clip Output (toggle) |  | Marks the selected clips to be rendered into the cache when the render cache is set to User. |
| New Multicam Clip Using Selected Clips… |  | Makes a multicam clip from the selected media pool clips, one angle per clip. |
| Sync and Place on Timeline > Based on Waveform |  | Lines up the selected clips by matching their sound and places them on the timeline. |
| Sync and Place on Timeline > Based on Timecode |  | Lines up the selected clips by their timecode and places them on the timeline. |
| Sync and Place on Timeline > Based on In Points |  | Lines up the selected clips by their in points and places them on the timeline. |
| Auto Align Clips > Based on Waveform |  | Moves the selected clips so their sound matches the reference clip (the one on the lowest video track); the reference stays where it is. |
| Auto Align Clips > Based on Timecode |  | Moves the selected clips so their start timecodes match the reference clip (the one on the lowest video track). |
| Multicam > Flatten Multicam Clip |  | Replaces the multicam clip by the clips of the angles it currently shows. |
| Multicam > Cut Mode (angle clicks cut at the playhead) (choice) |  | Cut mode: clicking an angle cuts the multicam clip at the playhead and uses that angle after it. |
| Multicam > Switch Mode (angle clicks change the current segment) (choice) |  | Switch mode: clicking an angle changes the angle of the current segment. |
| Multicam > Video and Audio (choice) |  | Angle changes apply to both video and audio. |
| Multicam > Video Only (choice) |  | Angle changes apply to the video only. |
| Multicam > Audio Only (choice) |  | Angle changes apply to the audio only. |
| Multicam > Previous Angle Page |  | Shows the previous page of angles in the multicam viewer. |
| Multicam > Next Angle Page |  | Shows the next page of angles in the multicam viewer. |
| Multicam > Cut / Switch to Angle 1 | 1 | Cuts or switches the multicam clip under the playhead to angle 1 (see Cut Mode and Switch Mode). |
| Multicam > Cut / Switch to Angle 2 | 2 | Cuts or switches the multicam clip under the playhead to angle 2 (see Cut Mode and Switch Mode). |
| Multicam > Cut / Switch to Angle 3 | 3 | Cuts or switches the multicam clip under the playhead to angle 3 (see Cut Mode and Switch Mode). |
| Multicam > Cut / Switch to Angle 4 | 4 | Cuts or switches the multicam clip under the playhead to angle 4 (see Cut Mode and Switch Mode). |
| Multicam > Cut / Switch to Angle 5 | 5 | Cuts or switches the multicam clip under the playhead to angle 5 (see Cut Mode and Switch Mode). |
| Multicam > Cut / Switch to Angle 6 | 6 | Cuts or switches the multicam clip under the playhead to angle 6 (see Cut Mode and Switch Mode). |
| Multicam > Cut / Switch to Angle 7 | 7 | Cuts or switches the multicam clip under the playhead to angle 7 (see Cut Mode and Switch Mode). |
| Multicam > Cut / Switch to Angle 8 | 8 | Cuts or switches the multicam clip under the playhead to angle 8 (see Cut Mode and Switch Mode). |
| Multicam > Cut / Switch to Angle 9 | 9 | Cuts or switches the multicam clip under the playhead to angle 9 (see Cut Mode and Switch Mode). |
| Link Clips | Ctrl+Alt+L | Links the selected clips so they are selected and moved together. |
| Unlink Clips |  | Removes the link between the selected clips. |
| Keyframes > Add Keyframe | Alt+K | Adds a keyframe at the playhead to the parameter being edited on the selected clip. |
| Keyframes > Previous Keyframe | [ | Moves the playhead to the previous keyframe of the selected clip. |
| Keyframes > Next Keyframe | ] | Moves the playhead to the next keyframe of the selected clip. |
| Keyframes > Delete Keyframes |  | Deletes the selected keyframes. |
| Keyframes > Copy Keyframes |  | Copies the selected keyframes. |
| Keyframes > Paste Keyframes |  | Pastes copied keyframes at the playhead. |
| Keyframes > Keyframe Interpolation > Keyframe Linear |  | Gives the selected keyframes linear interpolation. |
| Keyframes > Keyframe Interpolation > Keyframe Ease In |  | Gives the selected keyframes ease-in interpolation. |
| Keyframes > Keyframe Interpolation > Keyframe Ease Out |  | Gives the selected keyframes ease-out interpolation. |
| Keyframes > Keyframe Interpolation > Keyframe Ease In and Out |  | Gives the selected keyframes ease-in and ease-out interpolation. |
| Keyframes > Keyframe Interpolation > Keyframe Smooth |  | Gives the selected keyframes smooth (automatic Bezier) interpolation. |
| Keyframes > Keyframe Interpolation > Keyframe Step In |  | Step In: the value jumps right after the previous keyframe to the selected keyframe's value. |
| Keyframes > Keyframe Interpolation > Keyframe Step Out |  | Step Out: the value of the selected keyframe stays until the next keyframe, then jumps. |
| Keyframes > Keyframe Loops > Set Loop |  | After its last keyframe the parameter repeats the keyed range. |
| Keyframes > Keyframe Loops > Set Ping-Pong |  | After its last keyframe the parameter plays the keyed range back and forth. |
| Keyframes > Keyframe Loops > Set Relative |  | After its last keyframe the parameter repeats the keyed range, each repeat continuing from the end value of the one before. |
| Keyframes > Keyframe Loops > Linear Extrapolation |  | After its last keyframe the parameter continues along the keyframe's tangent. |
| Keyframes > Keyframe Loops > Remove Loop |  | After its last keyframe the parameter holds the last value (the default). |
| Keyframes > Keyframe Loops > Set Pre-Loop |  | Before its first keyframe the parameter repeats the keyed range. |
| Keyframes > Keyframe Loops > Set Pre-Ping-Pong |  | Before its first keyframe the parameter plays the keyed range back and forth. |
| Keyframes > Keyframe Loops > Set Pre-Relative |  | Before its first keyframe the parameter repeats the keyed range, each repeat continuing from the start value of the one after. |
| Keyframes > Keyframe Loops > Linear Extrapolation Before |  | Before its first keyframe the parameter continues along the keyframe's tangent. |
| Keyframes > Keyframe Loops > Remove Pre-Loop |  | Before its first keyframe the parameter holds the first value (the default). |
| Keyframes > Reverse Keyframes |  | Mirrors the selected keyframes in time. |
| Keyframes > Fit Keyframe Editor to Curves |  | Fits the curves of the focused Keyframes or Spline panel to the view. |
| Keyframes > Show Keyframe Editor |  | Shows the keyframe (dope sheet) view of the Keyframes panel. |
| Keyframes > Show Curve Editor |  | Shows the curve view of the Keyframes panel. |
| Add Mask > Rectangle Mask |  | Adds a rectangle mask to the selected clip. |
| Add Mask > Ellipse Mask |  | Adds an ellipse mask to the selected clip. |
| Add Mask > Polygon Mask |  | Adds a polygon mask to the selected clip. |
| Add Mask > Bezier Mask |  | Adds a Bezier mask to the selected clip. |
| Add Mask > Freehand Mask |  | Adds a freehand mask to the selected clip. |

## Mark

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Mark In | I | Sets the in point at the playhead. |
| Mark Out | O | Sets the out point at the playhead. |
| Mark Clip | X | Sets in and out points around the selected clip, or the clip under the playhead. |
| Mark Selection | Shift+A | Sets in and out points around all selected clips. |
| Make Subclip | Alt+B | Adds the marked part of the source clip to the media pool as a clip of its own. |
| Clear In | Alt+I | Removes the in point. |
| Clear Out | Alt+O | Removes the out point. |
| Clear In and Out | Alt+X | Removes both the in and out points. |
| Go to In | Shift+I | Moves the playhead to the in point. |
| Go to Out | Shift+O | Moves the playhead to the out point. |
| Add Marker | M | Adds a marker at the playhead. |
| Add and Modify Marker… | Ctrl+M | Adds a marker at the playhead, or edits the one there, in a dialog (name, colour, note, length). |
| Delete Marker | Alt+M | Deletes the marker at the playhead. |
| Delete All Markers |  | Deletes every marker of the timeline. |

## View

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Switch to Page > Media Page (choice) | Shift+2 | Switches to the Media page. |
| Switch to Page > Cut Page (choice) | Shift+3 | Switches to the Cut page. |
| Switch to Page > Edit Page (choice) | Shift+4 | Switches to the Edit page. |
| Switch to Page > Compositing Page (choice) | Shift+5 | Switches to the Compositing page. |
| Switch to Page > Color Page (choice) | Shift+6 | Switches to the Color page. |
| Switch to Page > Audio Page (choice) | Shift+7 | Switches to the Audio page. |
| Switch to Page > Deliver Page (choice) | Shift+8 | Switches to the Deliver page. |
| Show Panel in Workspace > Media Pool (toggle) |  | Shows or hides the Media Pool panel. |
| Show Panel in Workspace > Full Height Left Column (toggle) |  | Gives the left column (Media Pool, Effects, Edit Index, Keyframes) the full height of the Edit page, or only the height above the timeline. |
| Show Panel in Workspace > Full Height Right Column (toggle) |  | Gives the right column (Inspector, Metadata, Mixer) the full height of the Edit page, or only the height above the timeline. |
| Show Panel in Workspace > Expand View |  | Expand View gives the timeline viewer the full height of the Edit page, beside the timeline (for vertical video); Shrink View puts it back above the timeline. |
| Show Panel in Workspace > Effects (toggle) |  | Shows or hides the Effects library panel. |
| Show Panel in Workspace > Edit Index (toggle) |  | Shows or hides the Edit Index panel. |
| Show Panel in Workspace > Transcript (toggle) |  | Shows or hides the Transcript panel: edit the video by editing the text of what is said. |
| Show Panel in Workspace > Keyframes (toggle) |  | Shows or hides the Keyframes panel. |
| Show Panel in Workspace > Online Resources (toggle) |  | Shows or hides the Online Resources panel, which searches free video, photos, audio and SVG icons. |
| Show Panel in Workspace > Keyframes Panel: Toggle Keyframe / Curve |  | Switches the Keyframes panel between the keyframe view and the curve view. |
| Show Panel in Workspace > Nodes (toggle) |  | Shows or hides the node editor. |
| Show Panel in Workspace > Spline (toggle) |  | Shows or hides the Spline panel of the Compositing page: the curves of the selected nodes' animated parameters, with Smooth, Linear, Step, Ease, Reverse, Time Stretch and Loop. |
| Show Panel in Workspace > Gallery (toggle) |  | Shows or hides the Gallery of stills on the Color page. |
| Show Panel in Workspace > LUTs |  | Color page: shows the LUTs palette, the browser of look-up tables, in the palette area. |
| Show Panel in Workspace > Clips (toggle) |  | Shows or hides the clip thumbnail strip on the Color page. |
| Show Panel in Workspace > Timeline (toggle) |  | Shows or hides the mini timeline on the Color page. |
| Show Panel in Workspace > Scopes (toggle) |  | Shows or hides the scopes on the Color page. |
| Show Panel in Workspace > Stacked Timelines (toggle) |  | Shows a second timeline above the first, each with its own tabs, playhead and zoom. |
| Show Panel in Workspace > Mixer (toggle) |  | Shows or hides the Mixer panel. |
| Show Panel in Workspace > Metadata (toggle) |  | Shows or hides the Metadata panel. |
| Show Panel in Workspace > Inspector (toggle) |  | Shows or hides the Inspector panel. |
| Show Panel in Workspace > Show Bin List (toggle) |  | Shows or hides the bin list of the media pool. |
| Show Panel in Workspace > Video Scopes (toggle) | Ctrl+Shift+W | Opens a floating window with scopes of the picture on the viewer. |
| Viewer > Single Viewer Mode (toggle) |  | Shows one viewer instead of the source and timeline viewers side by side. |
| Viewer > Toggle Source / Timeline Viewer | Q | Switches the single viewer between the source clip and the timeline. |
| Viewer > Multicam Viewer (source viewer shows the angles) (toggle) |  | Makes the source viewer show all angles of the multicam clip. |
| Viewer > Full-Screen Viewer | Ctrl+F | Shows the viewer picture full screen. |
| Viewer > Viewer Zoom to Fit | Z | Fits the picture to the viewer. |
| Viewer > On-Screen Transform Controls (toggle) |  | Shows controls in the viewer to move, scale and rotate the selected clip. |
| Viewer > On-Screen Mask Controls (toggle) |  | Shows controls in the viewer to edit the masks of the selected clip. |
| Viewer > On-Screen Crop Controls (toggle) |  | Shows controls in the viewer to crop the selected clip. |
| Viewer > On-Screen Dynamic Zoom Controls (toggle) |  | Shows controls in the viewer to set the start and end framing of dynamic zoom. |
| Viewer Overlays > Show Rulers (toggle) |  | Shows rulers along the top and left edges of the viewer picture; new guides are dragged out of them. |
| Viewer Overlays > Guides > Show Guides (toggle) |  | Shows or hides the guides over the viewer picture. |
| Viewer Overlays > Guides > Lock Guides (toggle) |  | Locks the guides so they cannot be moved by accident. |
| Viewer Overlays > Guides > Snap to Guides (toggle) |  | Makes an on-screen transform drag snap the picture to the guides and to the frame edges and centre, with alignment lines; Ctrl held skips snapping. |
| Viewer Overlays > Guides > Add Horizontal Guide |  | Adds a horizontal guide in the middle of the picture. |
| Viewer Overlays > Guides > Add Vertical Guide |  | Adds a vertical guide in the middle of the picture. |
| Viewer Overlays > Guides > Clear Guides |  | Removes all guides. |
| Viewer Overlays > Guides > Guide Color… |  | Opens a colour chooser for the colour of the guides. |
| Viewer Overlays > Guides > Load Guide Preset |  | Lists the built-in and saved guide presets; choosing one applies it to the viewer. |
| Viewer Overlays > Guides > Save Guides as Preset… |  | Saves the current guides as a named preset. |
| Viewer Overlays > Guides > Delete Guide Preset |  | Lists the guide presets you saved; choosing one deletes it. |
| Viewer Overlays > Safe Area > Action Safe (90 %) (toggle) |  | Shows the action-safe area (90 percent of the picture) over the viewer. |
| Viewer Overlays > Safe Area > Title Safe (80 %) (toggle) |  | Shows the title-safe area (80 percent of the picture) over the viewer. |
| Viewer Overlays > Safe Area > Centre Mark (toggle) |  | Shows a mark at the centre of the picture. |
| Viewer Overlays > Safe Area > No Aspect Marker (choice) |  | Shows no aspect-ratio marker over the viewer. |
| Viewer Overlays > Safe Area > 2.39:1 (Widescreen) (choice) |  | Shows a 2.39:1 widescreen frame over the viewer. |
| Viewer Overlays > Safe Area > 1.85:1 (Flat) (choice) |  | Shows a 1.85:1 flat frame over the viewer. |
| Viewer Overlays > Safe Area > 4:3 (choice) |  | Shows a 4:3 frame over the viewer. |
| Viewer Overlays > Safe Area > 1:1 (Square) (choice) |  | Shows a 1:1 square frame over the viewer. |
| Viewer Overlays > Safe Area > 4:5 (Portrait) (choice) |  | Shows a 4:5 portrait frame over the viewer. |
| Viewer Overlays > Safe Area > 9:16 (Vertical Video) (choice) |  | Shows a 9:16 vertical-video frame over the viewer. |
| Viewer Overlays > Show Grid (toggle) |  | Shows or hides the grid over the viewer picture. |
| Viewer Overlays > Grid Type > Rule of Thirds (choice) |  | Uses a rule-of-thirds grid. |
| Viewer Overlays > Grid Type > 4 x 4 Grid (choice) |  | Uses a 4 x 4 grid. |
| Viewer Overlays > Grid Type > Custom Grid… (choice) |  | Opens a box to set the number of grid columns and rows (2 to 32). |

## Playback

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Play / Pause | Space | Starts or stops playback. |
| Play Reverse | Shift+Space | Plays backwards. |
| Shuttle Reverse | J | Plays backwards; each further press doubles the speed. |
| Stop | K | Stops playback. |
| Shuttle Forward | L | Plays forwards; each further press doubles the speed. |
| Record Voice-Over | Ctrl+Alt+R | Counts in, then plays the timeline from the playhead and records the microphone onto the armed audio track. Press Space or Stop to end the take. |
| Voice-Over Panel |  | Opens the Voice-Over window: input, level, target track, count-in and the Record button. |
| ADR Cues |  | Opens the cue list for re-recording dialogue: lines with in and out points, recorded one at a time in takes. |
| Sound Library (toggle) |  | Shows the Sound Library on the Audio page: the sounds of your folders, to search, preview and insert at the playhead. |
| Previous Frame | Left | Moves the playhead back one frame. |
| Next Frame | Right | Moves the playhead forward one frame. |
| Back One Second | Shift+Left | Moves the playhead back one second. |
| Forward One Second | Shift+Right | Moves the playhead forward one second. |
| Previous Edit Point | Up | Moves the playhead to the previous edit point. |
| Next Edit Point | Down | Moves the playhead to the next edit point. |
| Go to Start | Home | Moves the playhead to the start of the timeline. |
| Go to End | End | Moves the playhead to the end of the timeline. |
| Previous Marker | Shift+Up | Moves the playhead to the previous marker. |
| Next Marker | Shift+Down | Moves the playhead to the next marker. |
| Loop Playback (toggle) | Ctrl+/ | Repeats playback instead of stopping at the end of the timeline. |
| Ping Pong Playback (toggle) |  | Plays forward to the end of the range, then backwards to its start, and so on. |
| Play In to Out | Alt+/ | Plays from the in point to the out point. |
| Play Around Current Frame | / | Plays a short stretch before and after the playhead and returns to it. |
| Playback Resolution > Full Resolution (choice) |  | Play every frame at full resolution; frames are skipped if the computer cannot keep up. |
| Playback Resolution > Half Resolution (choice) |  | Play the viewer at half the timeline resolution, for smoother playback. |
| Playback Resolution > Quarter Resolution (choice) |  | Play the viewer at a quarter of the timeline resolution, for smoother playback. |
| Playback Resolution > Automatic (Half When Playback Cannot Keep Up) (choice) |  | Play at full resolution and drop to half only while playback cannot keep up; paused frames stay full. |
| Proxy Handling > Prefer Proxies (choice) |  | Plays proxy media where it exists. |
| Proxy Handling > Prefer Camera Originals (choice) |  | Plays the camera original files even where proxy media exists. |
| Proxy Handling > Disable All Proxies (choice) |  | Ignores all proxy media. |
| Use Proxy Media If Available (toggle) |  | Uses proxy media for playback when a proxy exists. |
| Use Optimized Media If Available (toggle) |  | Uses optimized media for playback when it exists. |
| Render Cache > None (choice) |  | Does not cache rendered sections. |
| Render Cache > Smart (choice) |  | Caches sections that need heavy work (transitions, composites, effects, speed changes) automatically. |
| Render Cache > User (choice) |  | Caches only the clips marked with Render Cache Clip Output. |
| Delete Render Cache… |  | Deletes the cached renders after asking. |

## Audio

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Add Bus |  | Adds a stereo audio bus to the mixer. |
| Add VCA Group |  | Adds a VCA group to the mixer: one fader that moves the level of several tracks together. |
| Reset Loudness Meter |  | Restarts the loudness measurement. |
| Float Viewer (toggle) |  | Puts the small viewer of the Audio page in its own window, and back. |

## Workspace

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Full Screen Window (toggle) | Ctrl+Shift+F | Makes the window fill the whole screen. |
| Reset UI Layout |  | Puts the panels of every page back to their default places and sizes. |
| Data Burn-In… |  | Draws timecode, names, the date, text or a logo over the viewer and the export. |
| Boring Detector (toggle) |  | Marks clips that stay too long and jump cuts that are too short in the timeline. |
| Boring Detector Limits… |  | Sets how long a clip may stay and how short a shot may be before it is marked. |
| Floating Panels |  | Lists the panels of this page; choosing one opens it in its own window or docks it again. |
| Dual Screen > On (toggle) |  | Floats the viewers and scopes of every page onto the second screen; the timeline and the media pool stay on the first. |
| Dual Screen > Off (toggle) |  | Docks every floating panel back into its page. |
| Dual Screen > Swap Screens |  | Exchanges what is on the first and the second screen. |
| Video Clean Feed |  | Lists the screens; choosing one fills it with the picture of the timeline and nothing else. |
| Show Interface Toolbar (toggle) |  | Shows or hides the toolbar at the top of the window (the panel buttons and the project name) to give the pages more room; the panels can still be switched through their titles. Saved with the layout. |
| Show Page Navigation (toggle) |  | Shows or hides the page navigation (the bar at the bottom or the switcher in the menu bar) to give the pages more room; the page shortcuts keep working. |
| Page Bar > Show Icons and Labels (toggle) |  | Shows an icon and the name for every page in the page bar. |
| Page Bar > Show Icons Only (toggle) |  | Shows only the icons in the page bar, which makes the bar much shorter. |
| Page Bar > Page Bar at the Bottom (toggle) |  | Puts the page buttons in a bar at the bottom of the window, as in DaVinci Resolve. |
| Page Bar > Page Switcher in the Menu Bar (toggle) |  | Puts a drop-down page switcher at the right end of the menu bar and removes the bar at the bottom, so the timeline gets the height. Not available with a global (desktop) menu bar. |
| Layout Presets > Save Layout as Preset… |  | Keeps the panels and their sizes on every page under a name you choose; a preset with the same name is replaced. |
| Layout Presets > Load Layout Preset |  | Lists the saved layouts; choosing one puts the panels of every page back as they were saved. |
| Layout Presets > Delete Layout Preset |  | Lists the saved layouts; choosing one deletes it. |
| Layout Presets > Export Layout Preset |  | Lists the saved layouts; choosing one writes it to a .kklayout file you can share or copy to another computer. |
| Layout Presets > Import Layout Preset… |  | Reads a layout preset from a .kklayout file (made with Export Layout Preset, perhaps on another computer) and keeps it under its own name; choose it in Load Layout Preset. |
| Color Theme |  | Lists the colour schemes found on this computer; choosing one changes the colours of the whole window. |
| Style |  | Lists the widget styles found on this computer; choosing one changes how buttons and panels are drawn. |
| Resolve Look (toggle) |  | Draws the whole program like DaVinci Resolve 21: the Kinoklip widget style, colour scheme and icons with Resolve's page layouts. Off keeps your own style, colours and icons. Applies after a restart. |
| Plugins… |  | Opens Preferences > Plugins: the installed plugins, install a .kkplugin file or a plugin folder, switch plugins on and off, reload them. |
| Scripts |  | Lists the scripts of the enabled plugins; choosing one runs it and shows its output. |

## Help

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Help for This… | F1 | Opens the guide page about the panel or page under the pointer. |
| Guide… |  | Opens the Kinoklip guide. |
| Getting Started |  | Opens the getting-started page of the guide. |
| Welcome… |  | Opens the welcome window: a few questions about the menu layout, keys, timeline behaviour and other choices that differ from DaVinci Resolve. |
| Check for Updates… |  | Checks for a newer Kinoklip version. Nothing is sent over the network until you open this window; the automatic check is off by default. |
| Report a Bug or Inconsistency… |  | Shows what a bug report would contain and opens the report form on GitHub. |
| Join the Community on Discord |  | Opens the Kinoklip community on Discord in the web browser. |
| Support Kinoklip on Ko-fi |  | Opens the Kinoklip page on Ko-fi, where you can support the project, in the web browser. |
| Command Palette… | Ctrl+Shift+P | Search every command by name and run it. The last ones you used come first. |
| Export Log File… |  | Saves what Kinoklip did in this session (system facts, decoder for each file, playback statistics, warnings) as a text file to attach to a bug report. |

## Keyboard-only commands

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Vim Mode (toggle) |  | Turns Vim mode on or off: with it on, plain keys are Vim commands (NORMAL mode) and i gives you the usual shortcuts back (INSERT mode). Works with any keyboard profile. |

## Panels

### Media page

| Panel | What it is |
|---|---|
| Embedded Audio | Meters and waveform of the audio inside the clip shown in the source viewer. |
| Media Pool | The project's media in bins (Master, smart bins, power bins), as posters or a list, with search and colour filter; clips are dragged from here to the timeline. |
| Media Storage | Browses the folders of this computer and adds media files to the media pool. |
| Metadata | Shows the details of the selected media and lets you edit its shot, scene and notes fields. |
| Online Resources | Searches free video, photos, audio and SVG icons and shows each result's author and licence; import a result or drag it onto the media pool or the timeline. |
| Source Viewer | Shows the clip chosen in the media pool, with in and out points and a scrub bar. |

### Cut page

| Panel | What it is |
|---|---|
| Cut Tool Bar | The smart edit buttons, split, ripple delete, snapping, quick dissolve, Fast Review and zoom. |
| Cut Viewer | The single large viewer, showing one source clip, all source clips as one tape, or the timeline. |
| Detail Timeline | The timeline zoomed in around a centred playhead, where clips are edited. |
| Media Pool | The project's media in bins (Master, smart bins, power bins), as posters or a list, with search and colour filter; clips are dragged from here to the timeline. |
| Overview Timeline | The whole timeline fitted to the width; click or drag to move the playhead. |
| Source Viewer | Shows the clip chosen in the media pool, with in and out points and a scrub bar. |
| Timeline Viewer | Shows the picture of the timeline at the playhead, with transport controls. |

### Edit page

| Panel | What it is |
|---|---|
| Edit Index | Table of the timeline's events or markers; clicking a row moves the playhead there. |
| Effects | Searchable library of video transitions, titles, generators and video and audio effects; drag an entry onto the timeline or double-click it to apply it. |
| Inspector | Edits the parameters of the selected clip on the video, audio, effects, title and transition tabs. |
| Keyframes | Editor for the keyframes of the selected clips: a parameter list beside a dope sheet or a curve view on the timeline's time. |
| Media Pool | The project's media in bins (Master, smart bins, power bins), as posters or a list, with search and colour filter; clips are dragged from here to the timeline. |
| Metadata | Shows the details of the selected media and lets you edit its shot, scene and notes fields. |
| Mixer | A strip for each audio track and each bus, with its level and meter. |
| Online Resources | Searches free video, photos, audio and SVG icons and shows each result's author and licence; import a result or drag it onto the media pool or the timeline. |
| Source Viewer | Shows the clip chosen in the media pool, with in and out points and a scrub bar. |
| Timeline | The timeline with its tool bar: tracks, clips, editing tools, snapping and zoom. |
| Timeline Viewer | Shows the picture of the timeline at the playhead, with transport controls. |
| Transcript | The words spoken on the timeline or in the source clip; deleting, moving and copying words edits the video. |

### Compositing page

| Panel | What it is |
|---|---|
| Inspector | Parameters of the selected node, with an on/off switch and Reset. |
| Keyframes | The keyframes of the selected nodes' animated parameters along time. |
| Left Viewer | Shows the output of one node of the open composition. |
| Media Pool | The project's media in bins (Master, smart bins, power bins), as posters or a list, with search and colour filter; clips are dragged from here to the timeline. |
| Node Editor | The node graph of the open clip: select, move, connect and edit nodes. |
| Nodes | Searchable list of every node type; drag one onto the node editor or double-click it to add it. |
| Right Viewer | Shows the output of one node of the open composition. |
| Spline | Curves of the animated parameters of the selected nodes, with the spline tools: Smooth, Linear, Step, Ease, Reverse, Time Stretch and Loop. |
| Transport | Play and stop, and a ruler over the frames of the open clip. |

### Color page

| Panel | What it is |
|---|---|
| AgX | Tone map the current node with AgX, Blender's view transform. |
| Blur | Blur, Sharpen and Mist the current node's picture; windows and the qualifier limit it. |
| Camera Raw | How the camera RAW clip is developed: white balance, exposure, highlights, shadows, sharpness and decode quality. |
| Clips | Every clip of the timeline as a thumbnail; click one to grade it. |
| Color Match | Correct the picture from a ColorChecker chart in it: put the grid on the chart, choose the gammas and press Match. |
| Color Warper | Drag pins on the Hue - Sat and Chroma - Luma grids to move colours smoothly. |
| Curves | Curve adjustments of the current node. |
| Effects | Video effects and OpenFX plugins for the current node; its windows and qualifier limit them. Double-click one or drag it onto a node. |
| Gallery | The stills grabbed from graded clips, in albums (Stills, PowerGrade for every project, Memories A to Z); use one to compare in the viewer or copy its grade. |
| HDR | Colour wheels and exposure for the Shadow, Light, Highlight and Specular zones of the picture, Global and a Black Offset. |
| Key | The key output gain of the current node, qualifier invert and a small view of the key. |
| Keyframes | The keyframes of the grade's nodes and of the Sizing values; Static keys hold, Dynamic keys change smoothly to the next one. |
| Log | Log wheels of the current node: Shadow, Midtone, Highlight and Offset with the Low and High Range of the zones. |
| LUTs | Browser of .cube look-up tables; apply one to the current node. |
| Magic Mask | Outline a person or object (Optional AI) and follow it through the clip; the mask limits the current node. Its Depth Range rows limit the node to what lies between two distances (Optional AI). |
| Motion Effects | Temporal and spatial noise reduction and motion blur of the whole clip. |
| Nodes | The node graph of the grade of the current clip. |
| Primaries | Primary colour correction of the current node. |
| Qualifier | Selects part of the picture by hue, saturation and luminance for the current node. |
| RGB Mixer | Mix the red, green and blue channels of the current node, or make it monochrome. |
| Scopes | A scope of the picture; choose the type from its menu. |
| Sizing | Zoom, Pan, Tilt, Rotate, Width, Height and Flip of the clip (Input Sizing, the same values as the Edit page Inspector's Transform) or of the whole timeline (Output Sizing). |
| Timeline | The video tracks fitted to the width; click or drag to move the playhead. |
| Tracker | Track a window so it follows the subject, or stabilize the clip. |
| Viewer | The graded picture at the playhead, with transport controls. |
| Windows | Circle, linear, polygon and gradient windows that limit the current node to part of the picture. |

### Audio page

| Panel | What it is |
|---|---|
| Analyzer | The spectrum of the main mix or one track, the phase correlation and the stereo picture, and the monitor controls (Dim, Mono, Mute) for what you hear. |
| Audio Timeline | The timeline with tall audio tracks, level lines and fade handles. |
| Effects | Searchable library of video transitions, titles, generators and video and audio effects; drag an entry onto the timeline or double-click it to apply it. |
| Inspector | Edits the parameters of the selected clip on the video, audio, effects, title and transition tabs. |
| Meters | Output and bus meters, and the loudness of the output bus (momentary, short-term, integrated, loudness range, true peak) against a loudness standard, with a history graph. |
| Mixer | A strip for each audio track and each bus, with its level and meter. |
| Timeline Viewer | Shows the picture of the timeline at the playhead, with transport controls. |

### Deliver page

| Panel | What it is |
|---|---|
| Render Queue | One card for each render job with its progress; Render on chooses the computer; Render All, Stop and Clear Finished. |
| Render Settings | Preset, file name and location, video, audio and file options and render range of the export; Add to Render Queue is here. |
| Timeline | The timeline that will be rendered; click the ruler to choose the frame shown in the viewer. |
| Timeline Viewer | Shows the picture of the timeline at the playhead, with transport controls. |

# Streamlined menu layout

Preferences > UI Settings > Menu layout offers the menus above (Resolve, the default) or this arrangement (Streamlined): 467 commands in 15 tables (menus, page menus and the last table), no menu longer than 12 entries, grouped by task, with plain names. The commands, their keys and descriptions are the same in both. The page menu (Cut, Nodes or Grade) is shown on its page only; the tables below list all three. Commands that are on no menu are in the last table.

## Streamlined Kinoklip

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| About Kinoklip |  | Shows the version of Kinoklip, its licence and the libraries it uses. |
| Preferences… | Ctrl+, | Opens the Preferences window (user settings such as editing, playback, interface and local control). |
| Keyboard Shortcuts… | Ctrl+Alt+K | Opens the keyboard settings: pick a keyboard profile, change or clear the key of any command. |
| Quit Kinoklip | Ctrl+Q | Closes Kinoklip, asking first whether to save unsaved changes. |

## Streamlined File

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| New Project |  | Starts a new, empty project after asking about unsaved changes in the open one. |
| Open Project… | Ctrl+O | Opens a project file from disk. |
| Open Recent |  | Lists the projects opened lately, newest first; choosing one opens it. |
| Project Manager… | Shift+1 | Opens the Project Manager, where projects are created, opened, renamed and deleted. |
| Save | Ctrl+S | Saves the open project; asks for a file name if it has none yet. |
| Save As… | Ctrl+Shift+S | Saves the open project under another name or as another kind (linked or single file). |
| Import > Media… | Ctrl+I | Adds media files to the media pool. |
| Import > Media Folder… |  | Adds a whole folder of media to the media pool, keeping its sub-folders as bins. |
| Import > Timeline… |  | Reads a timeline from an OpenTimelineIO file into the project as a new timeline. |
| Import > Subtitles… |  | Adds a SubRip (.srt) or WebVTT (.vtt) subtitle file to the media pool. |
| Import > Metadata To Media Pool… |  | Reads a CSV file and sets the description, comments, keywords, scene, shot, take, camera, angle, good take, rating, clip color and flags of the media pool clips with the same file name. |
| Import > Online Resources (toggle) |  | Shows or hides the Online Resources panel, which searches free video, photos, audio and SVG icons. |
| Export > Quick Export… |  | Renders the timeline with a preset to a file name and folder you choose, without opening the Deliver page. |
| Export > Timeline as EDL… |  | Writes the timeline as an edit decision list (EDL) file. |
| Export > Timeline as OpenTimelineIO… |  | Writes the timeline as an OpenTimelineIO file for other editors. |
| Export > Markers as EDL… |  | Writes the timeline markers to an EDL file. |
| Export > Markers as CSV… |  | Writes the timeline markers to a CSV file that opens in a spreadsheet. |
| Export > Metadata From Media Pool… |  | Writes the metadata of every media pool clip to a CSV file that opens in a spreadsheet. |
| Export > Copy Credits |  | Copies the author and licence of everything from online used in the current timeline, ready to paste into a description. |
| Project Tools > Pack… |  | Packs a linked project and all the media it uses into one single-file project. |
| Project Tools > Unpack… |  | Writes the media of a single-file project to a folder and continues with a linked project. |
| Project Tools > Compact… |  | Rewrites a single-file project without unused media and old versions, to make it smaller. |
| Project Tools > Verify Project File |  | Checks every byte of a single-file project and offers to repair a damaged one. |
| Project Tools > Export Project Archive… |  | Copies the project and every media file it uses into one archive folder (.dra): all media or only what the timelines use, trimmed with handles if you wish, with the proxy media, optimized media and render cache if you ask for them. |
| Project Tools > Restore Project Archive… |  | Copies a project archive folder (.dra) to a new folder and opens the project in it. |
| Project Tools > Merge Project Changes… |  | Brings the changes another person made to a copy of this project into it; where both changed the same thing, you choose. |
| Project Tools > Media Management… |  | Copies, moves or transcodes the media of the project, of timelines or of selected clips into a folder, all of it or only what is used. |
| Project Tools > Remove Unused Clips… |  | Removes the media pool clips that no timeline uses, after asking. |
| Project Tools > Proxies and Optimized Media > Generate Proxies |  | Creates proxy media (small, fast copies) for the selected clips. |
| Project Tools > Proxies and Optimized Media > Generate Optimized Media |  | Creates optimized media (a file that is easier to play) for the selected clips. |
| Project Tools > Proxies and Optimized Media > Stop |  | Stops making proxy and optimized media. |
| Project Tools > Proxies and Optimized Media > Link Proxies… |  | Links an existing file as the proxy of the selected clip. |
| Project Tools > Proxies and Optimized Media > Unlink Proxies |  | Removes the link to the proxy of the selected clips; the file stays. |
| Project Tools > Proxies and Optimized Media > Delete Proxies… |  | Deletes the proxy files of the selected clips after asking. |
| Project Tools > Proxies and Optimized Media > Delete Optimized Media… |  | Deletes the optimized media files of the selected clips after asking. |
| Project Settings… | Shift+9 | Opens the project settings: timeline resolution, frame rate, colour and other project-wide choices. |

## Streamlined Edit

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Undo | Ctrl+Z | Takes back the last edit; the entry names the edit. |
| Redo | Ctrl+Shift+Z | Does again the edit that was just taken back. |
| History… |  | Opens a floating list of all undo steps; clicking one goes back or forward to it at once. |
| Cut | Ctrl+X | Removes the selection and keeps it on the clipboard. |
| Copy | Ctrl+C | Copies the selection to the clipboard. |
| Paste | Ctrl+V | Puts the clipboard clips at the playhead, replacing what is there. With the Media Pool focused it imports the files or picture on the clipboard into the current bin. |
| Paste Special > Paste Insert | Ctrl+Shift+V | Puts the clipboard clips at the playhead, pushing later clips along. |
| Paste Special > Paste Attributes… | Alt+V | Opens a dialog to copy chosen attributes (transform, effects, volume, pan, speed) from the clipboard clip to the selected clips. |
| Delete | Backspace | Deletes the selected clips and leaves a gap. |
| Ripple > Ripple Cut | Ctrl+Shift+X | Cuts the selection to the clipboard and closes the gap it leaves. |
| Ripple > Ripple Delete | Del, Shift+Backspace | Deletes the selection and closes the gap it leaves. |
| Ripple > Ripple Delete Silence… |  | Finds the silent parts of the selected audio clips and cuts them out, together with the clips linked to them. Sets the threshold, the shortest silence, the padding kept around speech and the fades at the cuts; one undo step. |
| Ripple > Close Gaps |  | Removes the gaps common to the auto-select tracks, keeping them in sync. |
| Select > All | Ctrl+A | Selects every clip of the timeline. |
| Select > None | Ctrl+Shift+A | Clears the selection. |
| Select > Forward | Y | Selects every clip from the playhead to the end on the auto-select tracks. |
| Select > Backward | Ctrl+Y | Selects every clip from the start to the playhead on the auto-select tracks. |
| Select > Forward on All Tracks | Alt+Y | Selects every clip from the playhead to the end on all unlocked tracks. |
| Select > Backward on All Tracks | Ctrl+Alt+Y | Selects every clip from the start to the playhead on all unlocked tracks. |
| Select > Nearest Clip or Gap | Shift+V | Selects the clip under the playhead, or the gap if there is no clip. |

## Streamlined View

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Go to Page > Media (choice) | Shift+2 | Switches to the Media page. |
| Go to Page > Cut (choice) | Shift+3 | Switches to the Cut page. |
| Go to Page > Edit (choice) | Shift+4 | Switches to the Edit page. |
| Go to Page > Compositing (choice) | Shift+5 | Switches to the Compositing page. |
| Go to Page > Color (choice) | Shift+6 | Switches to the Color page. |
| Go to Page > Audio (choice) | Shift+7 | Switches to the Audio page. |
| Go to Page > Deliver (choice) | Shift+8 | Switches to the Deliver page. |
| Panels > Media Pool (toggle) |  | Shows or hides the Media Pool panel. |
| Panels > Effects (toggle) |  | Shows or hides the Effects library panel. |
| Panels > Inspector (toggle) |  | Shows or hides the Inspector panel. |
| Panels > Metadata (toggle) |  | Shows or hides the Metadata panel. |
| Panels > Full Height Left Column (toggle) |  | Gives the left column (Media Pool, Effects, Edit Index, Keyframes) the full height of the Edit page, or only the height above the timeline. |
| Panels > Full Height Right Column (toggle) |  | Gives the right column (Inspector, Metadata, Mixer) the full height of the Edit page, or only the height above the timeline. |
| Panels > Show Interface Toolbar (toggle) |  | Shows or hides the toolbar at the top of the window (the panel buttons and the project name) to give the pages more room; the panels can still be switched through their titles. Saved with the layout. |
| Panels > Timeline (toggle) |  | Shows or hides the mini timeline on the Color page. |
| Panels > Stacked Timelines (toggle) |  | Shows a second timeline above the first, each with its own tabs, playhead and zoom. |
| Panels > Index and Transcript > Edit Index (toggle) |  | Shows or hides the Edit Index panel. |
| Panels > Index and Transcript > Transcript (toggle) |  | Shows or hides the Transcript panel: edit the video by editing the text of what is said. |
| Panels > Keyframes (toggle) |  | Shows or hides the Keyframes panel. |
| Panels > Color Page > Clips (toggle) |  | Shows or hides the clip thumbnail strip on the Color page. |
| Panels > Color Page > Nodes (toggle) |  | Shows or hides the node editor. |
| Panels > Color Page > Gallery (toggle) |  | Shows or hides the Gallery of stills on the Color page. |
| Panels > Color Page > LUTs |  | Color page: shows the LUTs palette, the browser of look-up tables, in the palette area. |
| Panels > Color Page > Scopes (toggle) |  | Shows or hides the scopes on the Color page. |
| Checks and Burn-In > Data Burn-In… |  | Draws timecode, names, the date, text or a logo over the viewer and the export. |
| Checks and Burn-In > Boring Detector (toggle) |  | Marks clips that stay too long and jump cuts that are too short in the timeline. |
| Checks and Burn-In > Boring Detector Limits… |  | Sets how long a clip may stay and how short a shot may be before it is marked. |
| Viewer > Single Viewer (toggle) |  | Shows one viewer instead of the source and timeline viewers side by side. |
| Viewer > Source / Timeline | Q | Switches the single viewer between the source clip and the timeline. |
| Viewer > Multicam Angles (toggle) |  | Makes the source viewer show all angles of the multicam clip. |
| Viewer > Expand View |  | Expand View gives the timeline viewer the full height of the Edit page, beside the timeline (for vertical video); Shrink View puts it back above the timeline. |
| Viewer > Zoom to Fit | Z | Fits the picture to the viewer. |
| Viewer > Full-Screen Viewer | Ctrl+F | Shows the viewer picture full screen. |
| Viewer > Float Viewer (toggle) |  | Puts the small viewer of the Audio page in its own window, and back. |
| Viewer > Split Screen (toggle) | Ctrl+Alt+W | Color page: turns the viewer's split screen on or off, in the mode last used. |
| Viewer > Split Screen: Selected Clips (toggle) |  | Color page: shows the graded frames of the clips selected in the clips strip side by side in the viewer. |
| Viewer > Split Screen: Timeline (toggle) |  | Color page: shows the clip under the playhead and its neighbours on the timeline in vertical strips, to match shots. |
| Viewer > Lightbox (toggle) | Ctrl+Alt+L | Color page: replaces the viewer with a grid of the graded thumbnails of every clip on the timeline; click one to go to it. |
| Viewer > On-Screen Controls > Transform (toggle) |  | Shows controls in the viewer to move, scale and rotate the selected clip. |
| Viewer > On-Screen Controls > Crop (toggle) |  | Shows controls in the viewer to crop the selected clip. |
| Viewer > On-Screen Controls > Mask (toggle) |  | Shows controls in the viewer to edit the masks of the selected clip. |
| Viewer > On-Screen Controls > Dynamic Zoom (toggle) |  | Shows controls in the viewer to set the start and end framing of dynamic zoom. |
| Overlays > Rulers (toggle) |  | Shows rulers along the top and left edges of the viewer picture; new guides are dragged out of them. |
| Overlays > Grid (toggle) |  | Shows or hides the grid over the viewer picture. |
| Overlays > Grid Type > Rule of Thirds (choice) |  | Uses a rule-of-thirds grid. |
| Overlays > Grid Type > 4 x 4 Grid (choice) |  | Uses a 4 x 4 grid. |
| Overlays > Grid Type > Custom Grid… (choice) |  | Opens a box to set the number of grid columns and rows (2 to 32). |
| Overlays > Action Safe (toggle) |  | Shows the action-safe area (90 percent of the picture) over the viewer. |
| Overlays > Title Safe (toggle) |  | Shows the title-safe area (80 percent of the picture) over the viewer. |
| Overlays > Centre Mark (toggle) |  | Shows a mark at the centre of the picture. |
| Overlays > Aspect Marker > None (choice) |  | Shows no aspect-ratio marker over the viewer. |
| Overlays > Aspect Marker > 2.39:1 (choice) |  | Shows a 2.39:1 widescreen frame over the viewer. |
| Overlays > Aspect Marker > 1.85:1 (choice) |  | Shows a 1.85:1 flat frame over the viewer. |
| Overlays > Aspect Marker > 4:3 (choice) |  | Shows a 4:3 frame over the viewer. |
| Overlays > Aspect Marker > 1:1 (choice) |  | Shows a 1:1 square frame over the viewer. |
| Overlays > Aspect Marker > 4:5 (choice) |  | Shows a 4:5 portrait frame over the viewer. |
| Overlays > Aspect Marker > 9:16 (choice) |  | Shows a 9:16 vertical-video frame over the viewer. |
| Guides > Show (toggle) |  | Shows or hides the guides over the viewer picture. |
| Guides > Lock (toggle) |  | Locks the guides so they cannot be moved by accident. |
| Guides > Snap (toggle) |  | Makes an on-screen transform drag snap the picture to the guides and to the frame edges and centre, with alignment lines; Ctrl held skips snapping. |
| Guides > Add Horizontal |  | Adds a horizontal guide in the middle of the picture. |
| Guides > Add Vertical |  | Adds a vertical guide in the middle of the picture. |
| Guides > Clear |  | Removes all guides. |
| Guides > Colour… |  | Opens a colour chooser for the colour of the guides. |
| Guides > Load Preset |  | Lists the built-in and saved guide presets; choosing one applies it to the viewer. |
| Guides > Save Preset… |  | Saves the current guides as a named preset. |
| Guides > Delete Preset |  | Lists the guide presets you saved; choosing one deletes it. |
| Windows > Full Screen Window (toggle) | Ctrl+Shift+F | Makes the window fill the whole screen. |
| Windows > Floating Panels |  | Lists the panels of this page; choosing one opens it in its own window or docks it again. |
| Windows > Dual Screen On (toggle) |  | Floats the viewers and scopes of every page onto the second screen; the timeline and the media pool stay on the first. |
| Windows > Dual Screen Off (toggle) |  | Docks every floating panel back into its page. |
| Windows > Swap Screens |  | Exchanges what is on the first and the second screen. |
| Windows > Video Clean Feed |  | Lists the screens; choosing one fills it with the picture of the timeline and nothing else. |
| Reset Layout |  | Puts the panels of every page back to their default places and sizes. |
| Layout Presets > Save Layout as Preset… |  | Keeps the panels and their sizes on every page under a name you choose; a preset with the same name is replaced. |
| Layout Presets > Load Layout Preset |  | Lists the saved layouts; choosing one puts the panels of every page back as they were saved. |
| Layout Presets > Delete Layout Preset |  | Lists the saved layouts; choosing one deletes it. |
| Layout Presets > Export Layout Preset |  | Lists the saved layouts; choosing one writes it to a .kklayout file you can share or copy to another computer. |
| Layout Presets > Import Layout Preset… |  | Reads a layout preset from a .kklayout file (made with Export Layout Preset, perhaps on another computer) and keeps it under its own name; choose it in Load Layout Preset. |
| Page Bar > Show Page Navigation (toggle) |  | Shows or hides the page navigation (the bar at the bottom or the switcher in the menu bar) to give the pages more room; the page shortcuts keep working. |
| Page Bar > Icons and Labels (toggle) |  | Shows an icon and the name for every page in the page bar. |
| Page Bar > Icons Only (toggle) |  | Shows only the icons in the page bar, which makes the bar much shorter. |
| Page Bar > Bar at the Bottom (toggle) |  | Puts the page buttons in a bar at the bottom of the window, as in DaVinci Resolve. |
| Page Bar > Switcher in the Menu Bar (toggle) |  | Puts a drop-down page switcher at the right end of the menu bar and removes the bar at the bottom, so the timeline gets the height. Not available with a global (desktop) menu bar. |
| Look > Resolve Look (toggle) |  | Draws the whole program like DaVinci Resolve 21: the Kinoklip widget style, colour scheme and icons with Resolve's page layouts. Off keeps your own style, colours and icons. Applies after a restart. |
| Look > Colour Scheme |  | Lists the colour schemes found on this computer; choosing one changes the colours of the whole window. |
| Look > Widget Style |  | Lists the widget styles found on this computer; choosing one changes how buttons and panels are drawn. |
| Plugins… |  | Opens Preferences > Plugins: the installed plugins, install a .kkplugin file or a plugin folder, switch plugins on and off, reload them. |
| Scripts |  | Lists the scripts of the enabled plugins; choosing one runs it and shows its output. |

## Streamlined Timeline

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Add to Timeline > Insert | F9 | Puts the source clip into the timeline at the playhead, pushing later clips along. |
| Add to Timeline > Overwrite | F10 | Puts the source clip into the timeline at the playhead, replacing what is there. |
| Add to Timeline > Replace | F11 | Replaces the clip under the playhead with the source clip, keeping its position and length. |
| Add to Timeline > Place on Top | F12 | Puts the source clip on the first free track above the destination track at the playhead. |
| Add to Timeline > Append at End | Shift+F12 | Adds the source clip after the last clip of the timeline. |
| Add to Timeline > Fit to Fill | Shift+F11 | Changes the speed of the source range so it fills exactly the timeline in-to-out range. |
| Add to Timeline > Ripple Overwrite | Shift+F10 | Replaces the in-to-out range of the timeline with the source and shifts later clips by the difference in length. |
| Split at Playhead | Ctrl+\ | Cuts the clip under the playhead in two (all auto-select tracks when nothing is selected). |
| Join Clips | Alt+\ | Joins the selected edit point or touching clips that continue each other back into one clip. |
| Detect Scene Cuts |  | Splits the selected clips (or the clips on the Auto Select tracks) into their shots, where the picture jumps. |
| Add Transition | Ctrl+T | Adds the project's standard transition (Project Settings; Set as Standard Transition in the Effects library) at the selected edit point or the clip edge nearest the playhead. |
| Subtitles > Add Subtitle |  | Adds a 3-second caption at the playhead on the subtitle track. |
| Subtitles > Create Subtitles from Audio… |  | Listens to the timeline's audio on this computer and writes the speech as a new subtitle track, with the time of every word. |
| Snapping (toggle) | N | Makes clips and the playhead snap to edit points, markers and the playhead while dragging. |
| Linked Selection (toggle) | Ctrl+Shift+L | Makes clips that are linked (such as picture and sound) be selected and moved together. |
| Tracks > Add Video Track |  | Adds a video track to the timeline. |
| Tracks > Add Audio Track |  | Adds an audio track to the timeline. |
| Tracks > Add Subtitle Track |  | Adds a subtitle track to the timeline. |
| Tracks > Delete Empty Tracks |  | Removes every track that has no clips (keeping one video and one audio track and locked tracks). |
| Tracks > Lock All Tracks |  | Locks every track of the timeline so nothing on it can be changed. |
| Tracks > Unlock All Tracks |  | Unlocks every track of the timeline. |
| Tracks > Bounce Mix to Track |  | Renders the whole audio mix, as it is heard and exported, into a new audio track as one clip. |
| Tracks > Bounce Selected Tracks |  | Renders each audio track with a selected clip (or with its track selector on), with its effects and fader, into a new audio track of its own. |
| Timelines > New Timeline… | Ctrl+N | Creates a new timeline in the project, asking for its name and settings. |
| Timelines > Duplicate |  | Makes a copy of the current timeline in the project. |
| Timelines > New Reframed Copy… |  | Makes a copy of the current timeline in another shape, such as vertical, with every video clip reframed. |
| Timelines > Delete |  | Deletes the current timeline from the project. |
| Timelines > Next Tab | Ctrl+Tab | Shows the next open timeline. |
| Timelines > Previous Tab | Ctrl+Shift+Tab | Shows the previous open timeline. |
| Timelines > Close Tab |  | Closes the tab of the current timeline (the timeline stays in the project). |
| Timelines > Timeline Settings… |  | Opens the settings of the current timeline. |
| Output Blanking > Off (toggle) |  | Removes the Output Blanking bars of the current timeline. |
| Output Blanking > 1.33 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 1.33:1 aspect ratio. |
| Output Blanking > 1.66 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 1.66:1 aspect ratio. |
| Output Blanking > 1.78 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 1.78:1 aspect ratio. |
| Output Blanking > 1.85 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 1.85:1 aspect ratio. |
| Output Blanking > 2.00 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 2.00:1 aspect ratio. |
| Output Blanking > 2.35 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 2.35:1 aspect ratio. |
| Output Blanking > 2.39 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 2.39:1 aspect ratio. |
| Output Blanking > 2.40 (toggle) |  | Draws black bars over the viewer, renders and exports of the current timeline so the visible picture has the 2.40:1 aspect ratio. |
| Zoom > Zoom In | Ctrl+= | Zooms the timeline in. |
| Zoom > Zoom Out | Ctrl+- | Zooms the timeline out. |
| Zoom > Zoom to Fit | Shift+Z | Zooms the timeline so all of it is visible. |

## Streamlined Clip

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Enabled | D | Switches the selected clips off or on without deleting them. |
| Attributes… |  | Opens the attributes of the selected clip (such as start timecode and audio levels). |
| Speed and Duration > Change Speed… | R | Opens a box to set the speed of the selected clips. |
| Speed and Duration > Change Duration… | Ctrl+D | Opens a box to set the length of the selected clips. |
| Speed and Duration > Speed +10% |  | Makes the selected clips 10 percentage points faster. |
| Speed and Duration > Speed -10% |  | Makes the selected clips 10 percentage points slower. |
| Speed and Duration > Retime Controls | Ctrl+R | Shows the retime controls on the selected clips for changing speed along the clip. |
| Speed and Duration > Elastic Wave |  | Shows warp points on the selected sound clips: drag them to stretch or squeeze the sound without changing its pitch. |
| Speed and Duration > Retime Curve | Ctrl+Shift+R | Opens the retime curve of the selected clip, to change its speed over time. |
| Speed and Duration > Freeze Frame | Shift+R | Makes the selected clips hold the frame under the playhead as a still. |
| Speed and Duration > Reset Speed |  | Sets the selected clips back to normal speed (100 %, forward), removing speed changes, ramps and freezes. |
| Link | Ctrl+Alt+L | Links the selected clips so they are selected and moved together. |
| Unlink |  | Removes the link between the selected clips. |
| Keyframes > Add | Alt+K | Adds a keyframe at the playhead to the parameter being edited on the selected clip. |
| Keyframes > Delete |  | Deletes the selected keyframes. |
| Keyframes > Previous | [ | Moves the playhead to the previous keyframe of the selected clip. |
| Keyframes > Next | ] | Moves the playhead to the next keyframe of the selected clip. |
| Keyframes > Copy |  | Copies the selected keyframes. |
| Keyframes > Paste |  | Pastes copied keyframes at the playhead. |
| Keyframes > Interpolation > Linear |  | Gives the selected keyframes linear interpolation. |
| Keyframes > Interpolation > Ease In |  | Gives the selected keyframes ease-in interpolation. |
| Keyframes > Interpolation > Ease Out |  | Gives the selected keyframes ease-out interpolation. |
| Keyframes > Interpolation > Ease In and Out |  | Gives the selected keyframes ease-in and ease-out interpolation. |
| Keyframes > Interpolation > Smooth |  | Gives the selected keyframes smooth (automatic Bezier) interpolation. |
| Keyframes > Interpolation > Step In |  | Step In: the value jumps right after the previous keyframe to the selected keyframe's value. |
| Keyframes > Interpolation > Step Out |  | Step Out: the value of the selected keyframe stays until the next keyframe, then jumps. |
| Keyframes > Loops > Set Loop |  | After its last keyframe the parameter repeats the keyed range. |
| Keyframes > Loops > Set Ping-Pong |  | After its last keyframe the parameter plays the keyed range back and forth. |
| Keyframes > Loops > Set Relative |  | After its last keyframe the parameter repeats the keyed range, each repeat continuing from the end value of the one before. |
| Keyframes > Loops > Linear Extrapolation |  | After its last keyframe the parameter continues along the keyframe's tangent. |
| Keyframes > Loops > Remove Loop |  | After its last keyframe the parameter holds the last value (the default). |
| Keyframes > Loops > Set Pre-Loop |  | Before its first keyframe the parameter repeats the keyed range. |
| Keyframes > Loops > Set Pre-Ping-Pong |  | Before its first keyframe the parameter plays the keyed range back and forth. |
| Keyframes > Loops > Set Pre-Relative |  | Before its first keyframe the parameter repeats the keyed range, each repeat continuing from the start value of the one after. |
| Keyframes > Loops > Linear Extrapolation Before |  | Before its first keyframe the parameter continues along the keyframe's tangent. |
| Keyframes > Loops > Remove Pre-Loop |  | Before its first keyframe the parameter holds the first value (the default). |
| Keyframes > Reverse |  | Mirrors the selected keyframes in time. |
| Keyframes > Keyframe Editor |  | Shows the keyframe (dope sheet) view of the Keyframes panel. |
| Keyframes > Curve Editor |  | Shows the curve view of the Keyframes panel. |
| Keyframes > Toggle Keyframe / Curve |  | Switches the Keyframes panel between the keyframe view and the curve view. |
| Masks > Rectangle |  | Adds a rectangle mask to the selected clip. |
| Masks > Ellipse |  | Adds an ellipse mask to the selected clip. |
| Masks > Polygon |  | Adds a polygon mask to the selected clip. |
| Masks > Bezier |  | Adds a Bezier mask to the selected clip. |
| Masks > Freehand |  | Adds a freehand mask to the selected clip. |
| Compound > New Compound Clip… |  | Combines the selected clips into one compound clip with its own timeline inside. |
| Compound > New Fusion Clip… |  | Combines the selected clips into one Fusion clip and opens its graph on the Compositing page. |
| Compound > New Fusion Composition |  | Adds an empty Fusion composition to the media pool, ready to build on the Compositing page. |
| Compound > New Fusion Clip Using Selected Media |  | Makes a Fusion clip from the selected media pool clips, one layer per clip. |
| Compound > Open in Timeline |  | Opens the timeline inside a compound or nested clip. |
| Compound > Decompose in Place |  | Replaces a compound clip by the clips it contains, in the same place. |
| Multicam > New Multicam Clip… |  | Makes a multicam clip from the selected media pool clips, one angle per clip. |
| Multicam > Sync and Place > Based on Waveform |  | Lines up the selected clips by matching their sound and places them on the timeline. |
| Multicam > Sync and Place > Based on Timecode |  | Lines up the selected clips by their timecode and places them on the timeline. |
| Multicam > Sync and Place > Based on In Points |  | Lines up the selected clips by their in points and places them on the timeline. |
| Multicam > Auto Align Clips > Based on Waveform |  | Moves the selected clips so their sound matches the reference clip (the one on the lowest video track); the reference stays where it is. |
| Multicam > Auto Align Clips > Based on Timecode |  | Moves the selected clips so their start timecodes match the reference clip (the one on the lowest video track). |
| Multicam > Flatten |  | Replaces the multicam clip by the clips of the angles it currently shows. |
| Multicam > Cut Mode (choice) |  | Cut mode: clicking an angle cuts the multicam clip at the playhead and uses that angle after it. |
| Multicam > Switch Mode (choice) |  | Switch mode: clicking an angle changes the angle of the current segment. |
| Multicam > Video and Audio (choice) |  | Angle changes apply to both video and audio. |
| Multicam > Video Only (choice) |  | Angle changes apply to the video only. |
| Multicam > Audio Only (choice) |  | Angle changes apply to the audio only. |
| Multicam > Angle > Previous Page |  | Shows the previous page of angles in the multicam viewer. |
| Multicam > Angle > Next Page |  | Shows the next page of angles in the multicam viewer. |
| Multicam > Angle > Angle 1 | 1 | Cuts or switches the multicam clip under the playhead to angle 1 (see Cut Mode and Switch Mode). |
| Multicam > Angle > Angle 2 | 2 | Cuts or switches the multicam clip under the playhead to angle 2 (see Cut Mode and Switch Mode). |
| Multicam > Angle > Angle 3 | 3 | Cuts or switches the multicam clip under the playhead to angle 3 (see Cut Mode and Switch Mode). |
| Multicam > Angle > Angle 4 | 4 | Cuts or switches the multicam clip under the playhead to angle 4 (see Cut Mode and Switch Mode). |
| Multicam > Angle > Angle 5 | 5 | Cuts or switches the multicam clip under the playhead to angle 5 (see Cut Mode and Switch Mode). |
| Multicam > Angle > Angle 6 | 6 | Cuts or switches the multicam clip under the playhead to angle 6 (see Cut Mode and Switch Mode). |
| Multicam > Angle > Angle 7 | 7 | Cuts or switches the multicam clip under the playhead to angle 7 (see Cut Mode and Switch Mode). |
| Multicam > Angle > Angle 8 | 8 | Cuts or switches the multicam clip under the playhead to angle 8 (see Cut Mode and Switch Mode). |
| Multicam > Angle > Angle 9 | 9 | Cuts or switches the multicam clip under the playhead to angle 9 (see Cut Mode and Switch Mode). |
| Composition > Open in Compositing Page |  | Opens the selected clip on the Compositing page. |
| Composition > Reset Composition |  | Removes the Compositing page node graph from the selected clips. |
| Composition > Smart Reframe… |  | Zooms the selected video clips to fill the frame and keys their position so the picture follows the subject. |
| Composition > Cache Clip Output (toggle) |  | Marks the selected clips to be rendered into the cache when the render cache is set to User. |
| Match Frame | F | Loads the source of the clip under the playhead into the source viewer at the same frame. |
| Find in Media Pool | Alt+F | Selects the media pool item that the selected clip comes from. |

## Streamlined Trim

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Selection Mode (choice) | A | Selection tool: click and drag clips to select and move them. |
| Trim Mode (choice) | T | Trim tool: drag clip edges to trim, roll or ripple, and slip or slide clips. |
| Blade Mode (choice) | B | Blade tool: click a clip to cut it in two at that point. |
| Dynamic Trim (toggle) | W | Dynamic trim: with an edit point selected, playback moves the edit point along with the playhead. |
| Trim to Playhead > Start | Shift+[ | Trims the start of the clip under the playhead to the playhead, leaving a gap. |
| Trim to Playhead > End | Shift+] | Trims the end of the clip under the playhead to the playhead, leaving a gap. |
| Trim to Playhead > Ripple Start | Ctrl+Shift+[ | Trims the start of the clip to the playhead and closes the gap. |
| Trim to Playhead > Ripple End | Ctrl+Shift+] | Trims the end of the clip to the playhead and closes the gap. |
| Trim to Playhead > Extend Edit | E | Moves the selected edit point to the playhead. |
| Nudge > Left 1 Frame | , | Moves the selected clips or edit point one frame to the left. |
| Nudge > Right 1 Frame | . | Moves the selected clips or edit point one frame to the right. |
| Nudge > Left Several Frames | Shift+, | Moves the selected clips or edit point several frames to the left (the number is set in Preferences). |
| Nudge > Right Several Frames | Shift+. | Moves the selected clips or edit point several frames to the right (the number is set in Preferences). |
| Nudge > Slip Left 1 Frame | Alt+, | Slips the selected clips one frame to the left: the clip stays in place and shows material from one frame later. |
| Nudge > Slip Right 1 Frame | Alt+. | Slips the selected clips one frame to the right: the clip stays in place and shows material from one frame earlier. |
| Nudge > Slide Left 1 Frame | Ctrl+Alt+, | Slides the selected clips one frame to the left between their neighbours, which are trimmed to follow. |
| Nudge > Slide Right 1 Frame | Ctrl+Alt+. | Slides the selected clips one frame to the right between their neighbours, which are trimmed to follow. |
| Move > Swap with Previous | Ctrl+Shift+, | Swaps the selected clip with the clip before it. |
| Move > Swap with Next | Ctrl+Shift+. | Swaps the selected clip with the clip after it. |
| Move > Up a Track | Alt+Up | Moves the selected clips one track up, replacing what is there. |
| Move > Down a Track | Alt+Down | Moves the selected clips one track down, replacing what is there. |
| Edit Point > Select Nearest | V | Selects the edit point nearest to the playhead; at a cut both sides are selected. |
| Edit Point > Cycle Side | U | Cycles the selected edit point between the outgoing side, both sides (roll) and the incoming side. |
| Trim Editor… |  | Opens the Trim Editor: the frames on both sides of the selected edit point side by side, with buttons that trim the outgoing side, the roll or the incoming side. |

## Streamlined Mark

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Mark In | I | Sets the in point at the playhead. |
| Mark Out | O | Sets the out point at the playhead. |
| Mark Clip | X | Sets in and out points around the selected clip, or the clip under the playhead. |
| Mark Selection | Shift+A | Sets in and out points around all selected clips. |
| Make Subclip | Alt+B | Adds the marked part of the source clip to the media pool as a clip of its own. |
| Clear In | Alt+I | Removes the in point. |
| Clear Out | Alt+O | Removes the out point. |
| Clear In and Out | Alt+X | Removes both the in and out points. |
| Add Marker | M | Adds a marker at the playhead. |
| Add Marker with Note… | Ctrl+M | Adds a marker at the playhead, or edits the one there, in a dialog (name, colour, note, length). |
| Delete Marker | Alt+M | Deletes the marker at the playhead. |
| Delete All Markers |  | Deletes every marker of the timeline. |
| Flag Clip |  | Adds or removes a coloured flag on the selected clips (the colour is chosen in the timeline tool bar). |

## Streamlined Playback

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Play / Pause | Space | Starts or stops playback. |
| Play Reverse | Shift+Space | Plays backwards. |
| Stop | K | Stops playback. |
| Shuttle > Shuttle Reverse | J | Plays backwards; each further press doubles the speed. |
| Shuttle > Shuttle Forward | L | Plays forwards; each further press doubles the speed. |
| Loop (toggle) | Ctrl+/ | Repeats playback instead of stopping at the end of the timeline. |
| Ping Pong (toggle) |  | Plays forward to the end of the range, then backwards to its start, and so on. |
| Play In to Out | Alt+/ | Plays from the in point to the out point. |
| Play Around Current Frame | / | Plays a short stretch before and after the playhead and returns to it. |
| Go To > Start | Home | Moves the playhead to the start of the timeline. |
| Go To > End | End | Moves the playhead to the end of the timeline. |
| Go To > Previous Frame | Left | Moves the playhead back one frame. |
| Go To > Next Frame | Right | Moves the playhead forward one frame. |
| Go To > Back 1 Second | Shift+Left | Moves the playhead back one second. |
| Go To > Forward 1 Second | Shift+Right | Moves the playhead forward one second. |
| Go To > Previous Edit | Up | Moves the playhead to the previous edit point. |
| Go To > Next Edit | Down | Moves the playhead to the next edit point. |
| Go To > Previous Marker | Shift+Up | Moves the playhead to the previous marker. |
| Go To > Next Marker | Shift+Down | Moves the playhead to the next marker. |
| Go To > In | Shift+I | Moves the playhead to the in point. |
| Go To > Out | Shift+O | Moves the playhead to the out point. |
| Quality > Full (choice) |  | Play every frame at full resolution; frames are skipped if the computer cannot keep up. |
| Quality > Half (choice) |  | Play the viewer at half the timeline resolution, for smoother playback. |
| Quality > Quarter (choice) |  | Play the viewer at a quarter of the timeline resolution, for smoother playback. |
| Quality > Automatic (choice) |  | Play at full resolution and drop to half only while playback cannot keep up; paused frames stay full. |
| Quality > Prefer Proxies (choice) |  | Plays proxy media where it exists. |
| Quality > Prefer Originals (choice) |  | Plays the camera original files even where proxy media exists. |
| Quality > No Proxies (choice) |  | Ignores all proxy media. |
| Quality > Use Proxies (toggle) |  | Uses proxy media for playback when a proxy exists. |
| Quality > Use Optimized Media (toggle) |  | Uses optimized media for playback when it exists. |
| Render Cache > None (choice) |  | Does not cache rendered sections. |
| Render Cache > Smart (choice) |  | Caches sections that need heavy work (transitions, composites, effects, speed changes) automatically. |
| Render Cache > User (choice) |  | Caches only the clips marked with Render Cache Clip Output. |
| Render Cache > Delete Render Cache… |  | Deletes the cached renders after asking. |

## Streamlined Audio

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Record Voice-Over… | Ctrl+Alt+R | Counts in, then plays the timeline from the playhead and records the microphone onto the armed audio track. Press Space or Stop to end the take. |
| Voice-Over Panel… |  | Opens the Voice-Over window: input, level, target track, count-in and the Record button. |
| ADR Cues… |  | Opens the cue list for re-recording dialogue: lines with in and out points, recorded one at a time in takes. |
| Sound Library (toggle) |  | Shows the Sound Library on the Audio page: the sounds of your folders, to search, preview and insert at the playhead. |
| Normalize Levels… |  | Opens a box to change the sound level of the selected clips to a target level. |
| Remix Music |  | Finds the bars of the selected music clip so its end can be dragged to a new length. |
| Separate Stems (AI)… |  | Splits the sound of the selected clips into vocals, drums, bass and the rest on four new audio tracks, with an optional local AI model. |
| Audio Scrubbing (toggle) | Shift+S | Play a short piece of the sound while the playhead is dragged or stepped |
| Mixer (toggle) |  | Shows or hides the Mixer panel. |
| Add Bus |  | Adds a stereo audio bus to the mixer. |
| Add VCA Group |  | Adds a VCA group to the mixer: one fader that moves the level of several tracks together. |
| Reset Loudness Meter |  | Restarts the loudness measurement. |

## Streamlined Help

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Help for This… | F1 | Opens the guide page about the panel or page under the pointer. |
| Guide… |  | Opens the Kinoklip guide. |
| Getting Started |  | Opens the getting-started page of the guide. |
| Welcome… |  | Opens the welcome window: a few questions about the menu layout, keys, timeline behaviour and other choices that differ from DaVinci Resolve. |
| Check for Updates… |  | Checks for a newer Kinoklip version. Nothing is sent over the network until you open this window; the automatic check is off by default. |
| Report a Bug… |  | Shows what a bug report would contain and opens the report form on GitHub. |
| Discord Community |  | Opens the Kinoklip community on Discord in the web browser. |
| Support on Ko-fi |  | Opens the Kinoklip page on Ko-fi, where you can support the project, in the web browser. |
| Command Palette… | Ctrl+Shift+P | Search every command by name and run it. The last ones you used come first. |
| Export Log File… |  | Saves what Kinoklip did in this session (system facts, decoder for each file, playback statistics, warnings) as a text file to attach to a bug report. |

## Streamlined Cut (Cut page)

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Smart Insert |  | Cut page: inserts the source at the edit point nearest the playhead, so no clip is split. |
| Append |  | Cut page: adds the source after the last clip. |
| Close Up |  | Cut page: puts the source on top at the playhead, zoomed in on the centre. |
| Source Overwrite |  | Cut page: puts the source on the track above so its timecode matches the clip under the playhead. |
| Ripple Overwrite |  | Cut page: replaces the range around the playhead with the source and shifts later clips. |
| Place on Top |  | Cut page: puts the source on the track above at the playhead. |
| Fast Review (toggle) |  | Cut page: plays the timeline faster, each shot at a speed that depends on its length. |
| Show Source Clip (choice) |  | Cut page: shows one source clip in the viewer. |
| Show Source Tape (choice) |  | Cut page: shows all source clips as one continuous tape in the viewer. |
| Show Timeline (choice) |  | Cut page: shows the timeline in the viewer. |

## Streamlined Nodes (Compositing page)

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Add Node… | Shift+Space | Compositing page: opens the node chooser to add a node. |
| Add Note |  | Compositing page: adds a note to the node graph. |
| Duplicate | Ctrl+D | Compositing page: duplicates the selected nodes. |
| Rename | F2 | Compositing page: renames the selected node. |
| Pass Through (toggle) | Ctrl+P | Compositing page: makes the selected node pass its input through unchanged. |
| Lock (toggle) |  | Compositing page: locks the selected node so its settings cannot be changed. |
| Swap Inputs | Ctrl+T | Compositing page: swaps the two main inputs of the current node. |
| View in Left Viewer | 1 | Compositing page: shows the selected node in the left viewer. |
| View in Right Viewer | 2 | Compositing page: shows the selected node in the right viewer. |
| Fit to View | Shift+F | Compositing page: fits all nodes into the node editor. |
| Snap to Grid (toggle) |  | Compositing page: makes dragged nodes snap to a grid. |

## Streamlined Grade (Color page)

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| Add Node > Serial | Alt+S | Color page: adds a serial node after the current node. |
| Add Node > Serial Before | Shift+S | Color page: adds a serial node before the current node. |
| Add Node > Parallel | Alt+P | Color page: adds a parallel node next to the current node. |
| Add Node > Layer | Alt+L | Color page: adds a layer node above the current node. |
| Add Node > Outside | Alt+O | Color page: adds an Outside node after the current node, keyed with the inverse of the current node's key. |
| Add Node > Key Mixer |  | Color page: adds a Key Mixer that combines the keys of several nodes into one key. |
| Add Node > Splitter / Combiner |  | Color page: adds a Splitter and a Combiner after the current node, to grade the red, green and blue channels apart. |
| Add Node > Alpha Output |  | Color page: adds the Alpha Output, whose key becomes the alpha of the clip. |
| Node > Delete Node | Del, Backspace | Color page: deletes the current node. |
| Node > Enable Node | Ctrl+D | Color page: switches the grade of the current node off or on. |
| Node > Create Compound Node |  | Color page: groups the selected nodes into one Compound node. |
| Node > Decompose Compound Node |  | Color page: dissolves the current Compound node into its nodes. |
| Node > Open Compound Node |  | Color page: shows the nodes inside the current Compound node. |
| Node > Close Compound Node |  | Color page: leaves the open Compound node and shows the level above. |
| Copy Grade | Ctrl+C | Color page: copies the grade of the current clip. |
| Paste Grade | Ctrl+V | Color page: pastes the copied grade onto the current clip. |
| Reset > Node Grade | Shift+Home | Color page: resets the grade of the current node. |
| Reset > Clip Grade | Ctrl+Home | Color page: resets the whole grade of the clip. |
| Bypass All Grades (toggle) | Shift+D | Color page: switches all grades of the clip off or on, to compare with the original. |
| Highlight (toggle) | Shift+H | Color page: shows in the viewer what the current node's key selects. |
| Grade the Timeline (toggle) |  | Color page: grades the whole timeline instead of the clip. |
| Stills > Grab | Ctrl+Alt+G | Color page: saves the viewer picture with its grade as a still in the gallery. |
| Stills > Apply |  | Color page: gives the current clip the grade of the selected gallery still. |
| Stills > Append Node Graph |  | Color page: adds the node graph of the selected gallery still after the nodes of the clip (the selected clips). |
| Stills > Wipe (toggle) | Ctrl+W | Color page: splits the viewer to compare with the selected gallery still. |
| Stills > Import |  | Color page: adds a picture or a Kinoklip grade file to the gallery album being shown. |
| Stills > Export |  | Color page: saves the selected gallery still as a picture (PNG, TIFF, JPEG or DPX) with its grade file beside it. |
| Memories > Save > Memory A | Alt+1 | Color page: saves the current grade into gallery memory A. |
| Memories > Save > Memory B | Alt+2 | Color page: saves the current grade into gallery memory B. |
| Memories > Save > Memory C | Alt+3 | Color page: saves the current grade into gallery memory C. |
| Memories > Save > Memory D | Alt+4 | Color page: saves the current grade into gallery memory D. |
| Memories > Save > Memory E | Alt+5 | Color page: saves the current grade into gallery memory E. |
| Memories > Save > Memory F | Alt+6 | Color page: saves the current grade into gallery memory F. |
| Memories > Save > Memory G | Alt+7 | Color page: saves the current grade into gallery memory G. |
| Memories > Save > Memory H | Alt+8 | Color page: saves the current grade into gallery memory H. |
| Memories > Apply > Memory A | Ctrl+1 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory A. |
| Memories > Apply > Memory B | Ctrl+2 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory B. |
| Memories > Apply > Memory C | Ctrl+3 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory C. |
| Memories > Apply > Memory D | Ctrl+4 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory D. |
| Memories > Apply > Memory E | Ctrl+5 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory E. |
| Memories > Apply > Memory F | Ctrl+6 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory F. |
| Memories > Apply > Memory G | Ctrl+7 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory G. |
| Memories > Apply > Memory H | Ctrl+8 | Color page: gives the current clip (the selected clips) the grade saved in gallery memory H. |
| Add / Remove Keyframe |  | Color page: adds or removes a keyframe at the playhead for the current node. |

## Streamlined: commands without a menu entry

| Entry | Shortcut (default Resolve keymap) | What it does |
|---|---|---|
| About Qt |  | Shows which version of the Qt toolkit this build uses. |
| Vim Mode (toggle) |  | Turns Vim mode on or off: with it on, plain keys are Vim commands (NORMAL mode) and i gives you the usual shortcuts back (INSERT mode). Works with any keyboard profile. |
| New Bin | Ctrl+Shift+N | Adds a new bin (folder) to the media pool. |
| New Smart Bin… |  | Adds a smart bin: a bin that fills itself with the clips matching rules you set. |
| Fit Keyframe Editor to Curves |  | Fits the curves of the focused Keyframes or Spline panel to the view. |
| Spline (toggle) |  | Shows or hides the Spline panel of the Compositing page: the curves of the selected nodes' animated parameters, with Smooth, Linear, Step, Ease, Reverse, Time Stretch and Loop. |
| Show Bin List (toggle) |  | Shows or hides the bin list of the media pool. |
| Video Scopes (toggle) | Ctrl+Shift+W | Opens a floating window with scopes of the picture on the viewer. |
| Cut Nodes | Ctrl+X | Compositing page: cuts the selected nodes to the clipboard. |
| Copy Nodes | Ctrl+C | Compositing page: copies the selected nodes. |
| Paste Nodes | Ctrl+V | Compositing page: pastes the copied nodes. |
| Delete Nodes | Del, Backspace | Compositing page: deletes the selected nodes. |
| Select All Nodes | Ctrl+A | Compositing page: selects all nodes. |
| Transcribe |  | Writes down what is said in the selected clips, one after another, for the Transcript panel. |
| Separate Stems (AI)… |  | Makes vocals, drums, bass and the rest of the selected clips as new sound files in the media pool, with an optional local AI model. |
| New Timeline from Script… |  | Builds a timeline in the order of a written script from the transcribed clips: the best take of every line, other takes above it. |
| Select Clips in Timeline |  | Selects the timeline clips that come from the selected media pool clips. |
| Save a Copy to Computer… |  | Saves the original file of media stored in the project file to your computer; the project stays as it is. |
| Video Destination V1 | Alt+1 | Makes video track V1 the destination of source edits. |
| Video Destination V2 | Alt+2 | Makes video track V2 the destination of source edits. |
| Video Destination V3 | Alt+3 | Makes video track V3 the destination of source edits. |
| Video Destination V4 | Alt+4 | Makes video track V4 the destination of source edits. |
| Video Destination V5 | Alt+5 | Makes video track V5 the destination of source edits. |
| Video Destination V6 | Alt+6 | Makes video track V6 the destination of source edits. |
| Video Destination V7 | Alt+7 | Makes video track V7 the destination of source edits. |
| Video Destination V8 | Alt+8 | Makes video track V8 the destination of source edits. |
| Audio Destination A1 | Ctrl+Alt+1 | Makes audio track A1 the destination of source edits. |
| Audio Destination A2 | Ctrl+Alt+2 | Makes audio track A2 the destination of source edits. |
| Audio Destination A3 | Ctrl+Alt+3 | Makes audio track A3 the destination of source edits. |
| Audio Destination A4 | Ctrl+Alt+4 | Makes audio track A4 the destination of source edits. |
| Audio Destination A5 | Ctrl+Alt+5 | Makes audio track A5 the destination of source edits. |
| Audio Destination A6 | Ctrl+Alt+6 | Makes audio track A6 the destination of source edits. |
| Audio Destination A7 | Ctrl+Alt+7 | Makes audio track A7 the destination of source edits. |
| Audio Destination A8 | Ctrl+Alt+8 | Makes audio track A8 the destination of source edits. |
| Toggle Auto Select V1 | Ctrl+1 | Switches auto select on or off for video track V1. |
| Toggle Auto Select V2 | Ctrl+2 | Switches auto select on or off for video track V2. |
| Toggle Auto Select V3 | Ctrl+3 | Switches auto select on or off for video track V3. |
| Toggle Auto Select V4 | Ctrl+4 | Switches auto select on or off for video track V4. |
| Toggle Auto Select V5 | Ctrl+5 | Switches auto select on or off for video track V5. |
| Toggle Auto Select V6 | Ctrl+6 | Switches auto select on or off for video track V6. |
| Toggle Auto Select V7 | Ctrl+7 | Switches auto select on or off for video track V7. |
| Toggle Auto Select V8 | Ctrl+8 | Switches auto select on or off for video track V8. |
| Toggle Auto Select A1 | Ctrl+Shift+1 | Switches auto select on or off for audio track A1. |
| Toggle Auto Select A2 | Ctrl+Shift+2 | Switches auto select on or off for audio track A2. |
| Toggle Auto Select A3 | Ctrl+Shift+3 | Switches auto select on or off for audio track A3. |
| Toggle Auto Select A4 | Ctrl+Shift+4 | Switches auto select on or off for audio track A4. |
| Toggle Auto Select A5 | Ctrl+Shift+5 | Switches auto select on or off for audio track A5. |
| Toggle Auto Select A6 | Ctrl+Shift+6 | Switches auto select on or off for audio track A6. |
| Toggle Auto Select A7 | Ctrl+Shift+7 | Switches auto select on or off for audio track A7. |
| Toggle Auto Select A8 | Ctrl+Shift+8 | Switches auto select on or off for audio track A8. |
