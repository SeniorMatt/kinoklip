# Start with Vim keys

For people who already use Vim or Neovim. If you don't, read [Getting started](getting-started.md).

Tick **Vim mode** in **Kinoklip > Preferences > Keyboard**. The bottom bar says **NORMAL**.

The model: a frame is a character, a clip is a word, a track is a line. Counts, operators, text
objects, registers, macros and `.` work as you expect. The leader is `Space`; wait after it to see
what can follow.

## Ten keys for a first cut

| Keys | What happens |
|---|---|
| `Space a m` | put media at the cursor |
| `h` `l` | one frame back, forward |
| `w` `b` | next clip, start of this clip |
| `Enter` | play and pause |
| `s` | split the clip |
| `D` | cut off the rest of the clip |
| `dd` | delete the clip and close the gap |
| `p` | put it back somewhere else |
| `u` | undo |
| `:w` | save |

## Trimming: `i` and `a`

Put the cursor on a clip. `i` edits its head, `a` its tail. Then:

- `h` `l` move the edit a frame, `H` `L` ten; a count works (`12l`).
- `w` `b` jump to the next or previous cut or marker, `j` `k` go to the next or previous clip.
- `Tab` changes the kind: ripple, roll, slip, slide.
- `Space` plays around the edit, `Enter` goes back to where it started.
- `Esc` ends it. `u` takes the whole trim back, `.` repeats it on another clip.

`Ctrl+\` is PASS: your ordinary shortcuts work until `Esc`.

## For Neovim users

- `c` removes a clip and asks what to put in the hole. `Esc` in the list leaves the hole.
- `d` closes the gap it makes. `p` inserts, `P` overwrites. `s` splits, it does not substitute.
- `Space a` adds things: `t` title, `x` transition, `e` effect, `v` video track.
- `Space c` changes the clip: `v` volume, `z` zoom, `s` speed, `i` and `O` fade in and out. The
  command line opens with the value in it: type the new one and press `Enter`.
- `Space x x` exports.
- `:` takes `:clip volume -6`, `:nmap` and a `vimrc` work, and your own keys win over ours.

The [cheat sheet](vim-cheat-sheet.md) has every key. [Vim for Kinoklip](edit-with-vim-keys.md)
explains each part.
