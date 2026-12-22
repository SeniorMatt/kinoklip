# Start with Vim keys

For people who already use Vim or Neovim. If you don't, the normal shortcuts are easier to learn
first: read [Getting started](getting-started.md).

## Turn it on

Tick **Vim mode** in **Kinoklip > Preferences > Keyboard**. The bottom bar now says **NORMAL**.
`:set novim` turns it off again.

## How it maps

| In Neovim | In Kinoklip |
|---|---|
| character | frame |
| word | clip |
| line | track |
| buffer | timeline |
| window | panel |
| tab page | page (Media, Cut, Edit, ...) |

The cursor is the playhead, on one track. Counts, operators with motions, text objects, registers,
macros, marks and `.` work the way you expect from that table. The leader is `Space`: wait half a
second after it to see what can follow.

## Your first cut

Put a few clips on the timeline and click it once.

| Keys | What happens |
|---|---|
| `h` `l` `j` `k` | one frame back or forward, one track down or up |
| `w` `b` `e` | next clip, start of this clip, its end |
| `Space Space` | play and pause |
| `s` | split the clip at the cursor |
| `db` | trim the start: remove everything from the clip's start to the cursor |
| `D` | trim the end: remove everything from the cursor to the clip's end |
| `dd` | delete the clip and close the gap |
| `yy` `p` | copy the clip, insert it at the cursor |
| `u` `Ctrl+R` | undo, redo |

A good way to make a first version: play, stop where the clip gets interesting, `db`, play on, stop
where it gets boring, `D`, then `w` to the next clip. `.` repeats the last cut.

## Add things

| Keys | What happens |
|---|---|
| `Space f f` | find a clip in the Media Pool |
| `Space f e` | find an effect, a title or a transition and add it |
| `Space e e` | the default transition at the nearest cut |
| `Space w i` | go to the Inspector: `j` `k` pick a row, `Ctrl+A` `Ctrl+X` change it, `i` types a value |
| `Space w t` | back to the timeline |
| `:w` | save |

`Ctrl+H` `Ctrl+J` `Ctrl+K` `Ctrl+L` move between panels, `gt` and `gT` between pages.

## What will surprise you

- `d` closes the gap it makes. `c` leaves the gap open.
- `p` inserts and pushes the rest along. `P` overwrites.
- `s` splits. It does not substitute.
- `i` is INSERT: your normal Kinoklip shortcuts work until you press `Esc`.

## Next

- The [cheat sheet](vim-cheat-sheet.md) has every key on one page.
- [Vim for Kinoklip](edit-with-vim-keys.md) explains each part, and how to map your own keys in a
  `vimrc`.
