# Timeline speed (issue 68)

`tests/timeline/test_timelinespeed.cpp` prints these numbers (`SPEED` lines): one action plus the
repaint it causes, 2560x1440, offscreen, GitHub's ubuntu-24.04 runner. Runners differ by up to
1.8x, so only numbers from one job can be compared. "Before" is the painting of commit b2e1bcc0,
"after" the current one, both built and run in the same job. ms, median / 95th percentile.
Pixels: of 48 full renders of random timelines 37 are identical to the old painting. The other 11
differ in 589 pixels (153 by more than 24 of 255, worst 114); the ones looked at are all on the
diagonal lines of transition blocks, which are now drawn uncut.
Memory: 165,000 scroll and zoom steps in 600 s grew the process by 6 MiB.

## What is painted now
- Playhead moves: its old and new strip and the corner timecode.
- Horizontal scroll: a kept picture of the view (`TimelineScene`, one image, a ring), the strips
  at both edges and the names that stick to them. Whole display ratios only.
- Selection: the clips concerned. Box selection: the band and those clips.
- Zoom, drag, trim and everything else: the whole view, as before.
- Looked at for how it is done elsewhere: Ardour (libs/waveview keeps waveform images in a
  size-limited cache and redraws exposed rectangles), Kdenlive and Audacity (cache waveforms per
  chunk / per clip).

## Not reached
- Scrolling 1,000 clips under 4 ms: met on 4 tracks at 3 px per frame, not fitted or on 12 tracks
  (about 6-7 ms). A software blit of 2560x1440 is a large part of it.
- Zoom, drag and trim repaint everything and are only 1.1-1.3x faster. Painting the track rows on
  several threads would be the next step.

## Before and after
```
case                  before med/p95   after med/p95    x
200x4    3px  scroll      3.91   3.99     3.93   4.56    1.0
200x4    3px  zoom        4.06   4.17     3.81   5.00    1.1
200x4    3px  playback    3.70   3.78     0.34   0.39   10.9
200x4    3px  selection   3.72   3.75     0.20   0.26   18.6
200x4    3px  drag        3.85   3.89     3.49   3.72    1.1
200x4    3px  trim        3.83   3.89     3.47   3.72    1.1
200x4    3px  box         4.01   4.15     2.66   4.93    1.5
200x4    fit  scroll      5.11   5.88     4.42   4.80    1.2
200x4    fit  zoom        6.90   7.08     6.47   6.61    1.1
200x4    fit  playback    5.71   5.80     0.50   0.54   11.4
200x4    fit  selection   5.68   5.84     0.23   0.27   24.7
200x4    fit  drag        5.88   6.06     5.01   5.18    1.2
200x4    fit  trim        5.81   5.98     4.99   5.16    1.2
200x4    fit  box         6.23   7.02     4.76   6.73    1.3
1000x4   3px  scroll      3.80   3.88     3.84   3.96    1.0
1000x4   3px  zoom        3.95   5.57     3.70   3.74    1.1
1000x4   3px  playback    3.68   3.71     0.34   0.40   10.8
1000x4   3px  selection   3.70   3.72     0.21   0.25   17.6
1000x4   3px  drag        3.92   4.01     3.60   3.67    1.1
1000x4   3px  trim        3.90   3.96     3.55   3.59    1.1
1000x4   3px  box         3.99   4.26     2.61   4.83    1.5
1000x4   fit  scroll     11.07  12.46     6.93   7.49    1.6
1000x4   fit  zoom       12.69  13.24    10.55  10.92    1.2
1000x4   fit  playback   12.26  12.69     0.75   1.15   16.3
1000x4   fit  selection  12.24  12.72     0.48   0.55   25.5
1000x4   fit  drag       12.57  13.01    10.30  10.80    1.2
1000x4   fit  trim       12.42  13.05    10.29  10.86    1.2
1000x4   fit  box        13.73  14.77     9.38  12.21    1.5
1000x12  3px  scroll      9.22   9.36     5.97   6.52    1.5
1000x12  3px  zoom        9.54   9.73     8.65   8.96    1.1
1000x12  3px  playback    8.83   8.94     0.63   0.68   14.0
1000x12  3px  selection   8.86   9.03     0.24   0.28   36.9
1000x12  3px  drag        9.05   9.22     8.05   8.13    1.1
1000x12  3px  trim        8.99   9.13     8.02   8.16    1.1
1000x12  3px  box         9.20   9.69     1.74   5.19    5.3
1000x12  fit  scroll     16.57  19.05     6.92   7.79    2.4
1000x12  fit  zoom       21.70  22.44    19.53  20.15    1.1
1000x12  fit  playback   19.06  19.78     0.94   1.91   20.3
1000x12  fit  selection  19.09  20.18     0.49   0.52   39.0
1000x12  fit  drag       19.38  19.79    16.02  16.48    1.2
1000x12  fit  trim       19.14  19.90    15.80  16.21    1.2
1000x12  fit  box        20.07  20.81     5.91  17.13    3.4
5000x30  3px  scroll     10.47  10.60     6.81   7.51    1.5
5000x30  3px  zoom       11.19  11.32    10.18  10.26    1.1
5000x30  3px  playback   10.23  10.32     0.83   0.88   12.3
5000x30  3px  selection  10.24  10.35     0.26   0.32   39.4
5000x30  3px  drag       10.86  11.00     9.38  10.78    1.2
5000x30  3px  trim       10.81  11.01     9.28   9.33    1.2
5000x30  3px  box        10.57  10.96     1.79   8.85    5.9
5000x30  fit  scroll     28.78  34.18    10.33  11.51    2.8
5000x30  fit  zoom       34.47  35.19    27.49  27.99    1.3
5000x30  fit  playback   34.03  34.89     2.17   3.43   15.7
5000x30  fit  selection  34.03  34.98     1.74   1.77   19.6
5000x30  fit  drag       34.66  35.60    27.51  27.94    1.3
5000x30  fit  trim       34.67  35.54    27.40  28.59    1.3
5000x30  fit  box        35.96  38.34    11.29  30.67    3.2
```
