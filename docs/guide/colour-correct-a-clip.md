# Colour correct a clip

A shot that came out too dark, too blue or too yellow can be fixed on the **Color** page.

## Open the Color page

1. On the Edit page, put the playhead over the clip.
2. Click **Color** at the bottom of the window (**Shift+6**).

![The Color page with its parts numbered](images/colour-correct-a-clip/1-color-page.png)

The page works on the clip under the playhead, shown in the **viewer** (3). Its corrections are
called a **grade** and live in the **Nodes** panel (4). To go to another clip, click it in the
**clips strip** (5). The tools are in the **palettes** (6) at the bottom, and the **scopes** (7)
measure the picture. The **Gallery** (2) keeps grades for later.

## Fix the brightness

The **Primaries** palette has four colour wheels. Each wheel has a ring with a dot in the
middle (for colour) and a bar under the ring (for brightness):

- **Lift** (1) changes the dark parts of the picture (shadows);
- **Gamma** (2) changes the middle tones (faces, walls, most of a normal picture);
- **Gain** (3) changes the bright parts (highlights, the sky);
- **Offset** moves everything at once.

![The Primaries palette: the Lift, Gamma and Gain wheels and the Temp and Tint fields](images/colour-correct-a-clip/2-primaries.png)

To make a dark clip brighter:

1. Click **Primaries** in the bar above the palettes (it is shown when the page opens).
2. Drag the bar under **Gain** to the right until the brightest parts look bright but not
   washed out. Drag it to the left to make them darker.
3. If the picture now looks flat, drag the bar under **Lift** a little to the left so the
   darkest parts are black again.
4. Drag the bar under **Gamma** to brighten or darken the middle tones, for example faces.

Small changes go a long way. Hold **Shift** while you drag for fine control. To type a value
instead, double-click one of the numbers under a wheel (Y is brightness, R, G and B are the
colours). **Double-click a wheel** to set it back to neutral; double-click the bar under it to
reset only the brightness.

## Fix the colour (white balance)

A picture that looks too blue (often indoors or in the shade) or too orange (light bulbs) has
a **colour cast**. Things that should be white or grey show the cast best.

1. Find **Temp** (4) above the wheels. Drag the number to the right to make the picture warmer
   (more orange, less blue), to the left to make it cooler.
2. If the picture still looks a little green or pink, drag **Tint** (5): to the right takes
   green out (adds magenta), to the left adds green.
3. For a finer fix, drag the dot in the middle of a wheel towards the colour you want more
   of. It moves the colour of that part of the picture without changing its brightness: drag
   the **Gain** dot away from blue if only the bright parts are blue, the **Lift** dot if only
   the shadows are.

Look at something that should be neutral, such as a white wall, a grey road or a white shirt:
when it looks neutral, the cast is gone.

## Bring back the highlights of an EXR render

An EXR file from Blender or another 3D program can hold light brighter than white.
To get it back, lower **Exposure** (Effects, Color folder) or the **Gain** wheel on the
Color page: each stop down halves the light, and detail appears where the picture was
plain white. Put Exposure before other colour effects, because most of them cut the
highlights off. The export is still a normal (SDR) video.

## Read the waveform

The eye gets used to a colour cast within seconds, and every monitor shows colours a little
differently. The **scopes** at the bottom right measure the picture instead.

The **Waveform** draws the picture from left to right as it is in the viewer, but upwards it
shows brightness: the bottom line (0) is black, the top line (1023) is pure white.

- **Too dark:** the trace sits low and nothing comes near the top. Raise **Gain**.
- **Too bright, or "clipped":** the trace is pressed flat against the top line. The detail
  there is lost; lower **Gain**.
- **Grey and flat:** the trace sits in a narrow band in the middle. Lower **Lift** and raise
  **Gain**, or raise **Contrast**.

A normal picture has its darkest parts near the bottom and its brightest parts somewhat below
the top.

To check the colour, choose **Parade** in the menu at the top of the scope. It shows the red,
green and blue parts of the picture side by side. Where the picture shows something white or
grey, the three should be at the same height; if the blue one is higher, the picture is too
blue there.

## Compare with the original

Click **Bypass** above the viewer (**Shift+D**) to see the clip without its grade; click it
again to see the grade. The bar above the picture says "grades bypassed" while it is on.
Bypass only changes what the viewers show: the export always has the grades.

To switch off just one node, select it in the Nodes panel and press **Ctrl+D** (press it again
to switch it back on).

## Give other clips the same correction

Clips from the same camera and place usually need the same fix. There are two ways to copy
it.

**Copy and paste:**
1. In the clips strip, click the corrected clip and press **Ctrl+C**.
2. Click the clip that should get the same correction. To give it to several clips at
   once, hold **Ctrl** and click each of them.
3. Press **Ctrl+V**.

**Middle-click:** click the clip that should get the correction, then click the corrected clip
with the **middle mouse button** (the mouse wheel). The selected clips get its grade.

## Tips

- **Start over:** **Color > Reset Node Grade** resets the selected node, **Color > Reset Clip
  Grade** removes the whole grade.
- **One look for the whole video:** click **Timeline** above the viewer to grade everything at once,
  after the clips' own grades. Click **Clip** to go back.
- **One part of the picture only:** see
  [Change the colour of one object](change-the-colour-of-one-object.md).
- **A ready-made look:** see [Use a LUT](use-a-lut.md).
- **Everything else on the page:** see [The Color page in detail](color-page-in-detail.md).

## If something goes wrong

- **The viewer says "No clip under the playhead".** Move the playhead over a clip: click in the
  small timeline under the clips strip, or click a clip in the strip.
- **The wrong clip changes.** The Color page corrects the clip with the frame around it in the
  clips strip, which is the top clip under the playhead. A title or a picture-in-picture on a
  higher track is graded instead of the clip under it; click the clip you want in the strip.
- **Keys such as Ctrl+C or Ctrl+D do nothing.** Click an empty part of the Color page first,
  outside the number fields: while a field is being typed in, it keeps the keys.
- **The colours look right in Kinoklip but different on another screen.** Trust the scopes more
  than your eyes, and check on a second screen or a phone before exporting.
