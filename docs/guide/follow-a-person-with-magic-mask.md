# Grade a person or object with Magic Mask

Magic Mask outlines a person or object that you click on and follows it through the clip, so a
node can change only that subject: brighten a face, darken the background (Invert), make one
jacket pop. It is an **optional AI** tool: the model runs on your computer, is downloaded only
when you ask, and nothing is sent anywhere.

## 1. Get the models once

Open the **Magic Mask** palette on the Color page (the last icon of the middle palette bar) and
press **Download Models...**, or use Preferences > System > AI Models. **SAM 2.1** is downloaded
(about 83 MB, Apache-2.0). It remembers the subject from frame to frame, so it holds on when the
background has similar colours and finds it again after something passed in front. The smaller
MobileSAM from earlier versions (Preferences) still works without it.

## 2. Outline the subject

1. Move the playhead to a frame where the subject is clearly visible.
2. Press **Add Point** and click on the subject in the viewer. Add more points on parts that are
   missing. Press **Remove Point** and click on anything the outline wrongly includes.
3. For a whole person a box is often better: press **Draw Box** and drag a rectangle around them.

The outline is made on that frame and the node is limited to it. Show it with the **Highlight**
button above the viewer.

## 3. Follow it through the clip

Press **Track Forward** (to the end of the clip) or **Track Reverse** (to the start). The mask is
made frame by frame; **Stop** ends the run and keeps what is done. Tracking stops by itself when
the subject leaves the picture. To correct one frame, move there, add a point or a box and track
on from it.

## 4. Shape and use it

- **Refine Edges** gives hair and fur softer edges. It applies to the frames you outline or
  track afterwards, and works best with the Background Removal model downloaded.
- **Invert** limits the node to everything except the subject.
- **Edge Softness** softens the edge.
- Grade as usual in the node (Primaries, Curves, Blur): the mask works like a power window.
- **Clear Mask** removes the mask of the node.

The mask pictures are kept in Kinoklip's cache folder, so they are still there when you reopen
the project on the same computer.
