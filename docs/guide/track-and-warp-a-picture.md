# Track a moving thing and warp the picture

You will make a graphic or a clip follow something that moves in the footage, pin a graphic to a
bending surface, and bend a picture by hand. The effects are in the **Effects** library, folders
**Transform** (Match Move, Surface Tracker) and **Warp** (Warper), and work like the effects with
the same names in DaVinci Resolve.

## Make a graphic follow a moving thing (Match Move)

1. Put the footage on a video track and the graphic (a title, a picture, a solid) on the track
   above it. Place the graphic where it should sit at one frame of your choice.
2. Move the playhead to that frame and add **Match Move** to the graphic (Effects tab of the
   Inspector, **Add Effect**, **Transform**).
3. Set **Track** to **Footage Below**. Put the **Region** on the thing to follow: **Region X** and
   **Region Y** are its centre in percent of the picture (50 and 50 is the middle), **Region Size**
   its width. Choose a corner or an edge with some detail, not a flat colour.
4. Click **Track Forward** to follow it from the playhead to the end of the clip, and **Track
   Backward** to follow it to the start. A progress bar shows; you can keep editing, and
   **Cancel** stops with the clip unchanged.
5. Play the clip. The graphic stays where you put it at the playhead frame and moves with the
   thing from there.

Other settings:

- **Tracking**: **Position** follows one point. **Position, Scale and Rotation** follows a square
  region and also turns and enlarges the graphic when the thing does.
- **Direction**: **Follow the Track** moves the clip with the thing. **Hold the Track in Place**
  does the opposite, so the thing stays still and the picture moves around it (set **Track** to
  **This Clip** to steady a clip on a feature).
- **Strength** is how much of the movement is used. **Offset X** and **Offset Y** shift the clip
  away from the thing, and can be animated.

If you change **Track**, **Tracking** or the region after tracking, the old track is not used and
the effect says **Track again**. The other settings change the picture at once. **Clear Track**
throws the track away. The track is saved in the project with the clip and follows it when you
trim, split or change its speed, but if you move the graphic against the footage, track again.

## Make a mask follow a moving thing (Follow Subject)

A mask you drew once can follow the thing under it by itself, without adding Match Move first.

1. Put the playhead on a frame where the mask sits right over the thing (a face, a car, a sign).
2. In the Inspector's Video tab open the mask and press **Track** in its **Follow Subject** row.
3. The area under the mask is followed from the playhead to the end of the clip, then back to its
   start. A status line counts the frames; **Cancel** stops, and the mask keeps the keys found so
   far.
   On the Compositing page, select a mask node and press **Track** in its **Follow Subject** row.
4. The mask's position, scale and rotation now have a key on every frame, one undo step. It stays
   where you put it at the playhead frame, and you can still move, key or delete the keys by hand.

Choose a thing with some detail on it; a flat colour cannot be followed. The clip is tracked
without its masks. From the command line: `kinoklip mask follow --clip 3 --mask 7 --at 00:00:02:00` (add `--perspective` or
`--keep-keys`).
Tick **3D** when the surface turns away from the camera: the points of the shape then move in
perspective (a rectangle or ellipse becomes a Bezier shape). Tick **Keep Keys** if you have already
animated the mask by hand and want the track added to that.
To follow with a different track (a Match Move you made on purpose), use the **Follow Track**
row under it instead.

## Pin a graphic to a bending surface, or bend the picture (Surface Tracker)

Use **Surface Tracker** when the thing moves and also bends or turns, like a flag, a sheet of
paper or a screen filmed at an angle.

1. Add **Surface Tracker** (**Transform** folder) to the clip, set **Track** (**Footage Below** for
   a graphic above the footage), move the playhead to the frame where the graphic should sit.
2. Cover the surface with the region (**Region X**, **Y**, **Width**, **Height**). **Grid Density**
   is how many points follow the surface on each side: more points follow a stronger bend.
3. Click **Track Forward** and **Track Backward**, as with Match Move.
4. **Apply** chooses the result: **Pin to the Surface** moves the graphic with the surface, and
   **Warp with the Surface** bends the clip's own picture the way the surface bends. **Smoothing**
   calms jumpy points.

Like Match Move, the track is stored with the clip and a change of region, grid or source needs a
new track.

## Bend a picture by hand (Warper)

Add **Warper** (**Warp** folder). It lays a grid of points over the picture: **Columns** and
**Rows** set how many (3 by 3 to start, up to 4 by 4). Each point has **Point row, column X** and
**Y**, how many pixels it moves right and down (row 1 is the top row). The picture bends smoothly
with the points, and the edge of the grid holds the picture there. Every point can be animated
with keyframes, so a mouth, a flag or a logo can be made to ripple and sway.

## Bend a picture with the Puppet node

Add a **Puppet** node (Warp folder) after the picture. Click on the picture in the viewer to put
pins, for example on the feet, the body and a hand, then drag them: the picture bends between the
pins and stays in shape. The knob above the selected pin turns it, and Delete removes it. To
animate, press **Key Pins** in the Inspector, move the playhead and drag. With a transparent
picture the mesh follows its outline.

## Track a surface inside a shape

Add a **Planar Tracker**, press **Draw Shape** and click around a flat area; Enter closes the
shape. Put the four corners where a picture should sit, then press **Analyze Clip**. If something
passes in front, draw a second shape around it: the layer in front is left out of the ones behind.
Turn on **Show Grid** to check that the surface sticks, and drag a corner where it drifts. Choose
**Corner Pin**, **Stabilised View** or **Shape Mask** as Output.

To change a shape afterwards, press on its outline to add a point, and drag points where they
belong. Shift-click or drag a box to select several; they move together, and **Delete** removes
them. What was already tracked stays, and new points move with it.
