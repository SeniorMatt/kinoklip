# The Color page in detail

This article lists the tools of the Color page. For a first correction, read
[Colour correct a clip](colour-correct-a-clip.md).

## The other fields of Primaries

The other fields of the palette: **Contrast** makes darks darker and brights brighter at the
same time (**Pivot** is the brightness that stays put); **Sat** makes all colours stronger or
weaker (0 is black and white); **Hue** turns every colour round the colour wheel; **Mix**
fades the whole node in and out.

Four more fields help with a flat or harsh picture, all at 0 when nothing is changed:
**Shad** lifts the dark parts (a negative value makes them darker) and **Hi** raises the bright
parts (a negative value pulls bright skies back), both without touching the other end;
**Boost** makes dull colours stronger and leaves strong ones alone (a negative value does the
opposite), which looks more natural than **Sat**; **MD** (midtone detail) adds local contrast
to the middle tones (a negative value softens them).

**Auto** (left of **Wheels** and **Bars**) looks at the picture and sets Lift, Gamma and Gain of
the red, green and blue channels so that the darkest parts become black, the brightest white and
a colour cast in the middle tones goes. It is one undo step, so try it and press **Ctrl+Z** if you
prefer your own result.

The **Log** palette (the last tab) has four other wheels for flat, log-encoded shots:
**Shadow**, **Midtone** and **Highlight** change only that part of the picture and **Offset**
moves everything. **Low Range** and **High Range** set where shadows end and highlights begin.

## Curves

The **Curves** palette shapes brightness more freely: click the line to add a
point and drag it (a gentle "S" adds contrast). Double-click or right-click a point to
remove it. **Pick** (top right of the palette) is an eyedropper: turn it on and click the
picture in the viewer to add the point of that colour, or of that brightness on the Custom
curves, so you only have to drag it. **Soft Clip** (Custom curves) limits the picture between
**Low** and **High**, with **L.Soft** and **H.Soft** rounding the corners. **Sat vs Lum** makes
strong colours brighter or darker.

## Effects on a node

An effect on a node works only where the node does: draw a window or pick colours with the
qualifier, and Glow, a blur or Film Grain stays inside that area.

- Open the **Effects** palette and double-click an effect, or drag it onto a node. You can
  also right-click a node and choose **Add Effect**.
- Each effect has its own switch, reset, move and remove buttons. A node can have several;
  they run from top to bottom.
- The diamond buttons set keyframes. They also show in the node's row of the **Keyframes**
  palette.

## Scopes

Besides the Waveform and Parade, the menu has **Waveform RGB**, a **Vectorscope** (how strong the colours are and which
way they lean), a **Histogram** and the **CIE Chromaticity** scope (every colour of the picture
as a dot on the map of colours the eye can see, with the Rec. 709, DCI-P3 and Rec. 2020
triangles and the D65 white point). **Settings** beside the menu sets the **Scale** of the
numbers (0 - 1023, 0 - 255, percent or 0.0 - 1.0) and the **Gain**, the brightness of the trace. To see two scopes in a separate window on any page, choose
**View > Show Panel in Workspace > Video Scopes** (**Ctrl+Shift+W**).

## Take the grade of an earlier clip

Press **=** to give the current clip the grade of the clip before it, or **-** for the clip
two before.

## Stills, albums and memories

**Gallery stills** keep a grade for later, even after you have changed the clip again:
1. Click the corrected clip, then click **Grab Still** in the Gallery's title bar
   (**Ctrl+Alt+G**). A small picture with the grade appears in the Gallery.
2. Click another clip in the clips strip and middle-click the still (a double-click shows it as
   a wipe in the viewer instead). The clip gets that grade.
