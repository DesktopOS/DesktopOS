# Terminal behavior

The Console combines a line discipline, escape parser and text grid in a compositor
window. Programs use the [Stream interface](console/console.capnp), normally through
libc descriptors. Input arrives from the compositor's window events; window
configuration determines the grid dimensions.

`Input` and `Escape` are separate from display and RPC code so their behavior can be
tested without a window. The Console draws its cells, scrolling and cursor with
[Skia drawing support](../library/drawing/README.md).

For independent terminal windows and child environment handling, see
[Console launches](../apps/shell/README.md#console-launches).

## Modes and reads

`Stream.mode`, `setMode`, `windowSize` and `readinessEvent` support terminal detection,
`tcgetattr`/`tcsetattr`, `TIOCGWINSZ` and [polling](files.md#readiness-and-poll). Nonterminal streams report
`terminal = false` and refuse terminal-mode changes.

The mode is shared by all connections to one Console instance. It contains canonical mode,
echo, signal-key handling and a minimum read size. Changing canonical mode preserves
queued input, converting buffered lines to raw bytes or raw bytes to lines.
Closing the connection that last set the mode restores canonical defaults.

Canonical mode edits with Backspace and commits input on Enter. Ctrl-D makes a
partial line readable without a newline, or completes one empty read if the line
is empty. Raw mode passes Ctrl-D as byte `0x04`.

Control combinations produce control bytes; Alt prefixes Escape. In raw mode,
navigation keys produce terminal escape sequences. The keyboard schema carries
named keys rather than device scan codes.

`VMIN` is retained in the mode but not enforced: raw input is readable as soon as
bytes are queued. There is no `VTIME` deadline, so an isolated Escape can leave a
line editor waiting to distinguish it from a sequence.
There is no software flow control, asynchronous signal masking or general termios
implementation.

## Resize and interrupt events

`Stream.read` returns bytes or a `ReadEvent`. `windowChanged` invokes the registered
`SIGWINCH` handler synchronously on the reading thread and returns `EINTR`. With
signal-key handling enabled, Ctrl-C similarly produces `SIGINT` and `EINTR` when
no foreground controller is installed. Queued input survives these events.

These are explicit compatibility delivery points in the file library. They do not
interrupt arbitrary user code, sleeps or other threads, and `sigprocmask` does not
provide normal POSIX signal masking. A handler runs after the read has released the
descriptor table, so it can call back into the C library; asking for the new window
size is the first thing a `SIGWINCH` handler does.

A shell can install a `TerminalForeground` callback using `claimForeground`. The
claim belongs to the stream connection and is replaced by another claim, released
explicitly, or removed when the connection closes. While claimed, Ctrl-C goes to
the controller instead of the pending read.

zsh's controller retains child process handles and terminates foreground children
with status 130. Child signal handlers do not run. The claim is released after the
children finish and before the next prompt. Process groups, Ctrl-Z and background
job control are unsupported.

## Screen operations

The parser accepts newline, carriage return, tab, non-erasing backspace and escape
sequences. Other control bytes, including the bell, are consumed without drawing.
Canonical Backspace echo uses `\b \b` to erase a cell.

| Sequence | Operation |
|---|---|
| `ESC [ n A`, `B`, `C`, `D` | Move up, down, right or left |
| `ESC [ n G` | Move to column n |
| `ESC [ n ; m H` | Move to row n, column m |
| `ESC [ K` | Erase line, with the requested mode |
| `ESC [ J` | Erase display, with the requested mode |
| `ESC [ m` | Set graphic attributes |

SGR supports reset, foreground/background defaults, basic and bright ANSI colors,
256-color indexing (`38;5;n`, `48;5;n`) and RGB (`38;2;r;g;b`, `48;2;r;g;b`).
See [escape.cpp](console/escape.cpp) for supported attributes and parsing limits.
Unsupported attributes are ignored; colon-separated color syntax is unsupported.

The terminal is advertised as `xterm-256color` for capability lookup, but implements
only this subset. `COLORTERM=truecolor` advertises RGB support. zsh's local termcap
table must stay consistent with the parser.

A glyph in the final column defers wrapping until the next glyph. This lets programs
fill the bottom row without immediately scrolling. The cursor is an inverted cell;
moves can be deferred until drawing or a blocking read requires it to be visible.

## Resizing and presentation

The screen stores cells and their attributes, then repaints them when its window
changes size or scale, or when the `fonts.monospace` appearance setting changes the
cell font or its size; the grid is laid out again for the new cell size, as for a resize,
and readers are told the window changed. Shrinking keeps the cursor visible by shifting rows up as
needed. Growing adds blank cells. Lines are not reflowed; narrowing truncates their
ends. The final row and column extend their background into leftover pixel strips.

Writing changes only the cells. A write is answered once its bytes are parsed, not when
they reach the display: the compositor answers a commit when its frame is on screen, so
a program printing line by line would otherwise print one line per display refresh.
Each write queues one presentation, shared by any writes that arrive before it runs.

Presenting paints the rows whose cells changed. Rows that scrolled keep their pixels,
moved once per frame however many lines went by. Changed row runs then become damage
rectangles in a window commit. Drawing during an outstanding commit marks rows for
another pass. Rows are cleared from the dirty set before sending, so later updates are
not lost when the reply arrives. Failed commits restore dirty state for retry.

The system has one Console. There is no pty layer, scrollback, alternate screen,
mouse reporting or wrapped-line reflow. zsh supplies persistent history and basic
completion; see its [port notes](../ports/zsh/README.md). CPython's `_pyrepl` also
uses this terminal subset.
