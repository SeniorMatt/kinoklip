# Vim mode, second design (owner, 2026-12-22)

Owner: a full edit must be possible in Vim mode, it must be more intuitive, built on `hjkl`, and made
for Neovim users, not for Resolve users. Plus a simple starter.

When a Resolve habit and a Neovim habit disagree in Vim mode, Neovim wins. The normal keyboard
profiles are not touched.

## What is wrong today (resources/vim/default.json, spec 83)

- No key trims, rolls, slips or slides. A cut cannot be refined without leaving Vim mode.
- No keys for fades, speed, volume, opacity, position, titles, adjustment clips or export.
- INSERT means "Vim is off, the old profile works". A Neovim user expects INSERT to change content.
- `i` and `a` do the same thing. `o` and `O` do nothing in NORMAL on the timeline.
- Leader groups follow Resolve's menus (`s` source edits, `i` In/Out), not Neovim's habits.

## The model

Track = line, clip = word, frame = character, timeline = buffer, panel = window, page = tab.
Every key below has to follow from that sentence. If it does not, it goes behind the leader.

`h` `l` frame, `j` `k` track, `w` `b` `e` clip, `0` `$` `gg` `G`, `d` `c` `y` `p`, counts, text
objects, registers, macros, marks, `.` and `u` stay as they are.

## INSERT edits the clip (the main change)

| Key | Vim meaning | Here |
|---|---|---|
| `i` | insert before | INSERT on the head of the clip under the cursor |
| `a` | append after | INSERT on its tail |
| `I` `A` | start / end of line | the head of the track's first clip / the tail of its last clip |
| `o` `O` | open a line below / above | new track below / above, cursor on it |
| `c` + motion | change | removes it, then the media picker fills the hole; Esc leaves the gap |

Inside INSERT:

| Key | Does |
|---|---|
| `h` `l` | move the edit one frame (counts work: `12l`) |
| `H` `L` | ten frames |
| `w` `b` | to the next / previous edit point or marker |
| `Enter` | to the playhead position the edit started from |
| `j` `k` | next / previous edit on the track, still in INSERT |
| `Tab` `Shift+Tab` | ripple, roll, slip, slide |
| `Space` | play around the edit |
| `Esc` | done |

- Ripple is the default: typing pushes the rest of the line along, and so does this.
- The mode line shows the kind and the amount: `INSERT ripple tail +12`.
- The two-up trim picture shows while trimming, where the viewer supports it.
- One INSERT session is one undo step, and `.` repeats it on another clip by the same amount.
- It stops at the media's handles and at 1 frame. It never overwrites a neighbour.
- Text fields are still INSERT automatically, with normal typing.

The old behaviour (the keyboard profile's own keys) moves to a separate PASS mode on `Ctrl+\`, shown
as PASS in the mode line. `Ctrl+\` or Esc leaves it.

## Playing

`Enter` plays and pauses in NORMAL on the timeline and the viewer. `Space Space` keeps doing it too.

## Leader, in Neovim's habits

| Group | Contents |
|---|---|
| `Space f` find | as today: media, commands, effects, timelines, markers, bins, help, keys, projects |
| `Space a` add | `m` media at the cursor, `t` title, `s` subtitle, `a` adjustment clip, `e` effect, `x` transition, `v` video track, `u` audio track, `k` marker |
| `Space c` clip | `v` volume, `o` opacity, `z` zoom, `p` position, `r` rotation, `s` speed, `i` fade in, `O` fade out, `f` freeze frame, `R` reset |
| `Space m` marks | In, Out, clear, mark the clip, play In to Out |
| `Space b` buffers | timelines: list, next, previous, new, close |
| `Space u` toggles | snapping, linked selection, audio scrubbing, loop |
| `Space w` windows, `Space k` keyframes | as today |
| `Space x` export | quick export, add to the render queue, start the queue |

`Space c` keys open the command line with the current value filled in (`:clip volume -6`), so each has
an ex command that macros and mappings can use. Several clips selected = all of them change.

Groups that move (`s`, `i`, `e`, `t`, `o`) keep their old keys working for one release, without a
which-key entry.

## Your own keys

`:map` commands and the vimrc file keep working. A user's own binding always beats a new default. If a
new default hides behind one, `:checkhealth` lists it.

## The starter

`:Tutor` (also Help > Vim Tutor, and offered once when Vim mode is turned on), after Neovim's own:

- Opens a practice project with generated clips in a temporary folder. The user's project is saved or
  asked about first, exactly as when opening another project, and comes back when the tutor closes.
- A narrow panel shows one short task at a time. It checks the timeline itself and moves on when the
  task is really done, whichever keys were used. `u` and "Skip" always work.
- Eight lessons, about ten minutes: move, delete and undo, operators with motions, trim in INSERT,
  VISUAL, add media and a title, volume and fades, export.

## Done means

1. One automated test makes a whole film with key presses only, starting from an empty project: import,
   place four clips, split, trim all four ways, move across tracks, transition, title, fades, volume,
   speed, a keyframe, a grade value, export. The file it renders is checked.
2. No action used in that test needs the mouse, a menu or PASS mode.
3. Every tutor lesson is played through by a test.
4. The guide's quick start teaches `i` and `a` for trimming in its first half.
5. Works with a Cyrillic layout (keys by physical position, as today).
