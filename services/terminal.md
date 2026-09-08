# What a terminal is here

A console is a screen a program writes to and a keyboard somebody types at. A **terminal** is the
agreement between them: who edits the line, who echoes it, what a byte going the other way means,
and how big the thing is.

Today there is no agreement. The console edits and echoes because that is the only behaviour it
has, `tcsetattr` discards what it is given, `TIOCGWINSZ` answers 80x25 on a screen that is not that size,
and a byte going to the screen is a glyph unless it is one of four control characters. A program
that wants to put the cursor somewhere cannot, and a program that wants to see a keystroke before
Enter cannot either.

The whole of what that costs is visible at the shell prompt: the arrow keys do nothing, because
there is no key event for them, no way to ask for them unbuffered, and nothing zsh could draw with
if it had them.

This document is what the console becomes so that a line editor can run on it, and what zsh's own
editor -- ZLE, the thing every other zsh has -- then needs to be built.

## The shape

```
  keyboard/0 --> Console ------------------> Stream.read ---> read(0) ---> ZLE
   KeyEvent      Input                        bytes            mlibc       zsh/zle
                 canonical: a line at a time
                 raw:       a key at a time, ESC [ A for the arrows
                    ^
                    | mode
                    |
                 Stream.setMode <----------- tcsetattr <------ settyinfo
                 Stream.windowSize <-------- TIOCGWINSZ <----- adjustwinsize

  Screen <------ Escape --------- Stream.write <--- write(1) <-- zle_refresh
   glyphs        ESC [ K, ESC [ A                                through termcap
   cursor        ESC [ n G, \b
```

Two directions and one object. The keyboard half turns key events into bytes; the screen half turns
bytes into cursor operations. `Input` and `Escape` are each a class of their own with no display and
no channel in them, which is what makes every rule in this document a test that runs in `Test`
rather than something only a person at a keyboard can check.

## The mode belongs to the console

There is one keyboard, one screen and one `Input`, so there is one mode. A caller that turns
canonical mode off turns it off for every caller.

That is not a shortcut. It is what a terminal has always been: the line discipline belongs to the
tty, not to the descriptor, and two programs sharing a tty share its mode. What is unusual here is
only that the tty is a program, so the mode lives in the console's address space rather than in the
kernel's.

```capnp
struct TerminalMode {
  canonical @0 :Bool;
  echo      @1 :Bool;
  signals   @2 :Bool;
  minimum   @3 :UInt8;
}

interface Stream {
  write      @0 (data :Data) -> (written :UInt32);
  read       @1 (count :UInt32) -> (data :Data, event :ReadEvent);
  mode       @2 () -> (terminal :Bool, mode :TerminalMode);
  setMode    @3 (mode :TerminalMode) -> (accepted :Bool);
  windowSize @4 () -> (columns :UInt16, rows :UInt16);
  readiness  @5 () -> (readable :Bool, writable :Bool);
  claimForeground @6 (controller :TerminalForeground) -> (accepted :Bool);
  releaseForeground @7 () -> (accepted :Bool);
}
```

**The methods are on `Stream` rather than on a second interface.** A descriptor is a `Stream`
(`services/output.md`), and asking what a descriptor is has to be a question a caller can put to the
thing it holds. A stream that is not a terminal -- a pipe, a captured stream in a test -- answers
`terminal = false` and refuses `setMode`, which is `ENOTTY` and is what `isatty` has always meant.

**And `isatty` is what asks it.** `library/base-cpp/files.cpp` answered every stream-backed descriptor as a
character device for a while, because it had no way to tell one stream from another and stdio has
to be told something. So `cmd | cat` told `cat` that a screen was watching, and a command that lays
its output out differently for a person did it into a pipe. The answer to `mode` is what separates
the two now, asked of each of the three once and kept: a terminal is a character device and
anything else is a FIFO, which is what a pipe is.

**Four fields, because four is what is implemented.** `canonical` and `echo` are the two the line
editor changes. `signals` and `minimum` are carried so that a caller's `tcgetattr`, its edit, and
its `tcsetattr` round-trip -- a program restores the mode it found, and a field the console dropped
would be a field the program cannot put back.

**A mode change carries what was typed.** Somebody who typed ahead while a program was starting
typed it at this terminal, and which discipline the program then asked for is not their business. So
the queue moves rather than being dropped: committed lines and the line being edited become bytes on
the way into raw mode, and bytes become lines again on the way out, with either terminator ending
one.

**Who restores it.** zsh restores the mode it found when it exits. A program that dies without
doing so would leave the console raw and the next program with no line discipline, so the console
restores the canonical default when the connection that last set the mode closes. The mode is
shared, but it does not outlive the caller that asked for it.

## What raw mode is not

Named so that their absence is a decision.

