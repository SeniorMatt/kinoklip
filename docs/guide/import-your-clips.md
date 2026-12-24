# Import your clips

Clips go into the **media pool**, on the left of the Edit and Media pages. There are three ways to
bring them in:

- Drag files from your file manager into the media pool, or straight onto the timeline.
- Choose **File > Import > Media** (**Ctrl+I**).
- Copy a file or a screenshot, click in the media pool and press **Ctrl+V**.

Kinoklip reads the usual camera and phone formats, audio files and pictures. A recording with
several audio streams, such as game, microphone and chat, gets one audio clip for each.

To look at a clip without opening it, move the pointer across its thumbnail: the viewer follows.

## Link a bin to a folder

If you keep adding files to one folder (screen recordings, downloads, camera files), link a bin to
it. Right-click the bin, choose **Link to Folder...** and pick the folder. Its media files appear in
the bin, subfolders as bins inside it, and new files arrive by themselves once they are completely
copied.

- Renaming or moving a file inside the folder keeps its clips on the timeline.
- A file you delete from the folder stays in the project and shows as offline.
- A clip you remove from the media pool stays removed until you link the bin again.
- It works one way: Kinoklip never changes anything in your folder.

**Show Folder** opens the folder, **Unlink from Folder** ends the link and keeps the clips.

## Rename a clip

Right-click a clip or bin in the media pool and choose **Rename**, type the new name and press
**Enter**. Only the name in Kinoklip changes, not the file.

## The frame rate question

If your clips have another frame rate than the project, Kinoklip asks whether to change the project
to match. Click **Change**, so the video plays as smoothly as it was filmed. Once there are clips on
the timeline this works differently; see
[Change the frame rate of a timeline](change-the-frame-rate-of-a-timeline.md).

## Camera raw video

Import the folder of a CinemaDNG shot: its numbered .dng files become one clip, with the frame
rate and timecode the camera wrote. A .wav in the folder named like the frames (or like the folder)
is its sound. Single DNG photos import like other pictures. The **Camera Raw** palette of the Color
page, or **Clip Attributes > Camera Raw**, sets how they are developed. While playing, a sequence
is shown at half size; paused and exported frames are full quality.

## Get a clip back out

In a **single file** project the clips are inside the project. To get an original back, right-click
it in the media pool and choose **Save a Copy to Computer...**.

In a **linked** project, a clip whose file was moved shows as offline. See
[Relink files that moved or were renamed](relink-missing-files.md).

## Log footage

Footage filmed in a log profile looks grey until it gets a LUT. Right-click the clip in the media
pool, choose **3D LUT** and pick a `.cube` file. Every use of the clip gets it, before any grading.
**None** takes it away.

Not sure how a clip was filmed? Open the **Metadata** panel and turn on **Show All Metadata** in its
**...** menu. It lists everything the file contains, including the tags only the camera writes.

Next: [Cut and arrange clips](cut-and-arrange-clips.md).

## Gather, move or convert the media

**File > Media Management** puts the media of your project into one folder. Choose the entire
project, some timelines or the clips selected in the media pool, then **Copy**, **Move** or
**Transcode**. **Only Media Used in Timelines** and **Trim Used Media** keep the copy small;
the dialog shows the size before and after. With **Relink the Project to the New Files** the
project uses them from then on. Undo takes a copy or transcode back.

A move cannot be undone and clears the undo history. It removes an original only after its copy
was checked and the project was saved. Files that are read-only, or used by another recent or
library project, are kept.

**Export Project Archive** and **Pack Project** have the same two choices.

## Enlarge a small clip (Super Scale)

A small clip in a bigger timeline looks soft. Right-click it in the Media Pool, choose **Clip
Attributes...** and set **Super Scale (AI)** to **Auto** (or **2x**, **3x**, **4x**). A model on
your computer enlarges the picture; **Sharpness** sets how crisp the edges are. Download the model
once with **Download Model...** below the setting. It is far slower than playing: the clip is scaled
the usual way until a frame is ready, and an export waits for all frames. To prepare a whole clip
beforehand, turn on **Playback > Render Cache**.

## Copy camera cards safely

The **Clone Tool** (the **...** menu of Media Storage on the Media page) copies cards and folders to one or more drives and proves every copy with a checksum.

1. Add the card under **Source** and the drives under **Destination**, then press **Clone**. Nothing that is already there is overwritten.
2. For several cards, fill in the first and press **Add to Queue**, then the next one. **Clone** runs them one after another; select a job to read its result. **Pause** and **Cancel** act on the running job.
3. Turn on **Write ASC MHL history** to get an `ascmhl` folder in every copied folder, the hand-over format of many film sets. **Verify ASC MHL...** reads such a folder again later and names every file that changed or went missing.
