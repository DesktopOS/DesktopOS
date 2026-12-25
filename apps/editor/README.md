# Editor

`Editor` edits a text file in a window: an [editor control](../../library/ui/editor.md) filling the
window, with the system's standard keys, vi's or Emacs's. It is opened from the launcher, run as
`Editor [file]`, or opened for a text file: it declares `text/plain`, so the
[Open service](../../services/open.md#choosing-an-application) chooses it for text before the
Terminal, which declares text too, since the system's programs declaring the same type are ordered
by name. A file opened at a line, as a plumbed `path:line` is, starts there. Without a file it starts
empty and untitled.

## Files

A file is read whole, up to 64 MB. Its bytes are kept as they are, so text that is not UTF-8
round-trips; a UTF-8 byte order mark and CR LF line endings, when most lines end with them, are
noted and written back the same way, while the editor sees newlines alone. A file that is not there
starts empty under its name and is made when saved, as vi does. The status line says what was read
or written, or why it could not be.

An opened program may be given only the file, not its folder, so there is no writing a copy beside
it and renaming it over. Saving writes a draft beside the file instead, exchanges the two and syncs
the file, so a stop part way leaves it as it was or as saved, with its name, mode and identity
([safe saves](../../services/files.md#safe-saves)); on a volume without drafts, such as FAT, it
writes the file in place. A file the window may not write, and a
path typed into the editor that the window cannot reach, as vi's `:w ~/notes.txt` or Emacs's
`C-x C-f`, are saved or opened through the system's dialog, starting at that path; see
[the powerbox](../../services/open.md#the-powerbox). So is a startup file such as `~/.zshrc`, which
the window may write only once the person has chosen it there, once each run, and a file on a
[boot partition](../../services/files.md#boot-partitions), such as the boot command line or another
loader's configuration, which it may write once the person has chosen it there and allowed it on
the trusted path, once each run; a file chosen there that still cannot be written is reported rather
than asked about again. Closing the window, opening
another file, or starting a new one while there are changes not saved asks whether to save them
first, unless the request was forced, as `:q!` is. The window's title is the file's name, after a `*` while it has
changes not saved.

## Unsaved changes

What is not saved is kept as it is typed, in a [draft](../../library/settings.md#drafts) of the
window's own, and forgotten once it is saved or let go. So a crash loses at most the last few seconds,
and when the computer is stopping the window asks nothing: it keeps what is not saved and closes.

Opening a file that a window left with unsaved changes shows those changes, saying so in the status
line, with the file still as it was on disk; Revert reads the file. Any other document a window left
unsaved, such as one never given a name, is under Open Unsaved in the menu, named by its file or its
first words, the nine latest first. One in use by another window is not listed. A draft no one opens
is removed after 30 days.

After a restart the window [comes back](../../services/restore.md) with its file at the line it was
at, and with what was not saved.

## Commands

The window's [commands](../../library/ui/commands.md), which its menu lists and its keys run, in
this order:

| Command | Id | Keys | |
|---|---|---|---|
| New | `new` | Super+N | Start an empty document |
| Open… | `open` | Super+O | Open another file in this window |
| Open Recent › 1 *name* … 9 *name* | `recent-1` … `recent-9` | | Open one of the [recent documents](#recent-documents) |
| Open Recent › Clear Recent Documents | `clear-recent` | | |
| Open Unsaved › 1 *name* … 9 *name* | `unsaved-1` … `unsaved-9` | | Open [changes a window left unsaved](#unsaved-changes) |
| Save | `save` | Super+S | |
| Save As… | `save-as` | Super+Shift+S | |
| Revert | `revert` | | Read the file again; disabled for a document never saved |
| Close | `close` | Super+W | |
| Wrap Long Lines | `wrap` | | Checked while on |
| Line Numbers | `numbers` | | Checked while on |
| Keys › Standard Keys, vi Keys, Emacs Keys | `keys-standard`, `keys-vi`, `keys-emacs` | | Choose the keys, the one in use chosen |
| Settings | `settings` | Super+, | |

Open Recent and Open Unsaved are there only while they have something to list.

The commands have these keys whichever keys edit the text. vi's and Emacs's own ways to save and open
(`:w`, `C-x C-s`) reach the same requests ([editor.md](../../library/ui/editor.md#requests)).

## Recent documents

The menu's Open Recent lists the nine documents the Editor was given most recently, numbered as a
File menu lists them, and the launcher finds each by its name or path. They are the
[recent documents](../../services/open.md#recent-documents) the Open service keeps for the Editor:
what it was opened with, chose in a dialog or had dropped on it, in any of its windows. The window
asks for them as it starts and after each Open or Save As in the dialog, through
`open::recentDocuments` ([recent.h](../../user-include/open/recent.h)), and the service gives it
each of them again as it answers, so choosing one opens it as Open would, asking first about
changes not saved. Choosing one does not move it to the top, since the Editor reads it itself rather
than being given it. Clear Recent Documents forgets them all, as the Privacy page's Forget All does.

## Settings

Settings runs `Editor --settings`, a form over the application's domain `apps.editor`
([settings.json](settings.json)) in a window of its own, as
[application settings windows](../settings/README.md#application-settings-windows) are; a change
reaches every Editor window at once. The commands choosing keys, wrapping and line numbers change
the same settings.

| Setting | Default | |
|---|---|---|
| `keys` | `standard` | `standard`, `vi` or `emacs` |
| `wrap` | off | Long lines continue on the rows below |
| `lineNumbers` | off | Line numbers in a margin |
| `highlightLine` | on | A tint behind the caret's line |
| `showWhitespace` | off | Tabs as arrows, spaces as dots |
| `tabWidth`, `indentWidth` | 8, 4 | Columns between tab stops, and that indenting moves by |
| `expandTabs` | off | Tab and indenting insert spaces |
| `autoIndent` | on | A new line keeps the indentation of the line before |
| `shortcuts` | none | Keys for the [commands](#commands) in place of their own, by id; see [rebinding](../../library/ui/commands.md#rebinding) |

What a person changes in the editor, as with vi's `:set`, lasts for that window.

`Editor --smoke` and `Editor --settings --smoke` present a frame and exit; the target window tests
run them through the Loader.
