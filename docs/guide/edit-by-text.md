# Edit a video by its text

Kinoklip can write down what is said in your clips. You then edit the video by editing that
text: delete a sentence in the text and the same part of the video is cut out.

## Write down the speech

1. Open **View > Panels > Transcript**, or press the Transcript button above the media pool.
2. Put your clips on the timeline. A clip without a transcript shows one line with a
   **Transcribe** button. The **Transcribe** button at the top does every clip at once.
3. The first time, Kinoklip asks before it downloads a speech model. Everything runs on your
   computer; nothing is sent anywhere.

You can also select clips in the media pool, right-click and choose **Transcribe**. They are done
one after another, and **Cancel** stops them.

Choose the language if you know it. A larger model makes fewer mistakes and takes longer.

## Edit

- Click a word to move the playhead there. While the video plays, the spoken word is marked.
- Drag over words, or hold Shift and press the arrow keys, to select them.
- **Delete** cuts the selected words out of the video. Later clips move up, on every track
  whose sync lock is on. Locked tracks do not change.
- **Ctrl+X**, **Ctrl+C** and **Ctrl+V** move and copy words with their video. Paste puts them
  before the selected word.
- **Ctrl+F** finds words.
- **Ctrl+Z** takes a change back.

## Clean up

**Fillers** lists every "um", "uh" and other filler word it found. Change the list of words,
untick the places you want to keep, then press **Remove**.

**Pauses** shortens every silence longer than the time you choose.

## Fix wrong words

Double-click a word and type the right one. Only the text changes, not the video.

## Make subtitles

**Subtitles** makes a subtitle track from the text on screen, with your corrections.

## Choose part of a clip

Set the list at the top to **Source Clip** and double-click a clip in the media pool. Selecting
words sets In and Out around them, so you can insert just that part.

## Build a timeline from a script

If you read from a script, Kinoklip can put the takes in order for you.

1. Transcribe the recordings (see above).
2. Select them in the media pool, right-click and choose **New Timeline from Script…**.
3. Paste the script, or open a `.txt`, `.fountain` or `.srt` file, and click **Create**.

The best take of every sentence is on track 1. Other takes of the same sentence are above it,
disabled: enable one (and disable the one below) to use it. A red marker shows each sentence that
was not found.

