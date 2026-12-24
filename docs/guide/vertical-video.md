# Make a vertical video for Shorts, Reels and TikTok

You will make an upright video in the 9:16 format that YouTube Shorts, Instagram Reels and
TikTok use: 1080 pixels wide and 1920 pixels high. Two settings matter, and people often change
only one of them:

- the **timeline resolution**: the shape of the picture you edit in, and
- the **render resolution** on the Deliver page: the size of the file you export.

Both must be 1080 x 1920.

## 1. Make the timeline vertical

Best do this at the start, before you edit.

1. Choose **File > Project Settings** (**Shift+9**).
2. In **Master Settings**, set **Timeline resolution** to **1080 x 1920 Vertical HD**.

3. Click **Save**. The viewer now shows a tall, narrow picture.

For a bigger picture, click **Expand View** at the right end of the timeline's tool bar (also in
**Workspace > Show Panel in Workspace**, or the **Viewer** menu in the Streamlined menus). The timeline viewer then takes the full height of the page, with the
timeline beside it. **Shrink View**, the same button, puts it back above the timeline.

## 2. Fill the frame

Most clips are filmed in landscape. In a vertical timeline Kinoklip shows the whole of such a
clip, so it appears as a small strip in the middle with black above and below. To fill the
frame:

1. Click the clip on the timeline.
2. On the **Video** tab of the **Inspector**, under **Transform**, raise **Zoom X** until the
   picture fills the height. For a 16:9 clip that is about **3.16**.
3. The sides are now cut off. Change **Position X** to choose which part of the picture is
   seen, for example to keep the person in the middle.

Clips filmed upright on a phone already fill the frame; leave their **Zoom X** at **1.00**.

If the subject moves from one side to the other during the clip, animate **Position X** with
keyframes; see [Animate with keyframes](keyframe-animation.md).

## Let Smart Reframe do it

Kinoklip can fill the frame and move the picture for you.

1. Select one or more video clips on the timeline.
2. Choose **Clip > Smart Reframe...** (also in the clip's right-click menu, and under
   **Transform** in the **Inspector**).
3. Leave **Object of Interest** on **Auto**, or choose **Reference Point**, put the playhead on
   the clip and drag a box around the subject on the viewer.
4. **Calm camera** sets how much the picture moves: higher is steadier.
5. Click **Reframe**.

The result is ordinary **Position** keyframes, so you can move or delete any of them, and one
**Undo** takes it all back.

Auto is simple. It looks for movement, strong colours, skin tones and the middle of the
picture, and does not know what a thing is, so check the result. If you want it to recognise
people and animals, tick **Find people and animals with AI**: Kinoklip asks before it downloads
the model (YOLOX-Tiny, about 20 MB), which runs on your computer.

To keep the landscape version too, choose **File > New Reframed Timeline...** (**Timeline >
Timelines > New Reframed Copy...** in the Streamlined menus), pick 9:16, 1:1, 4:5 or your own size,
and click **Create**. Every video clip of the copy is reframed and titles are made to fit.

## 3. Export it upright

1. Go to the **Deliver** page (**Shift+8**) and choose a preset, for example **YouTube 1080p**.
2. On the **Video** tab, set **Resolution** to **Match timeline (1080 x 1920)**. The
   YouTube preset sets 1920 x 1080 (landscape), which would put your upright video into a wide
   frame with black bars at the sides.

3. Enter a file name, click **Add to Render Queue** and then **Render All**.

## Tips

- **Titles and captions:** keep text away from the top and bottom edges and from the right
  side; the apps put their buttons and the video's description there.
- **A vertical and a landscape version of the same video:** keep the project landscape and make
  a second timeline (**File > New Timeline**, **Ctrl+N**) for the vertical version. Right-click
  its tab, choose **Timeline Settings**, untick **Use project settings** and enter 1080 x 1920.
  Copy the clips into it and reframe them there.
- **See the vertical frame on a landscape timeline:** **View > Viewer Overlays > Safe
  Area > 9:16 (Vertical Video)** draws the upright area over the viewer.

## If something goes wrong

- **The exported video is landscape with black bars at the sides.** The render **Resolution**
  was still 1920 x 1080; set it to **Match timeline** and render again.
- **The picture is small with black bars above and below.** Raise **Zoom X** of the clip (step 2).
- **The picture looks blurry after zooming.** Zooming enlarges the pixels. Footage filmed in
  4K, or filmed upright, stays sharp.
