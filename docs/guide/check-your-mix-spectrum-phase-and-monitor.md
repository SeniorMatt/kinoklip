# Check your mix: spectrum, phase and monitor controls

You will look at the sound of your mix (which frequencies are loud, whether left and right
cancel each other) and change what you hear in your speakers without changing the video you
render.

## See the spectrum

1. Open the **Audio** page and play the timeline. The **Analyzer** panel is next to the
   meters at the top.
2. The bars show the frequencies from low (left, 20 Hz) to high (right, 20 kHz) and how loud
   each one is (from -90 to 0 dB). A thin line above the bars is the **peak hold**: it keeps the
   highest level of each frequency for a moment.
3. The list above the bars chooses what you look at: the **Main mix** or one track or bus on
   its own (a track is shown while the timeline plays at normal speed).
4. **Peak hold** switches the thin line on and off. **Slope** tilts the picture upwards to the
   right (3 dB per octave makes pink noise flat, 4.5 dB per octave suits a full mix), so music
   does not look like a hill that falls to the right. **Smoothing** chooses how much the bars lag
   behind the sound: Fast, Slow, or none.

The choices are remembered for next time.

## See the phase

Under the spectrum, the **correlation** meter shows how much the left and right sides are
alike: **+1** is the same sound on both sides (mono), **0** is wide stereo, **-1** is out of
phase. A value that dips below 0 for long means parts of your mix would vanish on a mono
speaker or a phone. The round picture beside it (the **goniometer**) shows the same thing as a
shape: a vertical line is mono, a wide cloud is stereo, a horizontal line is out of phase.

## Change what you hear: Monitor

The **Monitor** buttons change only the sound in your speakers. The meters, the render and the
export do not change.

- **Dim** lowers what you hear by the amount in the box next to it (-20 dB to start with).
- **Mono** plays left and right added together, to check how your mix sounds on a mono speaker.
- **Mute** silences your speakers. It is off again the next time Kinoklip starts.

Dim, Mono and the amount are remembered for you, not saved in the project.

## Mix in 5.1 or 7.1 surround, or in mono

1. Open Timeline > Timeline Settings and set **Audio main bus format** to **5.1 Surround** or **7.1 Surround**.
2. On an audio track strip, click **5.1 Pan** (**7.1 Pan**) and drag the dot around the room. The front wall has L, C and R and the rear wall Ls and Rs; in 7.1, Ls and Rs are at the sides and Lb and Rb on the rear wall. Type the numbers instead if you prefer, and use **LFE send** for the subwoofer.
3. The master meter now has six bars (L R C LFE Ls Rs) or eight (L R C LFE Lb Rb Ls Rs). With 5.1 or 7.1 speakers, playback at normal speed uses all of them; on headphones or stereo speakers you hear a stereo downmix. **Preferences > System > Audio I/O > Speakers** forces Stereo.
4. On the Deliver page, choose the surround format in Output channels and a codec that can carry it: AAC, Opus, FLAC or PCM, and for 5.1 also AC-3 (Dolby Digital stops at 5.1). Choose **Stereo (downmix)** for a normal stereo file.

The buses work as in stereo: EQ, dynamics, faders and sends move all channels together. A bus has no pan of its own; place the tracks instead. Loudness in 5.1 and 7.1 is measured on all speakers with the ITU-R BS.1770 weights (the LFE is left out).

With **Mono**, the two sides are averaged, the pans of tracks, buses and sends are switched off, and the file has one channel (or the same signal on both, if you choose **Stereo** on the Deliver page).