**Signal generation from a key.** `ISIG` recognizes `^C`, but it does not ask the kernel to deliver
anything. At a prompt it becomes an explicit answer to the pending terminal read. While an
external command owns the foreground, it becomes an event on the controller channel that command's
shell installed. `^Z`, process groups and background jobs remain absent.

**`VTIME`, and therefore `KEYTIMEOUT`.** A read waits for `minimum` bytes and has no deadline. The
one visible consequence is that pressing Escape on its own leaves the editor waiting for the next
key before it can tell an Escape from the start of a sequence. Arrow keys are unaffected: one key
event produces all three bytes at once, so they are already in the queue together.

**Flow control, and the rest of `c_iflag`.** No `^S`/`^Q`, no `IXON`, no parity, no `ICRNL` beyond
what the keyboard already produces.

**Output post-processing.** The screen turns `\n` into a new line at column zero, which is `ONLCR`,
and that is all. Nothing translates on the way out, and nothing is buffered on the way out beyond
the one flush per write the console already does.

**Control characters the screen has no cell for.** Newline, carriage return, tab and backspace are
the four it draws with, and escape begins a sequence; every other byte below a space, and delete,
is consumed by the parser. The bell is the one programs actually send -- ZLE rings it when a
completion has nothing to offer -- and there is no speaker to ring, so it does nothing. Drawing it
is the alternative, and a face with an outline for every codepoint draws its missing-glyph box:
that is a square in the middle of the line every time a completion comes up empty.

**Taking the wrap where the glyph was drawn.** A glyph in the last column leaves the cursor on it
and owes a line break, which is taken when the next glyph arrives rather than when the column was
filled. A line ends because something follows it, not because it reached the edge: a program that
writes across the whole of the bottom row -- which is what a status line at the foot of the screen
is -- never asked for the row above it to move, and taking the wrap early would scroll the screen
out from under everything the program had just drawn.

## The screen changes size

The mode is the display's and not the console's. `drivers/display.capnp` reports one and says which
generation it is; the console asks once at startup and then holds a `watch` call open for the next
one, exactly as it holds a `read` open on the keyboard. A window somebody drags is a stream of
those.

What a resize is, here, is a rearrangement rather than an erasure. `Screen` keeps a `Cell` per
character -- the byte and the two colors it was drawn in -- so a new mode is a new grid filled from
the old one and repainted, not a screen that goes black every time the window moves. Two rules
about which cells survive:

- **The top is kept, unless the cursor would go with the bottom.** Rows are carried from row zero
  down; a screen that shrank past the row the cursor is on scrolls up by exactly enough to keep it.
  Growing adds blank rows below and moves nothing.
- **Lines are not laid out again.** A cell carries no record of whether the break above it was a
  wrap or a newline, so a narrower screen loses the ends of long lines rather than folding them. A
  flag per row is what would fix that and is not here.

The grid sits at the top left of the mode, and a mode is a window's size in pixels -- rarely a whole
number of 16x32 cells. What is left over is a strip down the right and along the bottom, and the
rule for it is that **the last cell in a direction owns the strip beyond it**: painted with it,
erased with it, and flushed with it. Anything else is a border that changes color at a different
time from the screen it borders.

### And the program hears about it

A program blocked reading the terminal is the one thing a console can reach that is not asking it
anything, so that is where this is delivered. `Stream.read` answers with bytes or a `ReadEvent`; a
resize answers `windowChanged`, and `library/base-cpp/files.cpp` turns that into `SIGWINCH` followed by
`EINTR`, calling whatever handler the program registered through `sigaction`. `library/base` keeps
those registrations -- see `<base/signal.h>` -- which it previously accepted and discarded.

This is not signals arriving. Nothing is masked, nothing interrupts a running thread, and the only
delivery points are explicit terminal read events. The resize event is enough that zsh's own
`SIGWINCH` handler runs, calls `adjustwinsize`, asks `TIOCGWINSZ` and redraws its line at the new
width -- with zsh unmodified. Nothing typed is lost across it: the line discipline's buffer is in
`Input` and not in the pending call, so a reader that asks again gets what it would have got.

The same path answers `interrupt` for `^C`. The file library synchronously calls zsh's recorded
`SIGINT` handler on the reading thread and returns `EINTR`; no other thread or call can receive it.
Canonical `^D` is not an event: it makes a partial line readable without a newline, or makes one
empty read when the line is already empty. In raw mode it remains byte `0x04`, which is how ZLE
implements both delete and end of input.

### And an external command hears about Ctrl-C

A shell claims foreground control by giving `Stream.claimForeground` a channel implementing
`TerminalForeground`. The claim belongs to that particular stream connection: another claim
replaces it, an explicit release removes it, and closing the connection removes it. This is a
capability for one terminal, not a process-global registration.

