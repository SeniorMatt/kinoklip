# Export a video for YouTube

You will turn your finished timeline into an MP4 file that YouTube accepts and plays in good
quality. Kinoklip does not upload the video for you: you upload the file on the YouTube website
afterwards.

## Steps

1. Save your project (**Ctrl+S**).
2. Click **Deliver** at the bottom of the window (1), or press **Shift+8**.

   ![The Deliver page: the page button, and the file name and location](images/export-for-youtube/1-deliver-page.png)

3. In **Render Settings** at the top left, open the **Preset** list and choose **YouTube
   1080p**. It sets everything YouTube needs: an MP4 file with H.264 video at 1920 x 1080 and AAC
   sound. If your footage is 4K, choose **YouTube 4K** instead.
4. Type a **Filename** (2), and next to **Location** click **Browse** to choose the folder for
   the file.
5. Near the bottom of Render Settings, next to **Render**, choose:
   - **Entire Timeline** to export everything, or
   - **In/Out Range** to export only the part between your in and out marks. You set those on
     the Edit page: move the playhead and press **I** for the start and **O** for the end.
6. Click **Add to Render Queue**. Your export appears as a job in the **Render Queue** on
   the right.
7. Click **Render All**.

8. Wait until the job says it is done. The bar shows how far it is and how long it still takes.
   Click the folder button on the job to open the folder with your video.
9. Upload the file on YouTube (on the YouTube website: **Create > Upload video**).

## Tips

- **You can keep working while it renders.** The job takes a copy of the timeline when you add
  it, so later changes do not end up in this export.
- **Hardware encoding** makes exports faster on many computers. **Encoder** on the Video tab is
  set to **Auto (hardware if available)**, so Kinoklip uses your graphics chip when it can.
- **Better quality or a smaller file:** on the **Video** tab, **Quality** sets how good the
  picture is. **High** is a good choice for YouTube; **Best** gives a bigger file.
  The number beside it is the CRF that other programs use: lower is better and bigger. Type your
  own number and the level says **Custom**.
- **Frame rate:** the video is exported at the frame rate of your timeline. To change it, use
  **File > Project Settings** (**Shift+9**) before you start editing.
- **Only the sound:** the **Audio MP3** or **Audio WAV** presets export just the audio.

## Advanced encoder settings

With **H.264** or **H.265** chosen, tick **Advanced encoder settings** on the Video tab. There you
pick the x264 / x265 preset (ultrafast to placebo), tune, profile and level, a maximum bit rate
and buffer, two passes, and **Extra parameters** written as `key=value:key=value`. The **Quality**
number of the simple settings is the CRF. A profile with 10 in its name writes 10-bit pictures. If
the encoder refuses a value, a message under the fields says why, and the render does not start.
These settings are saved in render presets and always use the software encoder.

## One file for every clip

To get each clip of the timeline as its own video file (for a client, or to import them in
another program), choose **Individual clips** next to **Render** on the Deliver page, instead of
**Single clip**.

- The files go to the **Location** folder. The **Filename** box is not used: **Filename uses**
  picks the names, **Clip name**, **Source name** (the name of the media file) or **Number +
  clip name** (001_, 002_ ... in timeline order). Two clips with the same name get _2, _3.
- **Handles** adds that many extra frames before and after every clip, so the editor who gets
  the files can still adjust the cuts. The extra frames show what the timeline has around the
  clip, and stop at the start and end of the timeline.
- Where clips lie over each other, the one on top is the clip. Gaps give no file.
- **In/Out Range** works too: only clips inside it are rendered, cut at its edges.
- **Add to Render Queue** adds one job for every clip, so the queue shows how far each clip is.

## Chapters and file names

- Put a marker (**M**) where each part starts and name it, then tick **Chapters from markers** on
  the **File** tab. The video gets one chapter per marker; a "Start" chapter covers the time
  before the first one. For YouTube, also write the times into the description.
- The **Filename** can contain `%{Project}`, `%{Timeline}`, `%{Date}` and `%{Time}`; they are
  filled in when the job is added to the queue.

## Fix a mistake during a long render

Press **Pause** on the job, fix the timeline, then press **Go Back…** on the job (or **Continue
from the first change**). Only the part after that point is rendered again. **Stop** keeps what is
rendered too, until you remove the job. This works for H.264 and H.265 movie files.

## Render on another computer

If you have a second computer that you can reach with SSH without typing a password, and
Kinoklip is installed on it, a job can render there while you keep working here.

1. Under the render queue, open **Render on** and choose **Set Up Computers...**. Add the computer and press **Test Connection**.
2. Choose it under **Render on**, then press **Add to Render Queue** and **Render All**.

The project and the media it uses are sent over, the finished file comes back to the place you
chose, and the copy on the other computer is removed. Fonts, LUTs and plugins travel only as far
as a single-file project takes them: install the plugins you use on both computers.

## If something goes wrong

- **"Nothing to render: the timeline is empty."** Put some clips on the timeline first, on the
  Edit page.
- **"... already exists. Overwrite it when the job renders?"** A file with that name is already
  in the folder. Click **No** and change the **Filename**, or **Yes** to replace the old file.
- **The video is too short or too long.** Check **Render**: with **In/Out Range** only the
  marked part is exported. Choose **Entire Timeline** to export everything.
- **The export failed.** The job shows the reason. Often the folder cannot be written to, or
  the disk is full: choose another **Location** and add the job again. (If a hardware encoder
  fails, Kinoklip already switches to the normal software encoder by itself.)

## Timecode or a logo in the picture

**View > Data Burn-In…** draws the timecode, clip name, date, your own text or a logo over the picture, for the whole project or one clip. It shows in the viewer and in the export; untick **Data burn-in as in the project** on the Deliver page to export without it.
