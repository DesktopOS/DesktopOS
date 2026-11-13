# Editor

`Editor` edits a text file in a window: an [editor control](../../library/ui/editor.md) filling the
window, with the system's standard keys, vi's or Emacs's. It is opened from the launcher, run as
`Editor [file]`, or opened for a text file: it declares `text/plain`, so the
[Open service](../../services/open.md#choosing-an-application) chooses it for text before the
Terminal, which declares text too, since the system's programs declaring the same type are ordered
by name. A file opened at a line, as a plumbed `path:line` is, starts there. Without a file it starts
empty and untitled.

## Files

A file is read whole, up to 64 MiB. Its bytes are kept as they are, so text that is not UTF-8
round-trips; a UTF-8 byte order mark and CR LF line endings, when most lines end with them, are
noted and written back the same way, while the editor sees newlines alone. A file that is not there
starts empty under its name and is made when saved, as vi does. The status line says what was read
or written, or why it could not be.

Saving writes the file in place: an opened program may be given only the file, not its folder, so
there is no writing a copy beside it and renaming it over. A file the window may not write, and a
path typed into the editor that the window cannot reach, as vi's `:w ~/notes.txt` or Emacs's
`C-x C-f`, are saved or opened through the system's dialog, starting at that path; see
[the powerbox](../../services/open.md#the-powerbox). So is a startup file such as `~/.zshrc`, which
the window may write only once the person has chosen it there, once each run; a file chosen there
that still cannot be written is reported rather than asked about again. Closing the window, opening
another file, or starting a new one while there are changes not saved asks whether to save them
first, unless the request was forced, as `:q!` is. The window's title is the file's name, after a `*` while it has
changes not saved.

## Menu and settings

The window's menu, from the caption icon or Super+M, has **New**, **Open…**, **Save**, **Save As…**
and **Revert**, the other two sets of keys, wrapping and line numbers, and **Settings**. Settings,
and Super+, run `Editor --settings`, a form over the application's domain `apps.editor`
([settings.json](settings.json)) in a window of its own, as
[application settings windows](../settings/README.md#application-settings-windows) are; a change
reaches every Editor window at once. The menu's choices of keys, wrapping and line numbers are kept
in the same settings.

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

What a person changes in the editor, as with vi's `:set`, lasts for that window.

`Editor --smoke` and `Editor --settings --smoke` present a frame and exit; the target window tests
run them through the Loader.
