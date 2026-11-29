# Clipboard history (proposal)

A proposal, not built. It adds a history of what was copied, kept by the compositor and shown in
the launcher; removes the size limits that send larger copies around the clipboard; and fixes
what lets a program read or replace the clipboard behind the person's back. What the clipboard does
now is in [windows.md](windows.md#clipboard), which stays the contract until a phase below is
built. [Decisions](#decisions) lists what needs choosing first.

## The clipboard as it is

The compositor holds one value: up to `window::kMaximumClipboardFormats` (8) formats, each a
MIME type naming bytes, together at most `window::kMaximumClipboardBytes` (32 KiB)
([clipboard.h](../user-include/window/clipboard.h)). A write sends all of it in one message, and a
read gets one format back in one, so the bound is set by the channel's 64 KiB message
(`Channel::kMaxMessageSize` in [channel.h](../kernel/include/kernel/channel.h)). A window may
use the clipboard while a window of its own program has keyboard focus. Nothing tells a program
the clipboard changed, and nothing is kept: a write replaces the value, and restarting the
compositor clears it.

### Where the limits bite

| Limit | What it costs now |
|---|---|
| 32 KiB in all | The Terminal cuts a longer copy short ([terminal.md](terminal.md)); the Editor keeps a longer yank to itself ([editor.md](../library/ui/editor.md#the-clipboard)); the VNC viewer cuts text short; Chromium keeps the whole copy and pastes it only into itself, so a copied image never reaches another program, and drags carry an image's link rather than its pixels (the Ports checkout's `chromium/README.md`, Limitations) |
| 8 formats | Chromium drops formats past the eighth, smallest last |
| No change notice | Chromium reads the formats and the text each time one of its windows takes focus, to learn whether they changed; the VNC viewer sends the clipboard to the server on every focus |
| No secrets | A program cannot say a copy is a password, and cannot clear it later, since it no longer has focus when it would |
| Format names | Any bytes of 1 to 255, control characters and spaces included, which reach logs and other programs' lookups |

## Security findings

### 1. Opening a window gives a program the clipboard

The focus gate is meant to keep a program in the background from reading what another copied or
replacing it. But a new window takes keyboard focus as it is created, before it has drawn anything
([compositor.cpp](compositor/compositor.cpp), `Screen::createWindow`, "Focus follows placement";
[windows.md](windows.md#input)). So any program with `windows`, which is most of them, can open a
window, read or replace the clipboard and close it again while the person sees, at most, focus
flicker. The suite's `clipboardBehind` relies on exactly this: AccessProbe opens a window and reads
at once. The same opening takes whatever the person is typing at that moment.

This is the finding that matters most. History raises its cost: today a program that takes the
focus gets the last copy; with history in the compositor and no fix, the gate is all that stands
between it and the person's history, so the history calls below need a scope of their own as well.

### 2. A copied secret stays until something replaces it

A password manager, or Chromium's saved passwords, copies a password as any text. It cannot mark it
secret, and its usual "clear in 30 seconds" cannot work, since by then the person has moved focus
elsewhere and the write is refused. The password stays readable by whatever program takes focus
next. History would keep it for good, so this must be fixed before history exists.

### 3. Format names are unchecked

A name is any 1 to 255 bytes. Names reach the debug log, Chromium's format table and, with
history, the launcher; one holding a newline can forge a log line, and `Text/Plain` and `text/plain`
are two formats.

### 4. File lists reused later

The compositor checks a file list (`window::kClipboardFiles`) as it is written: the writer must see
every file whole, and may change each for a cut ([files cut and
copied](windows.md#files-cut-and-copied)). History lets the same list become current again hours
later, after the writer's folder grant has been revoked on the Privacy page, and a paste in Files
then moves files the writer may no longer touch. Not a problem today; history must check again.

### Not problems

- The Terminal types a paste without its control characters, so a copy cannot carry an escape
  sequence to the program ([terminal.md](terminal.md)), and it has no OSC 52, so a program in it
  cannot write the clipboard.
- The toolkit's secret fields copy nothing ([text.cpp](../library/ui/text.cpp)).
- A dialog the Open service took over uses the clipboard as the Open service, not as the program
  ([dialogs drawn by another program](windows.md#dialogs-drawn-by-another-program)).
- Pasting files grants nothing ([security.md](../security.md#the-powerbox)).
- A drag's items reach only the window it is dropped on.

### Who can read the clipboard

| System | Who reads, and when |
|---|---|
| X11 | Any client, at any time |
| Windows | Any process on the desktop, at any time |
| macOS 15 | Any app, at any time. macOS 26 adds an alert for a read that no paste-related action began (`NSPasteboard.accessBehavior`), first previewed in 15.4 ([MacRumors](https://www.macrumors.com/2025/05/12/apple-mac-apps-clipboard-change/), [Michael Tsai](https://mjtsai.com/blog/2025/05/12/pasteboard-privacy-preview-in-macos-15-4)); developers report it off unless turned on |
| Wayland | The client with keyboard focus, offered the selection as it gains focus; GNOME and KDE limit focus taking to clients holding an activation token (`xdg-activation`), and a clipboard manager is a privileged client (`ext-data-control-v1`, [wayland.app](https://wayland.app/protocols/ext-data-control-v1)) |
| DesktopOS now | The focused program, but any program can become it by opening a window, so in effect X11's |
| Proposed | The focused program, with focus given only to a program the person is using or just started: Wayland's model with GNOME's focus rule |

## Proposal

### Focus for new windows

A new window takes focus as it opens only when its program is one the person is using:

- its program draws the focused window, as a dialog, a second window or a torn-off tab does;
- the Open service has just let it come forward (`Compositor.allowActivation`, for ten seconds),
  which covers a program started from the launcher, Files or `open`, and a single instance given an
  opening ([activation](windows.md#activation)); or
- the program the focused window belongs to launched it, directly or through others, as the
  Terminal's shell launches `Editor notes.txt`, which the Loader knows since it checks launch
  lineage already (`Loader.widen`'s `asker`).

The existing exceptions stay: a panel takes focus only when nothing has it, a modeless dialog and a
notification never take it unpressed, and while the session is locked only the lock window does.
Any other window opens without focus: in a stack, as a tab that is not shown, marked as asking for
attention until it is shown; floating, beneath the focused window. A press on it focuses it as any
press does. Lineage alone is not enough for a program that runs on long after it was started, such
as a daemon a shell left behind, so lineage counts only while the launching program has the focus
and for ten seconds after its last input, the same span activation has.

### Moving more data

A write's data still travels in its message while all its formats together fit 32 KiB
(`window::kInlineClipboardBytes`, the old bound), so ordinary copies cost what they cost now.
Beyond that, the writer puts every format's bytes in one anonymous pageset sent with the call, and
each item names its offset and size there. The compositor checks the pageset with `objectInfo`, as
[object.h](../common-include/base/system/object.h) asks of a server mapping a client's memory:
anonymous rather than served by a pager the writer controls, not revocable, and large enough, or
`kInvalid`. It maps it read only, copies the bytes into a pageset of its own, unmaps and closes the
writer's, and only then checks the copy (UTF-8, file lists), so nothing the writer does after the
call changes what was checked. Its copy is charged to the writer's payer, as a window's buffers
are, and comes back to the compositor when the writer ends (`pagesetCharge` does that when nothing
maps the pageset, which the compositor ensures by mapping its copies only while it reads them).

A read answers in its message up to 32 KiB, and otherwise with a new pageset holding that format's
bytes, charged to the reader's payer and held by the reader alone. Copying for each read keeps a
reader from holding the compositor's memory after an entry leaves history, at the cost of one copy
of at most 64 MiB per paste, at a person's pace.

| Bound | Now | Proposed |
|---|---|---|
| A write's formats together | 32 KiB | 64 MiB (`kMaximumClipboardBytes`) |
| Formats | 8 | 16 (`kMaximumClipboardFormats`) |
| A format's name | 1 to 255 bytes | 1 to 255 bytes of `type/subtype`, each lower-case letters, digits and RFC 6838's `!#$&-^_.+`, without parameters |
| Carried in the message | everything | up to 32 KiB together (`kInlineClipboardBytes`) |

64 MiB holds a 4K screenshot as uncompressed pixels (33 MB) and any image Chromium copies as PNG.
A drag carries its items the same way under the same bounds, so Chromium can drag an image's pixels.

The window library's helpers (`Window::writeClipboard`, `readClipboard`) choose the message or a
pageset themselves, so callers keep passing strings, and gain overloads taking and giving spans for
images.

### Sizes, generations and change notices

`clipboardFormats` answers each format's size and the clipboard's **generation**, a number that
changes with every write, clear, expiry and use of a history entry. A new input event,
`clipboardChanged`, carries the generation to the focused program's window when the clipboard
changes while it has focus, and to a program's window that takes focus after a change it has not
been told of. A program without focus hears nothing, not even that something was copied. Chromium
then compares a number on focus rather than reading the text, and the VNC viewer sends to its
server on the event.

### Secrets and copies kept out of history

`writeClipboard` gains `keep`:

| `keep` | Becomes current | Joins history | For |
|---|---|---|---|
| `history` (default) | yes | yes | ordinary copies |
| `amend` | yes | replaces the newest entry when that is still current and this program wrote it | Emacs's consecutive kills, which grow one kill |
| `current` | yes | no | vi's deletions, an Incognito window's copies |
| `secret` | yes | no, and the menu names it only as a secret from that program; cleared when the session locks | a copied password |

and `expires`, a span after which the compositor clears the clipboard if this write is still
current, so a password manager's "clear after 30 seconds" works without focus. The toolkit's secret
fields still copy nothing.

### The history

The compositor keeps a ring of the last 25 copies, the current one included, newest first, in
memory only: restarting the compositor or the machine empties it. Pinned entries are kept apart,
on the user volume ([below](#pinned-entries)).

- A write identical to an entry already held, in formats and bytes, moves that entry to the front
  rather than adding another, as does using an entry.
- Past 25 entries, or past 64 MiB (`kClipboardHistoryBytes`) in entries other than the current
  one, the oldest unpinned entries go. An entry over 16 MiB (`kMaximumHistoryEntryBytes`) is kept
  only while it is current. So the history holds at most 64 MiB beside the current copy's 64 MiB,
  charged to the programs that copied while they run.
- Each entry records its formats and their bytes, `keep`, when it was copied, the program that
  wrote it (its session, and its identity and name as the [catalog](../apps/shell/launcher.md#application-catalog)
  knows them) and a summary made once, at the copy: the start of its text, at most 1 KiB, with
  control characters other than tab and newline replaced; for an image, its format and the pixel
  size a PNG or JPEG header gives, decoding nothing; for files, how many and the first one's name;
  otherwise its first format's name.
- An entry holding a file list that becomes current again is asked about again
  ([finding 4](#4-file-lists-reused-later)): the Open service is asked about the writer's view now,
  by its session while it runs and otherwise as the program would start, with its manifest and
  standing grants. Where that cannot be answered, the file list is left out of what becomes current
  and its other formats, such as the paths as text, stay.

A `ClipboardHistory` class beside the compositor's others holds this as pure policy, tested on the
build machine.

### Pinned entries

A pinned entry is kept on the user volume until it is unpinned: up to 25 of them, 64 MiB together,
each at most 16 MiB, so only an entry history would keep can be pinned, and never a `current` or
`secret` one. Pinning one past the bounds is refused.

The index is `/User/State/Compositor/Clipboard.json`, rewritten whole as the workspaces file is
([keeping workspaces](windows.md#keeping-workspaces)): read once the user volume is there, nothing
written before, replaced by a rename. Each entry's bytes are in a file of its own under
`/User/State/Compositor/Clipboard/`, written once as it is pinned and removed as it is unpinned.
The compositor reads the index when the volume attaches and an entry's bytes only when it is used,
through the file service without waiting on the composition path; an index or file that is
malformed or past the bounds is left out and logged. Like any program's state, the files are
readable by programs with the whole namespace, and encrypted with the volume where that is on.

### Reading the history

`Compositor` gains calls that need a new scope, `windows:clipboard`, which the Shell declares and
no bundle may, as `windows:automate`:

- `clipboardHistory(since)`: every entry's identifier, summary, formats, size, writer, time, and
  whether it is pinned or current, with a generation; answered at once when `since` differs and
  otherwise once something changes, as `pointers` is. A secret entry has no summary.
- `useClipboardEntry(entry, paste)`: makes it current, and with `paste` sends a `paste` request, as
  Super+V does, to the window that was current when the launcher opened, once it has the focus
  again; nothing if focus went elsewhere first.
- `pinClipboardEntry(entry, pinned)`, `removeClipboardEntry(entry)`, which for the current entry
  clears the clipboard, and `clearClipboardHistory()`, which leaves the pinned and the current
  entry.

### The Clipboard menu

The launcher gains a **Clipboard** menu after **Apps**, and Super+Shift+V opens the launcher at it
(a new panel event, `clipboard`; Super+V stays paste). It lists the pinned entries, then the ring
newest first, the current one checked as the shown workspace is. A row shows the summary's first
line, and beside it the writer and age ("Chromium, 2 min") or an image's size, with the writer's
application icon, so where a copy came from is visible.

- Enter pastes the selected entry into the window the launcher opened over, so Super+Shift+V, Down,
  Enter pastes the copy before last. Without a current window it only makes it current.
- Ctrl+P pins and unpins the selected entry, Shift+Delete removes it, as Chromium's address bar
  removes a suggestion, and **Clear History** at the end, destructive, removes the unpinned ones.
- The menu is not searched from other levels (`Item::searched`), so searching for an application
  never shows what was copied to someone watching the screen. Typing inside it filters its entries
  by their summaries. It keeps no usage history, whose row identities would be copies.
- The Shell asks for the history as the launcher opens and follows it while it is open, holding
  none of it once closed.

The launcher library needs two things it lacks: keys a row answers besides Enter, and searching
within an unsearched menu while that menu is open ([launcher.md](../library/ui/launcher.md)).

### Settings

A `history` switch, on by default, in a `system.clipboard` domain the compositor reads. Turning it
off empties the ring and keeps no more; pinned entries stay and can be used.

### Programs that change

- **The window library**: the pageset path, `keep`, `expires`, sizes, the generation and the event.
- **The Terminal** stops cutting copies at 32 KiB; its paste rules stay.
- **The Editor** drops its internal store for copies over 32 KiB; vi's deletions write `current`
  and its yanks `history`; Emacs's kills write `history`, and a kill appended to the last `amend`.
- **Files** is unchanged but for the check above.
- **The VNC viewer** (Ports) sends on `clipboardChanged`, and stops cutting at 32 KiB.
- **Chromium** (Ports) writes every format, its images included, keeping its own copy only past
  64 MiB; compares the generation on focus; and writes a copied password as `secret` and an
  Incognito window's copies as `current`, from how its clipboard code marks them, which the port
  has yet to find in its Ozone path.

The window protocol and `clipboard.h` change incompatibly, so the SDK is exported again and the
ports rebuilt.

## Clipboard history elsewhere

| | Windows 11 | macOS 26 | Proposed |
|---|---|---|---|
| Where | Win+V | Spotlight's clipboard view | The launcher's Clipboard menu, Super+Shift+V |
| How much | 25 entries, 4 MB each; text, HTML and bitmaps ([Microsoft](https://support.microsoft.com/help/4028529/windows-10-clipboard)) | Kept 30 minutes, 8 hours or 7 days since 26.1, or off, with a Clear button ([MacRumors](https://www.macrumors.com/2025/11/04/more-spotlight-clipboard-settings-macos-26-1/)) | 25 entries, 16 MiB each, 64 MiB together, any formats |
| Kept across restarts | Pinned entries | — | Pinned entries |
| Keeping secrets out | The writer adds `ExcludeClipboardContentFromMonitorProcessing` or `CanIncludeInClipboardHistory` formats ([clipboard formats](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard-formats)); Chromium's Incognito does | The nspasteboard.org Concealed and Transient types, by convention | `keep`, `expires` |
| Who reads it | The system | The system | The Shell, with `windows:clipboard` |

On Linux, history is a clipboard manager's: Klipper on KDE, extensions on GNOME, reading every
change through `ext-data-control-v1`.

## Considered and not proposed

- **Lazy formats** (X11 and Wayland selections, Windows' delayed rendering, macOS promises): a
  paste would wait on the writer, and fail once it ended, and history needs the bytes anyway. With
  64 MiB eager, the cases it serves are rare.
- **A paste gesture for reads**, as macOS 26 asks for: only Super+V and the Clipboard menu's paste
  are the system's own gestures; Ctrl+V is a key a program interprets (the Terminal's shell takes it
  as quoted insert), so the compositor cannot tell a paste from a snoop, and asking on every other read
  would ask on every Ctrl+V. The focus rule above closes the gap that exists.
- **Image previews**: decoding untrusted images in the compositor or the Shell, both trusted with
  much more than the image, is not proposed. The Previewer could draw them later, given bytes
  rather than a path.
- **Sharing the compositor's pages with readers**, rather than copying: a reader could keep an
  entry's memory alive after it leaves history.
- **A selection clipboard** (middle-click paste) and syncing between machines.

## Phases

Each is tested and committed on its own.

1. **Focus for new windows.** The rule above in `Screen`, with the Loader answering whether one
   session launched another. Tests: the seat test for who takes focus; in the suite, a program the
   suite did not launch opens a window without focus and its clipboard read is refused, while
   `clipboardBehind`'s probe, which the suite launches, still reads.
2. **Bounds, transport and notices.** Format names, the pageset path, sizes, the generation,
   `clipboardChanged`, `keep` and `expires`, the helpers, the Terminal and the Editor. Tests: a
   write and read of a few MiB through a pageset, the bounds and the `objectInfo` refusals, a secret
   expiring, the event reaching only the focused program. Then the SDK, and Chromium and the VNC
   viewer in the Ports.
3. **History and the menu.** `ClipboardHistory` (a build-machine test of order, duplicates,
   eviction by count and bytes, `amend`), the Compositor calls and `windows:clipboard`,
   Super+Shift+V, the launcher's row keys and in-menu search, the Shell's menu. Tests: the suite
   writes several copies and a secret and reads the history through the scope, a program without
   the scope is refused, and using an entry with `paste` sends the request.
4. **Pinned entries, the setting and the file-list check.** Tests: the index's parsing and bounds
   on the build machine; in the suite, a pinned entry surviving a compositor restart, and a file
   list from a program whose grant is gone pasting as text alone.

## Decisions

1. **A window that opens without focus**: an unshown tab asking for attention (proposed), or shown
   but not focused, which covers what the person was looking at.
2. **Programs a focused program launches** take focus while it is in use (proposed), or only
   through a token the launcher passes on, as `xdg-activation` does, which every launching program
   would have to do.
3. **The bounds**: 64 MiB a copy, 16 MiB an entry, 64 MiB of history, 25 pinned in 64 MiB.
4. **Choosing an entry pastes it** (proposed, as Win+V does), or only makes it current.
5. **Super+Shift+V**, and the menu's place after Apps.
6. **The history switch**, and whether it defaults on.
7. **Secrets cleared on lock** (proposed), beside any `expires` the writer gives.