3. Right-click a still for more: **Apply Grade to Selected Clips**, **Append Node Graph** (adds
   the still's nodes after the clip's own instead of replacing them), **Display Node Graph**,
   **Match Clip Colors to This Still…** (see
   [Use a LUT](use-a-lut.md#match-a-reference-picture)), **Wipe with This Still** (compare the current clip with the still side by side; drag the line
   in the viewer), **Move to Album**, **Copy to Album**, **Import Still…**, **Export Still…**
   (a PNG, TIFF, JPEG or DPX picture and a `.kkgrade` grade file beside it), **Rename…** and
   **Delete Still**.

The list on the left of the Gallery holds the **albums**: **Stills** (right-click for **New
Album…**, **Rename Album…**, **Delete Album**), **PowerGrade** and **Memories**. Drag stills onto
an album to move them. The **PowerGrade** albums belong to you, not to the project: a still
dropped there is in every project you open. **Memories** A to Z keep a grade each: **Alt+1** to
**Alt+8** save the current grade into A to H, **Ctrl+1** to **Ctrl+8** give it to the clip (or to
the clips selected in the strip); right-click a tile for the same and for I to Z.

Stills and memories are saved with the project; PowerGrade albums are saved with your settings.

## Compare shots

These help to make a scene look like one place:
- **Split Screen** (**View > Split Screen**, **Ctrl+Alt+W**, or **Split** above the viewer; its
  arrow picks the mode). **Selected Clips** shows the clips you selected in the clips strip side
  by side; **Timeline** shows the clip under the playhead and its neighbours in vertical strips,
  so a difference in colour shows as a hard edge. Click a picture to grade that clip.
- **Lightbox** (**View > Lightbox**, **Ctrl+Alt+L**) fills the viewer with a grid of every
  clip's graded picture. Click a clip to go to it, double-click to go back to the viewer. The
  options choose the thumbnail size and whether clip labels and grade information show.
- **Output Blanking** (**Timeline > Output Blanking**) puts black bars over the picture for a
  wider look such as 2.39 or 2.35. It is part of the timeline: the viewers and every export show
  the bars, and **Off** takes them away again.

## Shot Match

Makes other clips look like one you are happy with. In the clips strip, **Ctrl-** or
**Shift-click** the clips that should change, then right-click the clip they should look like and
choose **Shot Match to This Clip**. Kinoklip looks at several frames of each clip and gives every
selected one a new node called **Shot Match** with ordinary Lift, Gamma, Gain and Saturation
values: fine-tune them, bypass the node or delete it like any other. One **Undo** takes back all
of them; matching again replaces the node.

It compares brightness, contrast, the colour of the grey parts of the picture and how colourful
it is. Black bars, pure black and white and very saturated spots are ignored, and the correction
is limited on purpose. White balance is only judged when both clips show something close to grey,
so a forest next to a face does not turn the face green. Shots of very different places may still
need your eye.

## Camera Raw

For camera RAW clips. Set **Decode using** to **Clip** to change white balance (as shot, a preset,
or temperature and tint), exposure, highlights, shadows, highlight recovery and sharpness (off
until you raise it). **Decode quality** chooses full or half size; export is always full size for
a sequence. Changes go to every clip of the same file, and to the raw clips selected in the clips
strip. With **Highlight recovery** on, what is brighter than white can still be brought back by the
grade.

## Color Match with a colour chart

If you filmed a **ColorChecker Classic** (24 patches), open the **Color Match** palette. A grid
appears over the viewer: drag its four corners onto the chart, the orange corner on the dark skin
patch. Choose the **Source** gamma of your footage and the **Target** gamma, then press **Match**.
Each patch shows its published colour with the measured and corrected colour below it, and the
error before and after (Delta E 2000, smaller is better). The correction goes into a **Color
Match** node; copy it to the other clips filmed in the same light. The published values are
X-Rite's for charts made after November 2014.

## Groups

Right-click clips in the strip and choose **Groups > Add into a New Group**. A grouped clip shows
its group's number on the thumbnail, and two more graphs appear above the viewer: **Pre-Clip**
and **Post-Clip**. What you grade there applies to every clip of the group, in this order: Group
Pre-Clip, the clip's own grade, Group Post-Clip, then the Timeline grade. Balance each clip in its
own graph and put the look in Post-Clip. The same menu assigns, removes, renames and dissolves;
**Show** limits the strip to one group.

## Remote versions

Right-click a clip in the strip and choose **Use Remote Version** to share one grade between all
clips of the same media that have it switched on (marked **R**): change one and the others follow.
Switch it off to get the clip's own grade back. Clips on locked tracks are not changed.
