# onload-lots-tui

A C++ ncurses dashboard for AMD/Solarflare **Onload** stacks. It runs
`onload_stackdump lots` on an interval, parses the dump, and graphs the
result **per stack**: packet buffers, VI RX/TX rings, counter rates,
sparklines, and sockets (UDP and TCP).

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
./onload-lots-tui testdata/lots.tcp.sample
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
| `-s, --sudo` | Run only `onload_stackdump` via `sudo` |
| `-f, --file PATH` | Parse a saved lots dump instead of launching |
| `--docs PATH` | Parse a saved `onload_stackdump doc` file instead of launching |
| `--once` | Print a parsed snapshot and exit |
| `-h, --help` | Usage |

A positional argument that names an existing regular file is treated as a
lots dump. Anything else is passed through as a stack id.

Capture a dump to inspect later:

```bash
onload_stackdump lots > dump.lots
./onload-lots-tui dump.lots
```

## sudo

On some servers `onload_stackdump` must run as root. The TUI itself stays
unprivileged; only the dump command is wrapped:

```bash
./onload-lots-tui --sudo
./onload-lots-tui -s --once
```

If `sudo -n` succeeds (NOPASSWD or a cached ticket), no password is asked.
Otherwise the password is read once from the terminal with echo off and
fed to `sudo -S` on each sample, so a short sudo timestamp timeout does
not stop a long-running dashboard.

Example sudoers fragment so operators do not need a password:

```
%onload ALL=(root) NOPASSWD: /usr/bin/onload_stackdump
```

## Views

| Key | View |
|---|---|
| `o` | **Overview** — one card per stack (pkt buf, RX/TX rates, VI meters) |
| Enter | **Gauges** — packet buffers, VIs, rate histogram + sparklines, UDP/TCP sockets |
| `s` | **Stats** — every `ci_*_stats` counter: value, `/s`, sparkline. `j`/`k` select; Enter shows the counter description |
| `e` | **Env** — process environment and stack options. `j`/`k` select a variable; Enter shows its `onload_stackdump doc` description |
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
| `Esc` | Clear search, close help / cancel prompt, or quit |
| `f` | Load a lots file (`~` expanded; empty path = live) |
| `Tab` | Next stack |
| `Shift-Tab` / `p` | Previous stack |
| `o` `s` `e` `d` | Overview / stats / env / raw dump |
| Enter | Gauges, or (env/stats) description of the selected item |
| `z` | Show / hide zero counters / options |
| `t` | Cycle stats sort: rate, name, value |
| `/` | Search (case-insensitive substring) |
| `n` / `N` | Next / previous match |
| `space` | Pause / resume sampling |
| `r` | Sample now (or re-read the file) |
| `+` / `-` | Faster / slower interval |
| `h` `j` `k` `l` | Scroll left / down / up / right (vi) |
| `g` / `G` | Top / bottom of the view |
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
    stat_docs.hpp            # hardcoded onload_stackdump describe_stats text
  testdata/
    lots.sample          # UDP multicast dump
    lots.tcp.sample      # TCP listen + established dump
    docs.sample          # snippet of `onload_stackdump doc`
```
