# Edit and export HDR video

Kinoklip can keep HDR footage (PQ or HLG, for example from an iPhone or an HDR camera) as HDR from the file
to the render.

## Steps

1. Open **File > Project Settings > Color Management** and set **Timeline color space** to **HDR (PQ / HLG)**.
2. Edit as usual. The viewer shows a tone-mapped picture, because it is an SDR view.
3. On the Deliver page choose **H.265**, **AV1** or **ProRes**.
4. Under **Color space tag** choose **Rec.2020**, and under **Gamma tag** choose **ST2084 (PQ)** or **HLG**.
5. Add the job to the render queue and render.

## Brightness

Titles, solid colours and SDR clips are placed at 203 nits, the usual white for graphics in HDR
(ITU-R BT.2408). HDR highlights go above it. For PQ, **Measure from the picture** fills in MaxCLL and MaxFALL
from your video. It renders the picture once more.

## What clips at white

Some things work only up to white, so highlights above it are flattened on the clips that use them:
LUT files, many video effects, and grades with blurred keys. Cross dissolves, transforms, titles, colour
wheels, contrast, saturation and sharpening keep the highlights.

## Camera log footage

Use the **Color Space Transform** effect with your camera's log format as the input and sRGB as the output,
with tone mapping off. The highlights stay above white.

## Advanced encoder settings

For H.264 and H.265, tick **Advanced encoder settings** on the Deliver page to set the preset, tune, profile,
level, bit rate limits, two passes, B-frames, reference frames and your own `key=value` parameters. If the
encoder does not accept one of them, its message appears under the fields.
