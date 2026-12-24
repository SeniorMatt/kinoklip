# Record a voice-over

Speak your narration while the video plays, and Kinoklip puts the recording on an audio track,
lined up with the picture. You need a microphone (or any audio input) connected to the computer.
Use headphones for the timeline's sound, or the speakers will reach the microphone. To hear
yourself while recording, switch on **Monitor Input** (right-click **R**); it is off by default.

## The microphone button

On the **Edit** and **Cut** pages, click the microphone button in the timeline's tool bar. The
small **Voice-Over** window shows the input with its level, the track to record onto (or **A new
track**), the count-in, a manual offset and **Mute the timeline while recording**. Press
**Record**, speak, press **Stop**. The microphone is only open while the window is shown.

## Record from the track header

1. Put the playhead where the narration starts. The timeline plays from there, so it must be
   before the end of the timeline.
2. Click the **R** button in the header of the audio track you want to record onto (on the
   **Edit** page or the **Audio** page; the mixer strip on the **Audio** page has one too). The
   button turns red and a thin level bar appears along the foot of the header: speak and watch
   it move. Keep the bar out of the red part; a red mark at its end shows that the sound was
   too loud and distorted for a moment.
3. To record from another microphone, right-click the **R** button and choose an input. The
   first entry, **Default**, follows the setting in **Preferences > System > Audio I/O**.
4. Click the red **Record** button in the viewer's transport bar, or press **Ctrl+Alt+R**
   (**Playback > Record Voice-Over**). Numbers count down over the picture (3, 2, 1). When they
   end, the timeline plays and **REC** shows in the corner of the picture. Speak.
5. Press **Space** (or **Stop**) to end the take.

A click on another **R** moves the arm there. If your input has several channels (an audio
interface with two microphones), **Shift+click** another **R** to record both at once, one channel
each; right-click **R** > **Input Channel** chooses which. Click a red **R** again to disarm. Arming is not saved with the project.

The recording is added to the track at the place where you pressed Record, over whatever was
there, as one step: **Ctrl+Z** takes the whole take away again and restores the clips it
covered.

## Re-record dialogue (ADR)

On the **Audio** page click **ADR** beside the transport buttons. **Add Cue** makes a line from
the in and out marks (or three seconds from the playhead); type the character and the line. Arm a
track, select the cue and press **Record Cue**: the timeline plays a pre-roll, three beeps count
you in, and recording stops after the line. Each attempt is a take; pick the best one in the
**Take** list.

## Where the takes go

Every take is a WAV file called after the track and a number, for example **A1 take 1.wav**:

- **Project Settings > General Options > Record into** chooses another folder.
- In a normal project it is saved in a folder named **Voice Over** next to the project file.
- In a single-file project it is copied into the project file, like any imported file.

Each take is also added to the Media Pool, in a bin called **Voice Over**. Earlier takes stay
there, so you can try again and still use the first one: drag it from the pool onto the timeline.

## Settings

Open **Preferences > System > Audio I/O**:

- **Input device**: the microphone used by tracks that you have not given their own.
- **Voice-over count-in**: 0 to 10 seconds. 0 starts at once.
- **Voice-over extra latency**: see below.
- **Voice-over WAV format**: 24-bit (default) or 16-bit.

## If the voice comes in late

A microphone and the computer need a moment to deliver the sound. Kinoklip measures that delay
while it records and skips it. Not every sound device reports its delay correctly. If your voice
is still late against the picture, raise the **Manual offset** (in the Voice-Over window, or
**Voice-over extra latency** in Preferences) by 20 to 50 ms and record a short test; if it comes
early, lower it below zero. The file keeps the whole recording, so you can also move the sound
with **Slip**.

The file is updated as it is written: after a crash you lose about a second of it at most.

## If something goes wrong

- **The R button is grey, or a message says there is no microphone.** Connect a microphone and
  try again. The tooltip of the **R** button names the problem. If the message says the system
  does not let Kinoklip use the microphone, allow it in the system's privacy settings.
- **Record says there is nothing to play.** The playhead is at the end of the timeline. Move it
  earlier: the recording stops where playback stops.
- **Nothing was recorded.** The microphone delivered no sound. Check the chosen input and the
  system's input volume.
- **The track is locked.** Unlock it first.

## Sound Library

**Audio > Sound Library** opens a list of your own sounds on the Audio page. **Add Folder…**, then
search, select a sound, **Play** it, and click its waveform where the important moment is (the
sync point). **Insert** puts it on the timeline with that moment on the playhead. The star keeps
favourites.
