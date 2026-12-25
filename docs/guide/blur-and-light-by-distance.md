# Focus, light and select by distance

You will blur the background of a shot and move the focus, add a light, or grade only what is
near. All of this uses a **depth map**: an AI model estimates how far away every point of the
picture is. It is optional. Without the model these tools change nothing.

## What you need

- A clip. Pictures with a clear front and back (a person in a room, a street) work best.
- The model **Depth Anything V2 Small** (Apache-2.0), about 95 MB, downloaded once.

## Is it private?

Yes. The model is downloaded only when you press Download, and then runs entirely on your
computer. Nothing is uploaded. You can delete it in **Preferences > System > AI Models**.

## Rack Focus

1. Open the **Effects** library, **Video Effects > Blur**, and drag **Rack Focus** onto the clip.
2. In the **Inspector**, press **Download Model...** if it is not there yet.
3. Press **Pick Focus in Viewer** and click what should be sharp.
4. **Depth of Field** says how much around that distance stays sharp, **Blur** how soft the rest
   gets. **Aperture** and **Highlights** shape the bright spots.
5. To move the focus from one person to another, add a keyframe to **Focus Distance**, go to a
   later frame and pick again.

## Relight

Drag **Relight** (Video Effects > Light) onto the clip. **Position X** and **Position Y** move
the light, **Light Distance** brings it in front of the picture or pushes it behind the nearest
things, **Relief** says how strongly shapes catch it. All of them can be animated.

## Depth Map

**Depth Map** (Video Effects > Key) shows the estimate: white is near. **Output > Keep the
Range** cuts away everything outside **Near Limit** and **Far Limit** (0 is nearest, 100
farthest), so you can put titles behind a person. **Mask of the Range** shows what is kept.

## Grade only the front or the back

On the **Color** page open the **Magic Mask** palette, tick **Depth Range** and set the limits.
The current node then corrects only what lies between them. **Invert Depth** corrects the rest.

## Tips

- The first time a frame is shown it may look unprocessed for a moment. **Process Whole Clip**
  prepares the clip in the background; an export always waits.
- If the result flickers, raise **Steady over Time**.
- The depth is taken from the clip's own file, so effects that flip or move the picture before
  these ones will not line up with it. Put them after.
