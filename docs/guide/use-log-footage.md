# Use log and HDR footage with color management

Cameras that record **log** (S-Log3, Canon Log 3, V-Log, LogC, F-Log2, Log3G10, Apple Log) give a
flat, grey-looking picture. A color managed project turns it into a normal picture without a LUT.

1. Open **File > Project Settings > Color Management**.
2. Set **Color science** to **Color managed**. Leave **Timeline color space** and **Output color
   space** at **Rec.709 Gamma 2.4** for an ordinary video. Click **Save**.
3. In the Media Pool, select your log clips, right-click and choose **Input Color Space**, then the
   one your camera recorded in. Files do not say which log curve they use, so you have to pick it.

HDR files (PQ, HLG) and BT.2020 files are recognised on their own (**Automatic**).

**Tone mapping** rolls very bright light off softly. Turn it off to have it clipped instead.

The exported file says which color space it is in, so players show it right. For **PQ** or **HLG**
output pick H.265, AV1 or ProRes on the Deliver page: an 8-bit codec such as H.264 shows banding.

**Kinoklip (unmanaged)**, the default, uses every picture as it is.
