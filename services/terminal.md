# Terminal behavior

The Terminal is a terminal emulator: it runs one program on the slave end of a
[pseudoterminal](#pseudoterminals) and holds the master end, turning key events into the bytes a
terminal sends and drawing what it reads back through an escape parser into a text grid in a
compositor window. The program uses its terminal through libc descriptors. Input arrives from the
compositor's window events; window configuration determines the grid dimensions.

`Keys`, which turns key events into bytes, and `Escape` are separate from display code so their
behavior can be tested without a window, as is the line discipline in
[discipline.h](../library/base-cpp/discipline.h), which belongs to the pseudoterminal rather than
the Terminal. The Terminal draws its cells, scrolling and cursor with
[Skia drawing support](../library/drawing/README.md).

For independent terminal windows and child environment handling, see
[Terminal launches](../apps/shell/README.md#terminal-launches).

## Settings

The Terminal's settings are the `apps.terminal` domain
([settings.json](terminal/settings.json), installed as
`/Desktop/Settings/Apps/Terminal.schema.json`; see
[library/settings.md](../library/settings.md#application-domains)). What a person changes is
kept in `/User/State/Terminal/Settings.json`.

| Key | Effect |
|---|---|
| `program` | What runs when the Terminal is given no program, zsh by default. Read at start. |
| `editor` | What runs on a file the Terminal is [opened with](#opening-files), [Vim](../ports/vim/README.md) by default. Read at start. |
| `lineArgument` | What the editor is given before the file to start at a line, with `{line}` and `{column}` filled in: `+{line}` by default, as most editors take. Empty for one that cannot be told. Read at start. |
| `profile` | The [sandbox profile](../library/loader.md#sandbox-profiles) the program runs under, Full access by default; `Terminal --profile <name>` names another for one window. A profile that cannot be read runs nothing. Read at start. |
| `scheme` | The color scheme in `schemes` the window draws in, `Lamplight` by default. |
| `schemes` | Color schemes by name: default text and background and the sixteen ANSI colors. |
| `scrollback` | Rows kept to scroll back to, 4,096 by default. |
| `keepScrollback` | Whether what a Terminal shows is written to disk while it is open, to come back [after a restart](#after-a-restart). On by default. |
| `keepOpen` | Whether a window opened for one program, as from the launcher, stays open once the program succeeds ([`--hold`](../apps/shell/README.md#terminal-launches)). One that fails always stays. On by default. |
| `tables` | Whether what commands describe as tables is [drawn as tables](#tables) rather than text. On by default. |
| `wheelRows` | Rows one wheel notch scrolls, three by default. |
| `shortcuts` | Keys for the [commands](#menu) in place of their own, by id; see [rebinding](../library/ui/commands.md#rebinding). |

**Settings** in the Terminal's [menu](#menu), or Super+,, shows them in a window of their own,
floating, the form the Settings window uses over this one domain; the schemes are a map there, to choose,
add and remove. The window is a program of its own, `Terminal --settings`, which the Terminal
launches through the Loader, so it stays open when the Terminal that opened it closes. While the
one a Terminal opened is still open, asking that Terminal again opens no other; another Terminal
opens one of its own. Each running Terminal follows the file, so a change of scheme
recolors the screen and its scrollback at once, and fewer scrollback rows drop the oldest at
once. A scheme name no scheme has, or a domain that will not open, leaves the built-in colors,
which are the `Classic` scheme's. The system ships three schemes:

- `Classic`, the VGA text-mode colors on black.
- `Paper`, black on white.
- `Lamplight`, warm text on a deep blue-gray. Every color but `black` is at least 4.5:1
  against its background by the WCAG contrast formula (`brightBlack`, for de-emphasized text,
  is the lowest at 4.65:1; the rest are 5.7:1 or more), and `black` text is at least 3.7:1
  on every other color.

A person's own schemes add to these, and `Settings remove 'apps.terminal.schemes.Paper'`
removes a shipped one.

The font is the system's `fonts.monospace` appearance setting; see
[Resizing and presentation](#resizing-and-presentation).

## Opening files

The Terminal declares that it opens text, `text/plain`, so the [Open service](open.md#handlers)
offers it for any text file, after the [Editor](../apps/editor/README.md), which declares text too
and comes first by name, unless a person chooses the Terminal for a type with Open With. Opened with
a file and given no program, it runs its `editor` setting
on the file's path, after `lineArgument` when the intent names a line, under its sandbox profile as
it runs any program, and ends when the editor does. Only the first file of the intent is edited.
The file is in the Terminal's view, as an opened program's given files are; the editor sees it
under Full access, but under a profile whose view leaves it out it does not.

It declares that it opens folders too, `inode/directory`, which [Files](../apps/files/README.md), first
by name, still opens unless a person chooses otherwise. Opened with a folder and given no program, it
starts its shell there, as Open Terminal Here in Files does.

Super+Shift+O sends the selection to the Open service to be [plumbed](open.md#plumbing), so a path a
compiler printed, `src/main.cpp:42`, opens in whatever opens C++ source, at that line where the
application can start at one. A relative path is taken from the program's working directory, which
the program names with OSC 7 (`ESC ] 7 ; file://host/path ST`, the path with `%XX` for any byte),
as the system's zsh startup file does before each prompt; nothing else tells the Terminal one. The
Terminal names its program as whose files the text names, so a file is opened if the program sees
it, whether or not the Terminal does. With nothing selected, Super+Shift+O does nothing.

## Menu

The Terminal's window has an [application menu](../library/ui/launcher.md#application-menus),
which its caption icon and Super+M open, listing its [commands](../library/ui/commands.md), whose
keys the Terminal takes before the program it runs sees them:

| Command | Id | Keys |
|---|---|---|
| Copy, Paste | `copy`, `paste` | Super+C, Super+V; see [Copy and paste](#copy-and-paste) |
| Find, Find Older, Find Newer | `find`, `find-older`, `find-newer` | Super+F, Super+G, Super+Shift+G; see [Finding text](#finding-text) |
| Previous Prompt, Next Prompt | `previous-prompt`, `next-prompt` | Control+Shift+Up, Control+Shift+Down |
| Select Output | `select-output` | Control+Shift+O |
| Pick from Screen | `pick` | Control+Shift+Space; see [Picking from the screen](#picking-from-the-screen) |
| Next Error | `next-error` | Control+Shift+E; see [Picking from the screen](#picking-from-the-screen) |
| New Terminal Here | `new-terminal` | Control+Shift+N |
| Settings | `settings` | Super+, |
| Close | `close` | Super+W; ends the program too, as closing the window any other way does |

Previous Prompt, Next Prompt, Select Output and New Terminal Here are
[shell integration's](#shell-integration). Copy and Paste run from their keys are carried out in order
with the keys typed around them, and Super+X copies as Super+C does; while the find bar has focus,
Super+C, X, V, A and Z edit its text instead. Choices made in the menu are kept in
`/User/State/Terminal/Menu.json`. The menu's requests and the commands' keys reach the Terminal's
window and never the program it runs.

## Shell integration

A shell tells its terminal where its commands are with OSC 133, `ESC ] 133 ; ` and a letter:

| Mark | Means |
|---|---|
| `A` | A prompt begins here. |
| `B` | The prompt ended; what is typed next is the command. |
| `C` | The command began running; its output starts here. |
| `D ; status` | The command finished with this exit status, which may be left out. |

Other letters are ignored, as is what follows the letter or the status, but for the time a command
took, which the Terminal writes for itself [to come back with](#after-a-restart). The system's zsh startup
file ([zshrc](../ports/zsh/zshrc)) writes them, the prompt's marks inside its `PROMPT`.

A prompt that ran no command is forgotten when the next prompt begins, so pressing Enter on an empty
line leaves no stop, and neither does a prompt redrawn for a window change. A `D` without a `C` is
ignored for the same reason. The marks are kept for a command's prompt line: those on rows a
program erases are forgotten, as are those on rows that expire from scrollback. A command whose output
is erased in part, as by Control+L, ends where the erased part began.

A prompt marked at the first column begins a line of its own, though zsh fills the row above to its
edge to reach it.

**Control+Shift+Up** and **Control+Shift+Down** (**Previous Prompt** and **Next Prompt** in the
[menu](#menu)) move to the prompt before or after the one last moved to, or from the view when none
was: a bar at the left of the row marks it, and the view scrolls only if the prompt is out of view.
From the live screen the first move goes to the last command run, not the prompt being typed at. Past the newest
command the view returns to live output; so does typing.

**Control+Shift+O** (**Select Output** in the menu) [selects](#copy-and-paste) what the command last
moved to wrote, or with none moved to, what the last command to write anything wrote. A command
still running is selected to the cursor. The selection leaves out the line break ending the output.

The cells past a finished command's last typed row show its mark, which says how it ended: a check
mark for 0 in the scheme's `brightBlack`, or a cross and the status in its `brightRed`. Before that,
in `brightBlack`, is how long it took, from a second up: `2.3s`, `42s`, `3m 04s` or `1h 02m`. The mark is
in blank cells only, at the right edge with a clear column before it. Where the row's text leaves too
little room the time goes, and then the mark. It is not part of the row's text and is neither copied
nor selected.

Clicking a mark opens a menu for its command:

| Item | Does |
|---|---|
| Copy Command | Copies what was typed. |
| Copy Output | Copies what Select Output selects. |
| Open Output in Editor | Writes the output to a file and opens it in the application for text. |
| Run Again | Types the command at the prompt and leaves Enter to the person, as [a table's buttons](#tables) do. Off while a command runs, and for one that is more than a line, `shutdown` or `sysinstall`. |

The file is in `/User/State/Terminal/Output`, named for the command. One a day old is removed when
another is written ([outputs.cpp](terminal/outputs.cpp)).

While the top of the view is in a command's output and the command itself is above it, the command is
pinned over the first row: the first line typed, and its mark. Clicking it goes to the command, as
Previous Prompt does. Moving to a line keeps it clear of the pinned one.

The [scrollbar](#scrollback-and-view-navigation) has a red tick for each command that failed, where
its prompt is in what the bar scrolls through. One ended with Control+C or stopped with Control+Z did
not fail.

A click in what is being typed at a prompt moves the cursor there: the Terminal types Left or Right
once for each character between. It does so where the program reads keys one at a time and has not
asked for the [mouse](#mouse-reporting), in the live view, for a single click that selects nothing
and without Control, Shift or Alt. A click on a row below the cursor's counts only where the text wraps
onto it, since a shell may show a list there.

The directory a program names with OSC 7 ([Opening files](#opening-files)) is where
**Control+Shift+N** (**New Terminal Here** in the menu) starts another Terminal, its shell having the
window's sandbox profile; before any OSC 7 it starts where this Terminal started. Under Full access
the new Terminal is an application of its own, as one opened from the desktop is, and comes back
[after a restart](#after-a-restart) too. Under any other profile it is not.

## Status

The window has a [status](status.md) when what runs in it has something to say. The Terminal reads it
from what programs write, so it is the same for a command in Linux or at the other end of `ssh`, and
[reports.h](terminal/reports.h) decides it.

| The Terminal sees | Status |
|---|---|
| A [marked](#shell-integration) command that ran for 10 seconds ends with 0 | New, "ninja finished" |
| It ends with anything else | Failed, "ninja failed, status 1" |
| It ends with 130 or 148, as Control+C and Control+Z leave it | None |
| OSC 7501, a program's state: `working`, `blocked`, `done` or `error` | Working, Waiting for you, New or Failed |
| OSC 9;4, a program's progress | Working, with the progress |

A running command is not by itself Working, since `vim`, `ssh` and `tail -f` run for hours and nobody
waits for them. A command is called by the name of its program: what was typed, past variables set
for it, a `cd` before it and a program such as `sudo` that runs another, and "Command" where that
leaves no name, as for a loop. A program the window was opened with, and kept open for with `--hold`,
is a command too. Nothing in a Terminal is time-critical.

The most urgent of these is the window's, and of several in one state the latest, but for Working the
record the others are beneath. Looking at the window forgets every ending, and so does the next
command the one before it.

### Program status

OSC 7501 is [an open sequence](https://www.superlogical.com/rex/docs/build/program-status) by which a
program says what it is doing, as pairs of a key and a value:

`ESC ] 7501 ; state=blocked:kind=permission:app=terraform:msg=QXBwbHk/ ST`

Each report replaces the record its `id` names, and `state=clear` removes that and those beneath it, or
every one when it names none. The line is `msg`, after `title` where it has one, and otherwise says
what the state means for the program's name: its `app`, that of the record above, or the command's.
At most 256 records are kept, the one unchanged for longest going first. A prompt ends whatever was
still working, waiting or idle, and `ESC c` all of them.

When a command's last word was its own `done` or `error`, that stands in place of the shell's mark.
Progress from OSC 9;4 counts only until the first OSC 7501 report. `ESC ] 7501 ; ? ST` asks which
states and kinds are understood, and is answered as input.

## Links

OSC 8 makes the text written after it a link: `ESC ] 8 ; params ; URI ST` begins one and an empty
URI ends it, as does the next prompt a shell [marks](#shell-integration). The parameters, such as an
`id` joining a link's parts, are ignored; cells are one link by their URI. A link's text is
underlined, faintly until the pointer is over it, when its URI is shown over the bottom left
of the text. A link leaving the top of the screen keeps its URI in scrollback.

Control+click [plumbs](open.md#plumbing) a link, as does Super+Shift+O with the selection all within one
link, or with nothing selected and the pointer over one: a `file://` URL naming this machine is
sent as its path, decoded, and any other URI as it is. So a link goes through the same rules as a
selected path or URL, and opens in what the person chose for it. A URI longer than plumbing takes is
not sent. A click without Control selects as it would anywhere.

At most 8,192 distinct URIs of 1 MB in all are kept, the unused freed when that is reached; a link
that still does not fit is drawn as plain text.

## Picking from the screen

The Terminal finds what plain text names by its looks ([targets.h](terminal/targets.h)):

| It finds | As in |
|---|---|
| A URL | `https://example.com/a?b=c` |
| A file, with a line and column where they are given | `src/main.cpp:42:7`, `main.c(12,5)`, `File "main.py", line 12`, `~/notes`, `/etc/hosts` |
| A commit | `cdd547f`, from 7 characters of lower-case hexadecimal up, a digit and a letter among them |
| An address | `10.0.0.1`, `fe80::1`, `person@example.com` |

Nothing checks that a file is there, since the shell may see files the Terminal does not. A name with
no directory is a file by a common extension, as `notes.txt` is and `example.com` is not. A relative
path is taken from the directory its command ran in, or the one that `make` or `ninja` last said it
was entering above it. A URL or path that wraps onto the next row is one. What is in a
[table](#tables) is left to the table's own buttons.

**Pick from Screen**, Control+Shift+Space, puts a label of one letter over each of these in view and
over each [link](#links), or two letters when there are more than 26. The same thing has the same label
wherever it is. Typing the label opens it, as [Super+Shift+O](#opening-files) would. With Shift held it
copies it instead, and with Alt it types it at the prompt, a path without its line. A commit or an
address is copied either way. Escape, a click, scrolling or the same keys again take the labels away.

**Control+click** on a URL or a file opens it, and while Control is held the one under the pointer is
underlined. In a program that has asked for the [mouse](#mouse-reporting) it takes Shift as well.

**Next Error**, Control+Shift+E, opens the first place in a file, one with a line, that the last
command's output names, and selects it in the output. Again, it goes on to the next, and after the
last to the first. A place named twice counts once. With a prompt [moved to](#shell-integration) it goes
through that command's output.

## Tables

`ps`, `df` and `ls` describe what they write as a table
([commands' output](../library/description/README.md#commands-output)), and the Terminal draws it as
the toolkit's own [table](../library/ui/README.md#tables), in the desktop's font and colors, in place
of lines of text. Pressing a header sorts the rows, however long ago the command ended. A table has no
keyboard: that stays the program's.

Under a table are buttons for what can be done with the row chosen: **End** for a process, **Go
There** for a volume and **Open** for a file. A button types its command at the shell's prompt,
`kill 412` for instance, and never runs it: a person presses Enter, or clears it. A second press on a
row types the first button's. The buttons work only while a shell waits at a prompt it
[marked](#shell-integration). The command goes after whatever has been typed there, except that one a
button typed, left as it was, is replaced. A file is named as the command that listed it wrote it, and
by its whole path once the shell has moved to another directory.

A table is output like any other: it keeps its place among the lines around it and goes into
scrollback. It takes the lines its rows would, with columns as wide as what they hold, cut to the
window's width with the widest first. [Finding text](#finding-text) finds its rows, and moving to a
match chooses the row. A [selection](#copy-and-paste) takes in a table whole, as the text its command
gave with it. Output written over a table's lines leaves those above them, and none of it where its
first is written over.

The text is shown in place of the table on an [alternate screen](#the-alternate-screen), between
[margins](#margins), and with the `tables` setting off, which also has commands write only text from
then on.

Any output can hold a table, a file shown with `cat` or another computer's included. What a table
holds is checked before it is drawn, and one that is not sound, or past the limits commands keep to,
is dropped. Neither a button's command nor what it names can hold a control character.

[table.h](terminal/table.h) draws one table and [tables.cpp](terminal/tables.cpp) keeps them among the
screen's rows.

## Finding text

**Super+F** (**Find** in the [menu](#menu)) opens a bar at the top right of the window, over
the text, holding a field, a count of what was found and **Older** and **Newer** buttons. It searches
all of the scrollback and the screen as you type. A search ignores case unless what is typed holds a
capital; it matches across a row that wrapped, but not across a line break. The bar stays open until
Escape, or its close button, ends the search. A press in the text gives the keyboard back to the
program with the bar left open; Super+F, or a press in the field, moves it back.

Enter or **Older** moves to the next match toward older output, and Shift+Enter or **Newer** to the
next toward newer, wrapping at either end. Super+G and Super+Shift+G (**Find Older** and **Find
Newer** in the menu) do the same wherever the keyboard is, and open the bar when it is closed. The count, such as `3 of 12`, runs from the newest. The
match moved to is [selected](#copy-and-paste), so Super+C copies it and it stays selected when the
search ends; the view scrolls it clear of the bar. Every other match in view is tinted
the appearance's `selectionRow` color. Output keeps being searched, and the count kept current, while the bar is open.

Super+C copies the field's selection when it has one and the screen's selection otherwise; Super+V, X,
A, Z and Shift+Z act on the field while it has the keyboard.

## Pseudoterminals

A pseudoterminal is a pageset and an event pair, like a [pipe](files.md#pipes), with nothing
serving it: two rings, the line discipline's state and the window size, all in the pages
([pseudoterminal.h](../user-include/base/pseudoterminal.h)). Holders of the master end hold
one end of the pair and holders of the slave end the other, in any number of processes, and the
C library copies in and out of the rings itself
([terminals.cpp](../library/base-cpp/terminals.cpp)). Pseudoterminals have no names outside the
process that made them.

- What the master writes goes through the [line discipline](#modes-and-reads), which runs in the
  master's process as it writes: what it lets a reader have goes into the input ring, and its echo
  into the output ring. A master write takes only what fits, or waits for room unless it is
  nonblocking; in canonical mode what is typed past a full line or queue is dropped.
- What the slave end's holders write goes into the output ring, which the master reads. A write
  of up to 4,096 bytes goes in whole.
- Either end may read and set the mode with `tcgetattr` and `tcsetattr`, or with `ioctl`'s
  `TCGETS`, `TCSETS`, `TCSETSW` and `TCSETSF` as on Linux; it belongs to the pseudoterminal, so a
  change affects every reader. Either end may set the window size with
  `TIOCSWINSZ`, which the master normally does, and either reads it with `TIOCGWINSZ`; it is zero by
  zero until set, which the C library reports as 80 by 25.
- Both ends are terminals to `isatty` and `fstat`, which reports a character device whose inode
  identifies the pseudoterminal. Each end's readiness is on its own event, for
  [polling](files.md#readiness-and-poll): the slave end is readable when a read would return, as
  the mode decides, and writable while 4,096 bytes fit in the output ring; the master end is
  readable while output is buffered and writable while 4,096 bytes fit in the input ring.
- Closing every descriptor on one end, by whichever processes held it, is a hangup at the other.
  The slave end then reads the end of input once nothing more is readable, writes fail with `EIO`,
  and `poll` reports both directions ready, as for a [standard stream whose far end has
  gone](output.md#standard-streams). The master end reads what was written and then the end of
  input.

A process makes one with `openpty()` ([pty.h](../library/base/mlibc/include/pty.h)), which gives
a descriptor on each end, or with `posix_openpt()`, which gives the master end; `ptsname()` then
names a path under `/dev/pts` that opens the slave end in that process only, until the slave end
has been opened and every descriptor on it closed. `grantpt()` and `unlockpt()` succeed. A program
in C++, such as the Terminal, can hold a master end as
[`base::Pseudoterminal`](../user-include/base/pseudoterminal.h) instead, which never waits and
also says whether a reader of the slave end is waiting for input.

A child is given an end as handles to the pages and to the event, through `Loader.launch`'s ring
fields, which carry a pipe end the same way ([loader.capnp](loader/loader.capnp)). The Terminal
gives its program the slave end as all three standard streams; launchers pass a descriptor on
either end to a child as it is, as they pass a pipe end, and its C library makes the descriptors
one end shared by all three, as a shell's three descriptors on a terminal share an open file
description elsewhere. The first standard stream that is a slave end is the process's terminal,
which `/dev/tty` opens. There are no process groups; the master's process tells one process, the
terminal's session, of [interrupts and window changes](#interrupts-and-window-changes).

Limitations:

- Every holder can write every byte of the pages, and is held to a
  [pipe's rules](files.md#pipes) against the others: the rings' places and sizes are constants,
  copies are bounded by the rings, and the line discipline edits a copy of its line in private
  memory, its length bounded as it is copied out. A holder of the slave end can garble the
  terminal but cannot make the master's process copy outside the pages. It can still stop the
  master: a process ended while it holds one of the locks in the pages leaves it held, as does one
  that writes a lock word, and every other holder that needs that lock then waits forever. The
  master takes them when it types and reads.
- An end cannot be passed over a [local socket](local-sockets.md#what-can-be-passed), nor placed
  above standard error by `posix_spawn`.
- There is no `forkpty()`, since there is no `fork`: start a program on the slave end with
  `posix_spawn` instead.
- Each pseudoterminal is 140 KB of pages, made as they are first touched and charged to the
  process that created it.

## Modes and reads

The mode contains canonical mode, echo, signal-key handling, carriage-return translation, output
processing, newline translation and a minimum read size; `tcgetattr` reports them as `ICANON`, `ECHO`,
`ISIG`, `ICRNL`, `OPOST`, `ONLCR` and `VMIN`, beside fixed flags and control characters that
`tcsetattr` cannot change. A new pseudoterminal has every flag set and a minimum of one. Changing
canonical mode preserves queued input, converting buffered lines to raw bytes or raw bytes to lines. The mode stays as it was last set when the program that
set it exits; zsh sets its own before each prompt.

A key sends the same bytes in every mode of the line discipline. What a key types is the text its
event carries, from the compositor's keymap ([keyboard text](windows.md#keyboard-text)); Tab types a
tab, and with Shift sends `ESC [ Z`, as xterm's does. Enter sends a carriage return and Backspace
DEL (`0x7f`). Control with a key typing one ASCII character
produces its control byte; Alt prefixes Escape. Navigation keys and F1 to F12 produce terminal
escape sequences, the function keys xterm's. An arrow, Home or End held with Shift, Alt or Control
carries the modifiers as xterm's does, `ESC [ 1 ; m` and the key's letter, where `m` is one more
than Shift (1), Alt (2) and Control (4) added together: Alt-Left is `ESC [ 1 ; 3 D`. Pressed alone,
those six keys send `ESC [` and their letter, or `ESC O` and it while a program has asked for
[application cursor keys](#modes). The keypad's Enter is Enter. The keyboard schema
carries named keys rather than device scan codes. A program that asks for
[more of the keys](#the-keyboard-protocol) has them sent in another form.

The line discipline then works on those bytes, from the Terminal or any other master. Canonical
mode edits a line: DEL removes a whole UTF-8 character, Ctrl-U (`0x15`) removes the whole line,
and a carriage return or newline commits it with a newline. Ctrl-D (`0x04`) makes a partial line
readable without a newline, or completes one empty read if the line is empty. A read returns at
most one line. A line holds at most 4,096 bytes with its newline; what is typed past that is
dropped, and at most 1,024 complete lines wait unread. An escape sequence written in one piece,
and any other control character, is dropped, so a navigation key or a Control combination does
nothing to the line. Raw mode passes every byte as it comes, Ctrl-D included, except that with
`ICRNL` a carriage return becomes a newline, so Enter reads as `\n` unless a program clears it, as
`cfmakeraw` does. Canonical mode ends a line at a carriage return whether `ICRNL` is set or not.
With echo on, canonical mode shows what it keeps and erases what is removed (`\b \b` for each
character), and raw mode shows bytes as they are queued.

`VMIN` is retained in the mode but not enforced: raw input is readable as soon as
bytes are queued. There is no `VTIME` deadline, so an isolated Escape can leave a
line editor waiting to distinguish it from a sequence.

With `OPOST` and `ONLCR` both set, each newline written to the slave end, or echoed, reaches the master
after a carriage return, so a line a program ends starts the next at the first column. The slave end
does this as it writes, in pieces the output ring takes whole. A program that clears either, as
`cfmakeraw` does, has its output passed as it is: `ssh` does while the far end's terminal has already
put the carriage returns in. No other output is processed.

There is no software flow control, asynchronous signal masking or general termios implementation.

## Interrupts and window changes

With signal-key handling enabled, Ctrl-C (`0x03`) and Ctrl-Z (`0x1a`) in either mode drop
everything queued and the line being edited and echo `^C` or `^Z` and a newline if echo is on.
Queued input survives a window change.

The master's process then tells the terminal's *session*, the one process it was given for that,
by posting to the session's [attention object](../kernel/attention.md): an interrupt (`SIGINT`) for
Ctrl-C, a request to stop (`SIGTSTP`) for Ctrl-Z, a window change (`SIGWINCH`) when the master sets a different window size, and a hang-up
(`SIGHUP`) when the master end goes. A master held as
[`base::Pseudoterminal`](../user-include/base/pseudoterminal.h) is given its session with
`setSession`, and the Terminal gives it the program it starts, so the program hears of these
whether or not it is reading its terminal. A master held as a descriptor is given one with
`tcsetpgrp` on the master end, naming this process or a child it started with `posix_spawn`, or with
`setTerminalSession` ([files.h](../user-include/base/files.h)), which takes any process's handle.
Without a session the interrupt character only discards input. A window size set from the slave end
tells nobody.

What the session asked for with `sigaction` decides what follows, as for any other post: by
default an interrupt ends it as `SIGINT` does, which a shell reports as 130, and a hang-up as
`SIGHUP` does (129), and a window change and a request to stop are
dropped; an ignored one changes nothing; and a handler runs at the program's next blocking call,
such as the read of its terminal, which then returns `EINTR` or goes on with `SA_RESTART`. A
handler runs after the read has released the descriptor table, so it can call back into the C
library; asking for the new window size is the first thing a `SIGWINCH` handler does.

A shell is the session while it runs a command, so it passes them on, as a terminal gives its
signals to the foreground process group. zsh passes `SIGINT`, `SIGTSTP` and `SIGWINCH` to each
process of the job it is waiting for, and a stage's own action decides what follows: a program
that handles `SIGINT`, such as Python, keeps running, and one that does not ends with 130. A
request to stop suspends the job's processes whatever they handle, for `fg` or `bg` to resume (see
[Jobs](../ports/zsh/README.md#jobs)). Only the job's processes hear of them, not what one starts
in turn unless it passes them on itself. There are no process groups.

When its window closes, the Terminal posts the hang-up to its program and gives it two seconds to
end, enough for a shell to pass the hang-up to its command, before ending it.

## Screen operations

The parser accepts newline, carriage return, tab, non-erasing backspace and escape
sequences. Other control bytes, including the bell, are consumed without drawing.
Canonical Backspace echo uses `\b \b` to erase a cell.

Text is decoded as UTF-8, including characters split across writes, and the grid and
scrollback retain Unicode codepoints. Invalid UTF-8 draws U+FFFD for each malformed byte
without consuming a following control or escape. An incomplete character waits for more
bytes; a write boundary does not finish it.

Cells follow the C library's `wcwidth`, which the programs writing to the terminal count
columns with ([text](../library/text.md#utf-8-in-the-c-library)). A wide character takes its
cell and the next, and one that would straddle the right edge starts the next line, as in
xterm, leaving a blank cell that is not copied or found. A character of width zero, such as a combining mark or a zero-width joiner, joins the
character before it and is drawn with it as one shaped cluster; with nothing before it on its
line it is dropped. Writing or erasing over either half of a wide character blanks both.
Other characters take one cell. A character the monospace font lacks is drawn from another
installed font, and one no font has is drawn as the font's missing-glyph box.

| Sequence | Operation |
|---|---|
| `ESC [ n A`, `B`, `C`, `D` | Move up, down, right or left. Vertical motion stops at a [margin](#margins) |
| `ESC [ n E`, `F` | Move down or up, to the first column |
| `ESC [ n G`, `d` | Move to column n, or to row n |
| `ESC [ n ; m H` or `f` | Move to row n, column m |
| `ESC [ n I`, `Z` | Move n tab stops on or back, without drawing, as a tab moves one |
| `ESC [ 6 n`, `5 n`, `c`, `ESC [ ? n $ p`, `ESC [ ? 996 n` | Answer a [question](#questions) |
| `ESC 7`, `ESC 8`, or `ESC [ s`, `u` | Save the cursor's place, colors, style and character set, and return to them |
| `ESC [ K`, `J` | Erase line or display, with the requested mode |
| `ESC [ n X` | Erase n cells |
| `ESC [ n @`, `P` | Insert or delete n cells, moving the rest of the line |
| `ESC [ n L`, `M` | Insert or delete n rows at the cursor's, moving those below as far as the bottom margin |
| `ESC [ n S`, `T` | Scroll up or down n rows, leaving the cursor |
| `ESC D`, `E`, `M` | Move down, down to the first column, or up, scrolling at a margin |
| `ESC [ n ; m r` | Set the [margins](#margins) |
| `ESC [ n b` | Repeat the character before n times |
| `ESC [ m` | Set graphic attributes |
| `ESC [ ? n h`, `l`, and `ESC [ 4 h`, `l` | Set or reset a [mode](#modes) |
| `ESC [ > n u`, `< n u`, `= n ; m u`, `? u` | Ask for more of the [keys](#the-keyboard-protocol) |
| `ESC [ n SP q` | Draw the cursor as a block (`0` to `2`), a line under its cell (`3`, `4`) or a bar at its left (`5`, `6`). It never blinks |
| `ESC ( 0`, `ESC ( B` | Draw `_` to `~` as DEC's line drawing characters, or as themselves |
| `ESC c` | Reset: the screen blank, its modes, margins, colors and character set as they began |
| `ESC ] 0 ; title BEL` or `ESC ] 2 ; title BEL` | Change the terminal window title |
| `ESC ] 10 ; ? ST`, `ESC ] 11 ; ? ST` | Answer with a default [color](#questions) |
| `ESC ] 52 ; c ; base64 ST` | Put text on the [clipboard](#copy-and-paste) |
| `ESC ] 7501 ; key=value:… ST`, `ESC ] 9 ; 4 ; state ; percent ST` | Say what the program is [doing](#status) |
| `ESC _ describe ; writer ; more ; base64 ST`, and `last` in place of `more` for the last | Give a piece of a [table](#tables) |

An erase leaves blanks in the background color and no style. A newline moves down and keeps the
column; the [pseudoterminal](#modes-and-reads) puts a carriage return before one a program ends a line
with.

SGR supports reset, bold (`1`), dim (`2`), italic (`3`), underline (`4`), reverse (`7`) and
strikethrough (`9`), each of which its number from `22` to `29` ends, `22` ending both bold and dim;
foreground/background defaults, basic and bright ANSI colors, 256-color indexing (`38;5;n`,
`48;5;n`) and RGB (`38;2;r;g;b`, `48;2;r;g;b`). Colors may be written with colons too: `38:5:n`,
`38:2:r:g:b`, and `38:2::r:g:b` with the place of a color space.
`4:n` draws a line of another kind: none (`0`), single, double, curly, dotted or dashed (`5`); `21` is a
double one. `58` colors the line, written as `38` is, and `59` gives it the text's color again. A
screen has room for 255 colors of line, and draws any other in the text's color.
See [escape.cpp](terminal/escape.cpp) for supported attributes and parsing limits.
Unsupported attributes are ignored.
The sixteen basic and bright colors and the two defaults are the color scheme's: a cell
keeps which of them it was drawn in rather than its pixels, so a change of scheme
recolors the screen and its scrollback. Indexed colors past the sixteen, the xterm
cube and gray ramp, and RGB colors are the same in every scheme.
Bold (`1`) selects the same family's installed bold weight. Normal intensity (`22`)
and reset (`0` or empty SGR) restore the configured monospace weight. Colors reset
independently with `39` and `49`. Each cell retains its weight through scrollback,
resizing and appearance changes; switching weight does not change grid dimensions.
Dim text is drawn part of the way from its color to the background's. Italic text is the upright face
slanted, since the monospace families installed have no italic the Terminal uses. Reverse exchanges the two colors, the defaults included, when a cell is drawn.
The grid uses the maximum advance and line metrics of both faces. If the bold file
cannot be opened or sized, bold cells use the configured face. A monospace font
configured as bold uses that face for both SGR weights.

Control strings (OSC `ESC ]`, DCS `ESC P`, APC `ESC _`, PM `ESC ^` and SOS `ESC X`)
end at ST (`ESC \`) or BEL. OSC 0 and 2 set the terminal's UTF-8 window title through
[`Window.setTitle`](compositor/window.capnp); an empty title clears it. Only a
completed string changes the title. Updates queued before presentation coalesce to
the latest title, and title-only output needs no content commit. Titles containing
control bytes are ignored. OSC 7 names the program's working directory, which
[plumbing](#opening-files) takes relative paths from; one that is not a `file://`
URL decoding to an absolute path without NULs is ignored. OSC 133 marks a shell's commands, OSC 8
makes links, and OSC 7501 and 9;4 say what a program is doing; see
[Shell integration](#shell-integration), [Links](#links) and [Status](#status). OSC 52 writes the
[clipboard](#copy-and-paste). An APC string that
begins with `describe;` is a piece of a [table](#tables). Other control strings, such as iTerm2's OSC
1337, are consumed and ignored.
CAN or SUB cancels a string; an escape followed by anything other than ST starts
that sequence instead. A string longer than 4,096 bytes, or 8 MB for OSC 52, including the OSC selector
and semicolon, is consumed through its end and ignored, so none of an image or a copied
text a program sends this way is drawn. Where a terminator is lost, what follows is hidden
until the next escape sequence, BEL, CAN or SUB.

### Questions

A program may ask the terminal about itself. The answer is typed as input, so it reaches whatever
reads the terminal next.

| Question | Answer |
|---|---|
| `ESC [ c`, the kind of terminal | `ESC [ ? 62 ; 22 ; 52 c`, a VT220 with color and a clipboard to write |
| `ESC [ ? u`, which [keyboard flags](#the-keyboard-protocol) are set | `ESC [ ? n u` |
| `ESC [ 5 n`, whether it is well | `ESC [ 0 n` |
| `ESC [ 6 n`, where the cursor is | `ESC [ row ; column R` |
| `ESC [ ? n $ p`, whether [mode](#modes) n is set | `ESC [ ? n ; 1 $ y` for set, `2` for reset and `0` for a mode there is not |
| `ESC [ ? 996 n`, whether the [scheme](#settings) is dark or light | `ESC [ ? 997 ; 1 n` for text on a dark background, `2` on a light one |
| `ESC ] 10 ; ? ST`, `ESC ] 11 ; ? ST`, the default text and background colors | `ESC ] 11 ; rgb:RRRR/GGGG/BBBB`, ended as the question was |
| `ESC ] 7501 ; ? ST`, which reports are understood | See [Program status](#program-status) |

No other question is answered, `ESC [ > c` and `ESC [ > q` for the terminal's version and name among
them, and a program cannot change the scheme's colors.

### Margins

`ESC [ n ; m r` limits scrolling to rows n to m and moves the cursor to the top left; without
numbers it limits nothing. A line break at the bottom margin then moves only the rows between the
margins, and the rest stay as they are. A row that leaves the top of the screen goes into scrollback
even with a bottom margin set, except on an [alternate screen](#the-alternate-screen); one that
leaves the top margin below the screen's top does not. Resizing the window, and changing to or from
an alternate screen, remove the margins.

### Modes

Others are consumed and ignored.

| Mode | Effect when set |
|---|---|
| `4`, without `?` | A character written moves those after it along |
| `?1` | The arrows, Home and End send [application sequences](#modes-and-reads) |
| `?7` | A character past the last column starts the next line, as it does to begin with; otherwise it replaces the last |
| `?25` | The cursor is shown, as it is to begin with |
| `?47`, `?1047`, `?1049` | The program draws on an [alternate screen](#the-alternate-screen); `?1049` also saves the cursor before and restores it after, and `?1048` does only that |
| `?1000`, `?1002`, `?1003`, `?1006` | The program is told of [the mouse](#mouse-reporting) |
| `?1004` | The program is told when the window gains the keyboard, `ESC [ I`, and loses it, `ESC [ O` |
| `?2004` | Mark pastes; see [Copy and paste](#copy-and-paste) |
| `?2026` | What the program writes is not shown until the mode is reset, or for one second, so a screen drawn in several writes is seen whole |
| `?2031` | The program is told of a change of scheme as if it had asked `ESC [ ? 996 n` |

A program that ends without resetting its modes leaves them set; `reset` sets them as they began. The
mouse, `?1004`, `?2026` and the [keyboard flags](#the-keyboard-protocol) are reset as well when the
shell [marks](#shell-integration) a command as finished, so an `ssh` that was cut off does not leave
the pointer typing at the prompt.

### Mouse reporting

A program that sets `?1000` is told of presses, releases and the wheel, with `?1002` of motion while a
button is held too, and with `?1003` of all motion. With `?1006` it is told in the form
`ESC [ < b ; column ; row M`, ending in `m` for a release, and otherwise in xterm's first form,
`ESC [ M` and three characters, which has no columns or rows past 223. `b` is 0 for the left button, 1
for the middle, 2 for the right, 128 and 129 for back and forward, and 64 to 67 for the wheel up, down,
left and right, a report for each notch; 32 more is motion, 8 is Alt and 16 is Control. Motion is told
once for each cell.

These stay the Terminal's:

- The pointer with Shift held, which selects and scrolls as it does without the mode. Control+Shift+click
  opens a [link](#links).
- The scrollbar, and all of the text while the view is of older output.

Nothing is reported while the line discipline [edits lines](#modes-and-reads).

### The keyboard protocol

[kitty's keyboard protocol](https://sw.kovidgoyal.net/kitty/keyboard-protocol/) lets a program tell
apart keys that otherwise send the same bytes, such as Tab and Control+I, Enter and Shift+Enter, or
Escape and the start of a sequence. `ESC [ > n u` pushes a set of flags, `ESC [ < n u` pops n, and
`ESC [ = n ; m u` changes those in force, replacing (`m` of 1), adding (2) or removing (3) them. The
alternate screen has flags of its own.

| Flag | Effect |
|---|---|
| 1 | Escape, and any key with Control or Alt, are sent as `ESC [ number ; modifiers u`, as are Enter, Tab and Backspace with a modifier |
| 2 | Repeats and releases of keys sent as sequences are told from presses |
| 4 | The character a key types with Shift goes with the one it types without |
| 8 | Every key is sent as a sequence, those that type text and modifiers among them |
| 16 | With 8, the text a key types goes with it |

Caps Lock is not among the modifiers, since the [compositor](windows.md#keyboard-text) keeps it, and
neither is Super. The Terminal's own [keys](#menu), and Shift with Page Up, Page Down, Home and End, never
reach the program.

### The alternate screen

Full-screen programs such as Vim draw on a screen of their own, which begins blank, and leave it when
they end, which gives back the one before: its text, scrollback, marked commands and cursor. It is
fitted to the window if that changed size meanwhile, as any [resize](#reflow) fits it.

An alternate screen has no scrollback: what scrolls off it is gone, and the scrollbar and the view
keys have nothing to move through. The wheel instead sends Up or Down, as many as the rows it would
have scrolled, if the program reads its keys raw and has not asked for [the mouse](#mouse-reporting). Finding and selecting text work within it, and
end when the screen changes.

### What is advertised

The terminal is advertised as `xterm-256color` for capability lookup, but implements
only this subset. `COLORTERM=truecolor` advertises RGB support. `COLORFGBG` says whether the
[color scheme](#settings)'s background is dark, `15;0`, or light, `0;15`, when the program starts.
zsh's local termcap table and [Vim's](../ports/vim/capabilities.h) must stay consistent with the parser.

A glyph in the final column defers wrapping until the next glyph. This lets programs
fill the bottom row without immediately scrolling. The cursor inverts its cell, or the part of it
that its shape takes, and is shown only when output is presented after a pause; see
[Resizing and presentation](#resizing-and-presentation).

## Scrollback and view navigation

Each Terminal retains up to `scrollback` rows (see [Settings](#settings)) that leave the top of
the live grid, including those a [resize](#reflow) leaves no room for. The oldest
rows expire when the buffer fills. Saved rows retain their text and colors, and whether they
wrapped onto the next.
Screen erases affect the live grid and leave history intact.

A scrollbar at the right edge shows the viewport's position within history and the
live grid. Its arrows move one row, channel clicks move a screenful with one row of
overlap, and dragging the thumb selects a view from the oldest retained row to live
output. Held arrows and channel clicks repeat; channel repeat stops when the thumb
reaches the pointer. Release, focus loss or lost input ends a press; resizing ends
any press or drag. The gutter is reserved even before history exists, so the grid's
column count does not change when the scrollbar appears. The scrollbar uses the
shared [native UI geometry and painting](../library/ui/README.md) and appearance
colors; terminal cells retain their own colors.

The mouse wheel scrolls `wheelRows` rows per detent, accumulating fractional rows from
smooth scrolling; on an [alternate screen](#the-alternate-screen), and for a program that asked for
[the mouse](#mouse-reporting), it moves within the program. Shift+Page Up and Shift+Page Down move by a screenful with one
row of overlap; Shift+Home selects the oldest retained row and Shift+End returns
to the live screen. These shortcuts are consumed locally in both canonical and raw
modes. Unmodified navigation keys retain their input behavior.

Output continues to target the live grid while browsing history. The view stays
anchored to the same rows as output arrives, advancing only if its oldest row
expires. The cursor is hidden whenever the view is above the live grid. Ordinary
typing returns to live output, including when a program has disabled echo;
modifier presses and key releases leave the view alone.

History survives changes to the window size, scale and terminal font, its lines
[wrapped again](#reflow) for the new width. A narrower window makes more rows of
them, of which the oldest expire past `scrollback`. The view keeps the row at its top.

## After a restart

A Terminal's window [comes back](restore.md) with its scrollback, a new shell in the directory the last
one was in, and its sandbox profile. The programs that ran in it are gone.

The command that was running, as the shell's [marks](#shell-integration) tell it, is typed at the new
shell's first prompt and not run: a person presses Enter, or clears it. Typing anything before the
prompt appears drops it. A command of more than one line is not typed, and neither are `shutdown` and
`sysinstall`. A Terminal opened with a file for an editor, or given a program to run, comes back as a
shell in the same way, with the command line that ran it typed. A shell that writes no marks comes back
without a command, and one that writes no OSC 7 where the Terminal itself started.

A program keeps running where it was only in Linux: the `linux` command typed goes on with [the program
it was running](vms.md#as-the-computer-stops) where the guest was saved. `linux` knows the Terminal by
`TERM_SESSION_ID`, which the Terminal gives its program: the window's restore id, the same one each time
it comes back.

If the sandbox profile is no longer there, or cannot be used, nothing runs in the window, which says
why. It never falls back to full access.

What a Terminal keeps is a [draft](../library/settings.md#drafts) under the window's restore id, in
`/User/State/Terminal/Drafts`: the directory and the command, then the scrollback and the screen as a
stream of text and escape sequences ([transcript.cpp](terminal/transcript.cpp)), with their colors,
links, marks and [tables](#tables), up to 8 MB of the newest. A table keeps the buttons for files and
folders, and not those for what is gone, such as a process. Of a program with an
[alternate screen](#the-alternate-screen) it is the screen beneath, and the prompt a shell waits at is
left out. It is written thirty seconds after output, and at once when the computer stops, so a crash
loses at most the last half minute. It goes when the window closes. As a Terminal opens, it removes
those of windows that are neither open nor asleep.

What is on a Terminal's screen may be private, a printed key for instance. `keepScrollback` turned off
keeps only the directory and the command. An open Terminal's draft loses its text within half a minute,
and a sleeping one's as it is opened.

A Terminal a program started, as one run from a shell, keeps nothing and does not come back. New
Terminal Here is the [exception](#shell-integration).

## Copy and paste

Dragging across the text with the left button selects it, drawn in the appearance's selection
colors. A double click selects a word and a triple click a line, and dragging after either extends
by words or lines. A word is a run of letters, digits, characters outside ASCII and the characters
of paths and addresses (`_-./~+@%#:=?&`); a run of blanks; or a run of other punctuation. A line
is every row it wrapped across. Shift+click extends from where the last press began, and a click
clears the selection. Presses within 500 ms and four units of each other count as one double or
triple click, as in [text fields](../library/ui/README.md#text-editing). Dragging past the top or
bottom of the view selects to its edge without scrolling it; scrolling during a drag, with the wheel
or [a touchpad's fingers](windows.md#input-devices), extends the selection to the text it brings
under the pointer.

A selection belongs to its text rather than to a place on the screen. It moves with its rows as
output scrolls them, into scrollback too, and ends when output changes the text it covers, when its
first row expires from scrollback, or when the screen is laid out again for a resize or a new font.
Output that rewrites it with the same text leaves it selected.

Super+C, or **Copy** in the [menu](#menu), puts the selected text on the
[clipboard](windows.md#clipboard) as `text/plain`. Rows are joined by a newline, except a row whose
text reached the right edge and wrapped onto the next, and the blank cells that end a row are left
out. Combining marks are copied with their characters, and a [table](#tables) as its command's text.
Text longer than the clipboard's 64 MB is cut at the last whole character that fits. Super+X copies
too: the screen is the program's output, so nothing can be cut from it. With nothing selected, both do
nothing.

Super+V, or **Paste** in the menu, types the clipboard's text at the master end as if from the
keyboard, and returns the view to live output. A line break (CR, LF or CRLF) is Enter and a tab is
Tab; other control characters, Escape and Delete among them, are dropped, so pasted text cannot
carry an escape sequence or a control key to the program. In canonical mode each line is committed
as Enter commits it, and the paste stops before the first line longer than the line discipline
holds, so no line is run cut short; a raw paste the input ring cannot hold is dropped whole. Once the program has ended in a `--hold` window,
Paste does nothing.

A program that sets DEC private mode 2004 (`ESC [ ? 2004 h`), as zsh's line editor does, receives
raw-mode pastes between `ESC [ 200 ~` and `ESC [ 201 ~`, so it can tell a paste from typing; zsh
then runs pasted lines only on Enter. `ESC [ ? 2004 l` stops the marking. Canonical-mode pastes
are not marked.

In a program that asked for [the mouse](#mouse-reporting), hold Shift to select.

A program puts text on the clipboard with OSC 52, `ESC ] 52 ; c ; base64 ST`, as an editor at the other
end of `ssh` does. It is done without asking, and only while the window has the keyboard: what a program
in another window writes is dropped. The text is up to 6 MB. `s` and nothing at all also name the
clipboard, and `p`, the separate selection X has, is ignored. What is on the clipboard is never told to
a program that asks.

There is no context menu, middle-click paste or separate primary selection.

## Inserted text

Text [inserted](windows.md#inserted-text) into the window without a key, such as an emoji, is typed at
the master end as Paste types it, but never marked as a paste, since a person chose it to be typed.
With the find bar focused, it goes into the bar's field.

The Terminal tells the compositor where its [caret](windows.md#the-caret) is once output pauses: the
cursor's cell, whether or not the program shows the cursor, the find bar's caret while that has the
keyboard, and none while the view is of older output.

## Dropping files

Files dragged from another window, such as Files', and dropped on a Terminal are typed at the
prompt as their paths, each followed by a space, as a paste types text (`shellQuoted` in
[keys.h](terminal/keys.h)): a path holding nothing a shell treats specially as it is, one holding
spaces or quotes in single quotes, and one holding a control character as `$'...'` with escapes, so
no line break or Escape in a name reaches the line editor. Text dropped is typed as a paste is. A
Terminal accepts a drop as a copy, or as a link when only that is offered, and nothing once its
program has ended.

The drop gives the Terminal the files ([dropped files](open.md#dropped-files)), and before typing
their paths the Terminal shares them with the program it runs (`Loader.share`, see
[sharing files](../library/loader.md#sharing-files)), so a shell under a
[sandbox profile](../library/loader.md#sandbox-profiles), and what it runs that sees what it sees,
can reach them: dropping a file on a coding agent's Terminal is how to hand it over. Each is given
as the dragging program sees it, until those programs end. Checked by hand on aarch64 on 2026-11-16
with `tools/drive.py`: a shell under the `Agent` profile could not read a file in the home folder
until it was dropped from Files, and then could.

## Resizing and presentation

The screen stores cells and their attributes, then repaints them when its window
changes size or scale, or when the `fonts.monospace` appearance setting changes the
cell font or its size; the grid is laid out again for the new cell size, as for a resize,
and the pseudoterminal's window size is set, which tells its readers. The final row and column
extend their background into leftover pixel strips.

### Reflow

A line of text is the rows it wrapped across, and when the number of columns changes the Terminal
wraps every line again, on the screen and in the scrollback
([reflow.cpp](terminal/reflow.cpp)). Lines a program ended stay apart. The cursor, the shell's
[marks](#shell-integration), [links](#links), [tables](#tables) and the match last moved to go
where their text does. The blanks that end a line do not wrap, and where a program colored a row to
its edge the color reaches the new one.

The screen then shows as many of the last rows in use as fit. The rest go from its top into
scrollback, and come back from there when there is room for them again, for a taller window or for
lines that take fewer rows. None come back from before the screen was last cleared. The cursor's row
is always on the screen, and rows too far below it to fit are lost.

Two things are cut at the new edge instead, or have blanks added, since what wrote them writes them
again when told of the new size:

- An [alternate screen](#the-alternate-screen). The screen beneath is wrapped when it comes back.
- The prompt a shell waits at, as its marks tell, with what is typed there. A line editor moves up
  by the rows it last drew before it draws again, so those rows have to stay as they were.

A line editor that writes no marks, such as one at the other end of `ssh`, has its prompt wrapped
with the rest, and can leave part of the old one above the new.

Output changes only the cells. A program's write returns once its bytes are in the output ring,
not when they reach the display: the compositor answers a commit when its frame is on screen, so
a program printing line by line would otherwise print one line per display refresh. The
Terminal reads the ring whenever the master end says output is buffered.

Output is presented once it pauses (`kOutputQuiet` in [terminal.cpp](terminal/terminal.cpp)),
or as soon as a reader of the slave end waits with no input to read, since a program waiting
for input has finished drawing; the reader raises `kTerminalReading` on the master end as it
begins to wait. Programs draw a screen in several writes: an editor may clear the screen in a write
of its own before redrawing it, so presenting each write would show a blank screen and then
a redrawn one. Output that keeps arriving is presented at intervals (`kOutputHeld`) with
the cursor hidden. Nothing is presented while a program [holds](#modes) what it writes, until it ends
that, the window changes size or a second has passed. The cursor is shown where output left it once
output pauses or a read waits. Echoed keys, scrollbar movement and appearance changes are presented at once, with
the cursor hidden if output is still being held.

Presenting paints the cells that differ from what the image shows. Each glyph is
clipped to its cell, so a cell rewritten with what it already showed costs a comparison
and no drawing; a program that clears and redraws its whole screen to change one line
paints and damages that line. In the live view, rows that scrolled keep their pixels,
moved once per frame however many lines went by. Navigating the view paints the cells
that differ from the rows previously shown.

Rows with painted cells become damage rectangles in one window commit, with scrollbar
damage tracked independently so output updates its position even when the viewed text
stays anchored. A presentation that painted nothing sends no frame, and finds that out
before acquiring one. A frame takes from the image only what its buffer lacks: this
frame's damage and that of the commits since the buffer was last presented, by the
buffer's [age](windows.md#client-frames). The Terminal keeps the damage of its last three
commits; a buffer with no age, or older than that, takes the whole image, as does the first
frame after the image is laid out again. Drawing during an outstanding commit marks rows
for another pass. Rows are cleared from the
dirty set before sending, so later updates are not lost when the reply arrives. Failed
commits restore dirty state for retry.

Terminal instances have independent screens, scrollback and pseudoterminals; see
[Terminal launches](../apps/shell/README.md#terminal-launches).
zsh supplies persistent history and basic
completion; see its [port notes](../ports/zsh/README.md). CPython's `_pyrepl` also
uses this terminal subset.
