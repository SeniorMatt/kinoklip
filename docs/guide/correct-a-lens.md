# Correct a lens: bent lines, dark corners, colour fringes

You will straighten the bent lines of a wide lens or an action camera, brighten dark corners and
remove the coloured edges a lens leaves. There are two ways: one slider, or a profile of your
camera and lens.

## One slider

1. Click the clip on the timeline and open the **Video** tab of the Inspector.
2. Find the **Lens Correction** section, below **Stabilization**.
3. Drag **Distortion** to the right until lines that bow outwards are straight, or to the left
   for lines that bow inwards. The picture is zoomed so that no empty borders show.

## A profile of the lens

1. Add the **Lens Correction** effect to the clip (**Effects** library, folder **Distort**).
2. Kinoklip fills in the camera and lens if the file names them. If it does not, click the button
   next to **Camera** or **Lens** and type part of the name. A camera with a built-in lens, like a
   GoPro or a drone, brings its lens with it.
3. Set **Focal Length** to the one you filmed with. **Aperture** and **Focus Distance** change only
   the correction of the dark corners. 0 means the shortest focal length, the widest aperture and
   a far subject.
4. **Distortion**, **Vignetting** and **Chromatic Aberration** set how much of each is corrected.

**Straighten Fisheye** turns the round picture of a fisheye lens into one with straight lines.
**Auto Scale** zooms so that no empty borders show; **Scale** zooms on top of that.

**Direction > Add Lens Distortion** does the opposite: it bends a clean picture, a title or a
drawing the way the lens would, so that it fits on footage that was not corrected.

The profiles come from the [lensfun](https://lensfun.github.io/) project (CC BY-SA 3.0). Not every
camera and lens has one, and not every profile holds all three corrections.
