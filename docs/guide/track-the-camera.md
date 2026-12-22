# Track the camera and put 3D text into a shot

The **Camera Tracker** works out how the camera moved while you filmed, so that 3D text and
pictures can stand in the scene and stay there. It is a node on the Compositing page.

## Film a shot that can be tracked

- Move the camera: walk sideways or around something, so that near and far things slide past
  each other. A tripod pan works too, but then there is no depth.
- Keep the picture sharp and textured, and do not zoom.

## Track and solve

1. Select the clip and open the **Compositing** page.
2. Select **MediaIn1** and add **Camera Tracker** (in the node list, **Transform**).
3. In the Inspector, set **Film Gate** and **Focal Length** to your camera's if you know them.
4. Click **Auto Track**. Points appear all over the picture.
5. Click **Solve**. The Inspector says how good the result is: good, usable or poor, with the
   average error in pixels.

If people or cars move in the shot, draw a mask around them and connect it to the
**Exclude Mask** input before tracking.

## Clean up and lay out the floor

- Points are green, yellow or red by their error. Click one or drag a box to select, and press
  **Delete** to remove it; then solve again.
- Select three or more points on the floor and click **Ground Plane**.
- **Set Origin** puts the centre of the scene on the selected points. With two points selected,
  type their real distance and click **Set Scale**.

## Add your text

1. Click **Export**. You get an animated **Camera3D**, the points as **Point Cloud 3D**, a
   **Merge3D** and a **Renderer3D** over the footage.
2. Add a **Text3D** and connect it to the free input of the **Merge3D**.
3. Move it with **Translate** and **Size**. It stays where you put it while the camera moves.

## If something is wrong

- **The camera moves too little**: there is not enough parallax. Film while walking sideways.
- **Not enough points**: raise **Features** or lower **Minimum Track Length**.
- **Poor solve**: delete the red points and solve again, or turn on **Refine Lens Distortion**
  for a wide lens.
- If you change the clip's speed after tracking, track it again.
