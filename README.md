# onload-lots-tui

A C++ ncurses dashboard for AMD/Solarflare **Onload** stacks. It runs
`onload_stackdump lots` on an interval, parses the dump, and graphs the
result **per stack**: packet buffers, VI RX/TX rings, counter rates,
sparklines, and sockets.

It can also load a saved `lots` dump from disk — live sampling is not
required.

![onload-lots-tui showing packet buffers, VI rings, rates, and sockets](screenshot.png)

## Requirements

- C++17 compiler (`g++`)
- ncurses wide-character library (`ncursesw`)
- `onload_stackdump` on `PATH` (only for live mode)

On Arch:

```bash
pacman -S ncurses
```

## Build

```bash
make
```

Optional:

```bash
make test
make install          # PREFIX=/usr/local by default
```

## Run

Live, all stacks:

```bash
./onload-lots-tui
```

Live, one stack id:

```bash
./onload-lots-tui 2
```

Saved dump (no `onload_stackdump` launch):

```bash
./onload-lots-tui testdata/lots.sample
./onload-lots-tui -f /path/to/dump.lots
```

Print a text snapshot and exit:

```bash
./onload-lots-tui --once
./onload-lots-tui --once testdata/lots.sample
```

| Option | Meaning |
|---|---|
| `-n, --interval SEC` | Refresh interval (default `1.0`, min `0.2`) |
| `-c, --cmd PATH` | `onload_stackdump` binary |
| `-f, --file PATH` | Parse a saved lots dump instead of launching |
| `--once` | Print a parsed snapshot and exit |
| `-h, --help` | Usage |

A positional argument that names an existing regular file is treated as a
lots dump. Anything else is passed through as a stack id.

Capture a dump to inspect later:

```bash
onload_stackdump lots > dump.lots
./onload-lots-tui dump.lots
```

## Views

| Key | View |
|---|---|
| `o` | **Overview** — one card per stack (pkt buf, RX/TX rates, VI meters) |
| `g` / Enter | **Gauges** — packet buffers, VIs, rate histogram + sparklines, sockets |
| `s` | **Stats** — every `ci_*_stats` counter: value, `/s`, sparkline |
| `d` | **Raw** — the full `lots` text |
| `?` | Help |

With more than one stack, the first snapshot opens overview; a single stack
opens the gauge view. Tabs on the header select the current stack.

`/s` rates and sparklines are deltas between consecutive lots snapshots.
Drop / error counters render in red when non-zero. RXQ fill is posted
descriptors (a full ring is healthy); TXQ fill is backlog.

## Keys

| Key | Action |
|---|---|
| `q` | Quit |
| `Esc` | Quit, or close help / cancel file prompt |
| `f` | Load a lots file (`~` expanded; empty path = live) |
| `Tab` / `n` | Next stack |
| `Shift-Tab` / `p` | Previous stack |
| `o` `g` `s` `d` | Overview / gauges / stats / raw dump |
| `z` | Show / hide zero counters (stats view) |
| `/` | Cycle stats sort: rate, name, value |
| `space` | Pause / resume sampling |
| `r` | Sample now (or re-read the file) |
| `+` / `-` | Faster / slower interval |
| `h` `j` `k` `l` | Scroll left / down / up / right (vi) |
| `Ctrl-U` / `Ctrl-D` | Page up / page down |
| arrows, `PgUp` / `PgDn` | Scroll / page |
| `Home` / `End` | Top / bottom |
| `?` | Help |

The file prompt also accepts `Ctrl-U` (clear), `Ctrl-W` (delete word),
Backspace, and left/right.

## Layout

```
onload-lots-tui/
  Makefile
  README.md
  screenshot.png
  src/
    main.cpp
    model.hpp
    parser.cpp / parser.hpp
    collector.cpp / collector.hpp
    tui.cpp / tui.hpp
  testdata/
    lots.sample
```
