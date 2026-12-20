# Put text over a clip on the Compositing page

The **Compositing** page builds the picture of one clip from
**nodes**: small boxes that each do one thing (show the clip, write a text, blur, key out green,
combine two pictures) and that are joined by lines. It is the place for effects that need
several layers inside one clip. As a first step, you will put a text over a clip.

For a simple title over several clips, the Text title on the Edit page is quicker; see
[Add a title](add-a-title.md).

## Open the clip on the Compositing page

1. On the Edit page, click the clip on the timeline.
2. Click **Compositing** in the page bar at the bottom of the window (**Shift+5**). You can
   also right-click the clip and choose **Open in Compositing Page**.

The page has:
- two **viewers** at the top; the right one shows the finished picture;
- the **node editor** at the bottom, with a row of buttons above it;
- the **Inspector** on the right, with the settings of the selected node.

At first the node editor shows two nodes joined by a line: **MediaIn1** (the clip's own picture)
and **MediaOut1** (what comes out of the clip). Nothing has changed yet.

## Add the text

1. Click **MediaOut1** in the node editor to select it.
2. Click **Text** in the row of buttons above the node editor. Kinoklip adds two nodes:
   **Text1**, which draws the text, and **Merge1**, which puts it over the clip's picture.

3. **Text1** is selected. In the Inspector, type your text into **Text**.
4. Change **Font**, **Size**, **Color**, **Outline Width** and **Drop Shadow** to taste.
5. To move the text, drag it in the right viewer, or change **Center X** and **Center Y**
   in the Inspector (0.5 and 0.5 is the middle of the picture).

More ways to set the text: **Layout** chooses how it is placed. **Frame** wraps it inside a box (Frame
Width and Height, with Justify and Vertical Justify), **Circle** sets it around a circle (Circle Radius, and Circle
Angle for where it starts), and **Path** lets it run along a curve that you draw in the viewer: drag the points,
drag a handle to bend the curve, double-click a point to make it smooth or sharp, double-click the curve to add a
point, and press **Delete** to remove the selected point. **Position on Path** slides the text along the curve (give
it keyframes and the text travels). **Tracking**, **Line Spacing** and **Kerning** (a list of numbers, one for each
character) change the spacing. **Element 2** to **Element 4** add more fills or outlines behind the text, with
their own colour, opacity and offset. The **Follower** values (Offset, Size, Angle, Opacity) move every character;
give one of them keyframes and set **Follower Delay**, and the animation runs through the letters one after
another. **Write On Start** and **Write On End** show only part of the text.

Go back to the **Edit** page (**Shift+4**): the clip now shows the text there too, during
playback and in the export. A small node mark on the clip in the timeline shows that it has a
composition.

To learn the other nodes and tools, see [The Compositing page in detail](compositing-page-in-detail.md).

## Tips

- **Fade the text in:** select **Merge1** and keyframe its **Blend** (0 at the start, 1 a
  second later) with the diamond in the Inspector; see [Animate with keyframes](keyframe-animation.md).
- **Green screen in one clip:** select **MediaIn1** and click **Chroma Key**, then click
  **Background**. The new Merge puts the background in front of the keyed picture; select the
  Merge and press **Ctrl+T** to swap its inputs, so the background is behind. This does what
  [Remove a green screen](remove-a-green-screen.md) does with two tracks, inside one clip.
- **A logo picture:** import the logo into the media pool first. Click **Media Pool** in the
  bar at the top of the page and drag the logo onto the node editor: a new **MediaIn2** node
  reads it. Select **MediaOut1** and click **Merge**, then drag from the output of
  **MediaIn2** to the foreground input of **Merge1** (foreground links are green). A shortcut: drag from the output of **MediaIn2** and drop it on the output of **MediaIn1**; a Merge appears with **MediaIn1** as the background and **MediaIn2** as the foreground, and whatever read **MediaIn1** now reads the Merge. Select
  **Merge1** and lower its **Size** and change **Center X** / **Center Y** to put the logo in a
  corner. To read another picture into a MediaIn node, select it and choose the item under
  **Source** in the Inspector (**This clip** goes back to the clip's own picture).
- **Start over:** on the Edit page, select the clip and choose **Clip > Reset Composition**.

## If something goes wrong

- **The page says "Select a clip on the Edit page".** Go back to the Edit page, click a clip on
  a video track (or put the playhead over one) and switch to the Compositing page again.
- **The text does not show in the right viewer.** The right viewer must show **MediaOut1**
  (its name is in the viewer's title). Select **MediaOut1** and press **2**.
- **Keys like Delete or Ctrl+C do nothing.** Click into the node editor first; its keys only
  work while it has the focus.