While the claim exists, `^C` is sent as `TerminalForeground.interrupt` instead of as a read event.
The terminal does not know about processes. zsh's controller runs on its existing port executor and
uses the process handles it retained to terminate every foreground child with status 130. A child
blocked in the kernel may be woken so termination can complete, but no interrupted syscall result
or handler reaches that child's user space. Repeated events are harmless, and zsh releases the
claim before it reads the next prompt.

This leaves the syscall boundary unchanged: port waits and futex waits are still the only blocking
operations. Both kinds of Ctrl-C delivery are ordinary RPC events whose waits are implemented by
the existing executor, not POSIX signals or a new kernel object state.

## The escape sequences are ours to choose

`ports/zsh/termcap.c` is our own termcap. Nothing on this system reads a terminfo database, so the
capability set the shell is told about and the sequences the screen understands are two halves of
one decision rather than an emulation of somebody else's terminal.

The cursor set is small, and it is exactly what a line editor needs:

| Sequence | Meaning | Capability |
|---|---|---|
| `\b` | cursor left one, without erasing | `le`, `bc` |
| `ESC [ n A` `B` `C` `D` | cursor up, down, right, left by n | `up` `do` `nd` `le`, `UP` `DO` `RI` `LE` |
| `ESC [ n G` | cursor to column n | `ch` |
| `ESC [ n ; m H` | cursor to row n, column m | `cm` |
| `ESC [ K` | erase to end of line | `ce` |
| `ESC [ J` | erase to end of display | `cd` |
| `ESC [ H` `ESC [ 2 J` | home, and clear the screen | `cl` |

The screen also understands ANSI Select Graphic Rendition color. `ESC [ m` and `ESC [ 0 m` reset
both colors; `39` and `49` reset the foreground and background separately. `30` through `37` and
`40` through `47` select the basic palette, and `90` through `97` and `100` through `107` select its
bright half. `38;5;n` and `48;5;n` address the xterm 256-color palette, while `38;2;r;g;b` and
`48;2;r;g;b` use RGB directly. Several semicolon-separated operations can share one sequence.
Unsupported graphic attributes are ignored independently, so `ESC [ 1;31 m` is red without being
bold. The colon spelling of extended colors is not part of this terminal.

`Co` reports 256 to zsh, `AF` and `AB` describe the indexed foreground and background forms, and
`COLORTERM=truecolor` tells programs about the form termcap cannot express. Those color strings are
the only parameterised capabilities, so `tgoto` expands their single decimal value rather than
interpreting the rest of terminfo's expression language. Everything else a termcap can name --
insert and delete character, insert and delete line, standout, underline, bold, save and restore
cursor -- answers null, and both `init_term` and `zle_refresh.c` cope by redrawing what a cleverer
terminal would have shifted.

**`\b` moves and does not erase.** The screen erases with it today, which is why Backspace echoes
one byte and looks right. A terminal's `le` is `\b` and a line editor moves the cursor left with it
constantly, so the two cannot both be true: `\b` becomes a move, and erasing becomes `\b \b` in the
one place that meant to erase.

**The cursor becomes visible.** Nothing draws one today, which is invisible while the cursor is
always after the last thing printed and useless the moment it is not. It is the cell under the
cursor drawn inverted, put on the screen with the drawing it follows and lifted before anything else
is drawn.

**What goes to the display is the rows that changed.** Not the span between the first and the
last: a screen editor redraws the line its cursor is on and the status line at the foot of the
screen and nothing in between, so a span would put most of the screen on the display every time the
cursor moved a row. Each run of changed rows is a message of its own, because a round trip costs
less than copying the rows that did not change.

**And one rectangle is on its way at a time.** The device takes one per round trip and refuses a
second while one is in flight, and more than one thing here draws: a caller's write and a key from
the keyboard are separate coroutines, and a key arrives while a write is still waiting. A flush that
finds one already running leaves its rows marked and returns, and the one running goes round again
until nothing is marked. A row is marked clean before its rectangle is sent rather than after, so
that drawing which lands while the rectangle is in flight is carried by the next one instead of
being taken as already shown.

**Moving the cursor is not drawing.** A write that only moved it does not reach the display at all.
Moving it is what a program does on the way to drawing, and a frame arrives as several writes: vi
begins every one of them by sending the sequence for the top left on its own. Showing that write
would put a cursor at the top of the screen for as long as the frame it introduces takes to arrive,
and would spend a message on the display saying so -- so the cursor goes on where the drawing left
it, in the same message as the drawing.

**Except when the move is all there is.** A caller that moved the cursor and then waited to be typed
at has nothing else to show, and a read that nothing can answer is what asks for it.

## The keys

