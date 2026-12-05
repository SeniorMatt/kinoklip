# Create subtitles from the audio

Kinoklip can listen to the speech in your timeline and write it down as captions on a subtitle
track. It is an **optional AI** tool: the speech model (OpenAI Whisper, in the whisper.cpp
format) runs on your computer, is downloaded only when you ask, and nothing is sent anywhere.

## 1. Choose the range

The captions are made from the audio of the timeline as it is heard and exported. Set In and Out
marks to do only a part; with no marks the whole timeline is used.

## 2. Open the dialog

Choose **Timeline > Create Subtitles from Audio...**.

- **Language**: pick the spoken language, or leave **Auto-detect** (it listens to the start).
- **Model**: Tiny is fast and rough, Base is a good balance, Small is more exact and slower.
  A model that is not on the computer shows "not downloaded"; press **Download Model...** and
  confirm once. The files are 75 MB, 140 MB and 465 MB.
- **Characters per line**, **Lines** (Single or Double), **Longest caption** and **Gap between
  captions** decide how the speech is cut into captions.
- **Subtitle track**: an existing track, or a new one. Captions that overlap in time go on the
  tracks above.

## 3. Create

Press **Create**. A progress bar follows the work; **Cancel** keeps the captions found so far.
When it is done the captions are on the track and the whole run is one undo step. Edit the text
and timing like any other caption (Inspector, or drag the edges), and export them with the render
or as a .srt / .vtt file.

Tips: clear speech and a quiet room give the best result; a model larger than Base helps with
accents and with languages other than English; the text is a draft, read it once.
