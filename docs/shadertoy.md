# Use Shadertoy shaders

You will run a shader from shadertoy.com on a clip, including shaders that have Buffer A to D and
Common tabs.

Check the licence of every shader you use: most Shadertoy shaders are CC BY-NC-SA unless the
author says otherwise.

## 1. Add the effect

1. Open **Effects** and **Video Effects > Stylize**, then drag **Shadertoy** onto a clip. (On the
   Compositing page it is a node with the same name.)
2. Select the clip and open the **Effects** tab of the Inspector. The **Shader** box has one tab
   for each part of a Shadertoy: **Image**, **Common** and **Buffer A** to **Buffer D**.
   A tab with code has a dot after its name.

## 2. Paste the shader

There are three ways. Use the first one that is possible:

1. **One tab (the usual case).** On the shader's page, copy the code of the **Image** tab and
   paste it over the text in the **Image** tab here.
2. **Several tabs.** Copy the code of each tab of the Shadertoy page and paste it into the tab of
   the same name here: Common into **Common**, Buffer A into **Buffer A**, and so on, the main
   code into **Image**. A tab you leave empty is not used.
3. **The JSON export.** If you have the shader as Shadertoy's JSON (the text that starts with
   `{` and has a `renderpass` list, as the Shadertoy API and its export give it), paste the whole
   text into the **Image** tab. Kinoklip reads it, fills Common, the buffers and the Image, and
   sets every channel for you. The tabs then show the code, so you can edit it.

## 3. Check the channels

Under the code of each tab are four lists, **iChannel0** to **iChannel3**. They say what the
shader reads on that channel, like the inputs under a Shadertoy tab:

| Choice | Reads |
|---|---|
| Default | see below |
| None | nothing (transparent black) |
| Clip | the clip the effect is on |
| Picture 1 to 3 | the pictures of the effect (the **iChannel1 Picture** fields, or the iChannel inputs of the node) |
| Buffer A to D | the picture of that buffer |

**Default** means:

- **Image**, iChannel0: Buffer A (or the first buffer with code) when there is a buffer, else the
  clip. iChannel1 to iChannel3: Picture 1 to 3.
- **Buffer A to D**, iChannel0: the buffer itself (the picture of the frame before, so shaders
  can keep a state or a trail from frame to frame). The other channels: nothing.

Where the page of the shader shows other inputs (for example Buffer B on iChannel1), choose them in
the lists. If the shader needs the clip, choose **Clip** on the channel that reads the video.

A buffer that reads itself or a later buffer sees the frame before; one that reads an earlier
buffer sees it as drawn in the same frame. The Image sees every buffer as drawn in its frame.

## Starting another shader

The tabs of the last shader stay when you paste a new one into **Image**, and **Default** on
iChannel0 of the Image reads Buffer A when it has code, so the old buffer shows in the new
picture. Press **New Shader** under the tabs first: it empties every tab and sets every channel
back to Default.

## What works

- `mainImage`, `iResolution`, `iTime`, `iTimeDelta`, `iFrame`, `iMouse` (the Mouse X, Mouse Y and
  Mouse Pressed fields), `iDate`, `iChannel0` to `iChannel3`, `iChannelResolution`.
- The Common tab is placed in front of every pass.
- The result's alpha is the shader's alpha, so shaders can cut the clip out.
- Time: **Time Speed** and **Time Offset** change `iTime`.

## Limits

- No Sound tab, cube maps, keyboard, webcam, video or music inputs. Shadertoy's own pictures
  (noise, wood, ...) are not included: pick a picture file instead.
- Buffers are 32-bit float pictures the size of the layer (the clip). A buffer is drawn for
  every frame, in order, so playing from the start of the clip gives the same result as
  Shadertoy. When you jump to another frame, the buffers are replayed from the start of the
  clip if it is at most 150 frames away; a jump forward of up to 150 frames carries on from the
  buffers as they are; anything else starts fresh at that frame and `iFrame` counts from 0
  there (so the shader's start-up code runs). Exports play in order, so they match.
- Every effect has its own buffers: two clips with the same shader never share them, and changing
  the code of an effect starts its buffers again.
- A shader that does not compile leaves the picture as it was; the reason is written to the log.
- Heavy shaders are slow at 4K: use a lower preview quality while you work.