`drivers/keyboard.capnp` names keys, not scan codes, and it stops at letters, digits, punctuation,
Enter, Tab, Backspace, Shift and Caps Lock. A line editor needs the rest of what a keyboard has:
Control and Alt, Escape, the four arrows, Home, End, Insert, Delete, Page Up and Page Down.

They are appended to the enum rather than placed among the existing names, so that the ordinals
already on the wire keep meaning what they meant.

What `Input` does with them:

- **Control** folds a letter or `@ [ \ ] ^ _` to `character & 0x1f`, which is what the character was
  always called.
- **Alt** prefixes `ESC`, which is how every terminal has sent Meta since terminals had it.
- **The navigation keys** become the sequences in the table above, and Escape becomes `ESC`.

In canonical mode they do what they do today, which is nothing: the console's own line editing is
Backspace and Enter, and the keys that would need a cursor belong to whoever asked for raw mode.

## What zsh needs on top

`zsh/zle` is a module, and this port already builds one -- `zsh/main`, from `tools/zsh-port.py`. A
second one is the same three kinds of generated file (`.pro`/`.epro` prototypes, a `.mdh` module
header, an entry in `bltinmods.list`) plus the four lists `Src/Zle/zle.mdd` builds with `sed`:
`thingies.list`, `widgets.list`, `zle_things.h`, `zle_widget.h`. Upstream's `mkmakemod.sh` and
`mkbltnmlst.sh` are the specification; the port script does in Python what they do in shell, for the
reason `ports/zsh/README.md` already gives.

Two things gate it at run time and neither is obvious:

- **`zshxmods.h` has to declare the module linked.** `zleentry` only reaches
  `load_module("zsh/zle")` when `LINKED_XMOD_zshQszle` is defined. Without it the shell builds, the
  module is registered, and the editor is never asked for.
- **A console stream has to be read *and* write.** `init_io` takes the tty from `dup(0)` only if
  `fcntl(0, F_GETFL)` says `O_RDWR`. The descriptor table answers `O_RDONLY` for descriptor 0
  because that is the direction it is read in, and a terminal is one object in both directions, so
  it has to say so. When it does not, `SHTTY` stays -1 and zsh clears `USEZLE` before anything else
  in this document matters.

## What is not here

**Programmable completion.** `zsh/complete` and `zsh/compctl` are now linked in, so the editor's
default TAB binding completes command names, shell names and paths. The larger `compinit` function
tree and its supporting `zsh/complist`, `zsh/computil` and `zsh/zleparameter` modules stay out, so
there are no command-specific option or argument descriptions.

**Persistent history.** The editor walks the history zsh keeps in memory. Writing it to a file and
reading it back needs `HISTFILE` on a volume that survives a boot, which now exists, and is a
separate decision about where a shell's state lives.

**More than one terminal.** One keyboard, one screen, one mode. A second terminal is a second
`Input` and a second `Screen`, which is a question about windows and not about terminals. The
screen changing size is not: that is already here, and is most of what running one in a window
would need from this side.

**Reflowing wrapped lines.** See above. A resize truncates what a narrower screen cannot hold.

**A pty.** Nothing here lets one program be the terminal for another. `Stream` is the interface a
pty pair would have, and the mode methods are the half of it that would move, but nothing needs it
until something can run a program inside a window.

**Scrollback, alternate screens, mouse reporting.** Each is a thing to add when something asks.

## Phases

| | | |
|---|---|---|
| 0 | This document | done |
| 1 | The keys, the mode, and a raw path through `Input` to `tcsetattr` | done |
| 2 | An escape parser, a non-destructive `\b`, and a cursor on the screen | done |
| 3 | `zsh/zle` built as a second linked-in module | done |
| 4 | A termcap entry for `TERM=xterm-256color`, and the editor end to end | done |
| 5 | Core command, shell-name and path completion from TAB | done |

A second line editor has since run against it. CPython's `_pyrepl` -- history, completion and
multi-line editing -- works on this console with nothing added to it, which says that the three
real `c_lflag` bits here are enough for a full-screen editor and not merely enough for the one
this document was written for. What it needed was the *name*: it keys its built-in capability
tables by `TERM`, and a console calling itself something nobody else uses is one such a program
has nowhere to look up. That is why `TERM` is `xterm-256color` rather than a name of this
console's own -- see `ports/python/README.md`.

Phases 1 and 2 are the console being a terminal and are useful on their own: they are what any
program that wants a key before Enter or a cursor somewhere else has always needed, and both are
testable without a shell. Phases 3 and 4 are the shell being an editor, and neither can be checked
until the other is done -- the module has nothing to drive without the terminal, and the terminal
has nothing driving it without the module. Phase 5 builds on that editor and does not change the
terminal protocol.
