# Editor

The editor control edits many lines of text in a fixed-width face, with the system's standard keys,
vi's or Emacs's. [`ui::editor::view`](../../user-include/ui/editor/editor.h) declares one showing a
[document](#documents) the application owns and gives it by a weak reference; an expired document
disables it. It fills what it is offered. The [Editor](../../apps/editor/README.md) application is a
window around one.

`Options` say which [keys](#keys) it answers, whether long lines wrap, whether line numbers,
white space and the caret's line show, the tab and indent widths, whether indenting inserts spaces
and new lines keep the indentation of the line they were made from, whether there is a
[status line](#drawing), and whether the text is read-only. A new declaration brings in the options
it changed and keeps those a person changed in the editor, as vi's `:set` does; a change of keys
starts the new set afresh. `Editor` reads back a node's selection, mode, status line, options in
force, caret's line and column and first line shown, puts the caret on a line (`moveTo`, as opening
a file at a line does) and shows a message (`say`, as a save reports what it wrote).

The control is [library/ui/editor/control.cpp](editor/control.cpp); the engine every set of keys is
built from, [session.cpp](editor/session.cpp); and the keys, [standard.cpp](editor/standard.cpp),
[vi.cpp](editor/vi.cpp) and [emacs.cpp](editor/emacs.cpp).

## Documents

A [`Document`](../../user-include/ui/editor/document.h) is UTF-8 text with a newline between lines,
and its history. Bytes that are not UTF-8 are kept as they are, so a file round-trips; the
application converts line endings and byte order marks, as the Editor does. The text is a gap
buffer, so typing moves nothing but the gap, and the starts of lines are kept in order with the
change last made to their offsets waiting to be applied to the lines after it, so typing on one
line adds to no other line's start. A host test checks both against a plain string through
thousands of random changes, undo and redo.

Every change is `replace`, which opens an undo step if none is open, recording the selection to
give back on undo; changes until `close` undo and redo together, and `close` records the selection
redo gives back. The keys decide what a step is: standard keys a word of typing, vi a command and
the insert it led to, Emacs a command or twenty characters typed. `changedAt` is where the step last
undone or redone began, where vi puts its cursor. At most 1000 steps are kept. `modified` compares
the step on top with the one on top when `saved` was last called, so undoing back to a save is
unmodified and undoing past it is not. `revision` counts every change and `identity` tells
documents apart, which a [clipboard](#the-clipboard) edit finishing later checks; `reset` replaces
the text and history, as loading a file does, and an editor showing it starts again at the top.

## Laying out text

Text is laid out in the cells of the appearance's fixed-width font, `Appearance::monospace`, which
[`Faces`](../../user-include/ui/fonts.h) open beside the UI font. The window host gives the tree the
cell's size (`Tree::cell`), from the face's advance and line spacing, which hit testing and layout
use as painting does. Each character is a grapheme cluster, as in a field: an accent with its letter,
a flag or a family of joined emoji is one. A character takes the cells [width.h](../../user-include/text/width.h)
gives the widest of its code points, as the system's `wcwidth` does: two for East Asian wide and
full-width characters and emoji, and one for the rest. A flag, whose letters are one each, and a
cluster asking for emoji presentation take two, as they are drawn. A tab
reaches the next tab stop, a control character shows as `^X` in two cells, and a byte that is not
UTF-8 as the replacement character. Lines are laid out once and kept by their text, so a line drawn
again, or equal to another, costs a lookup.

A window sized to show text whole, as a [preview](files.md#previews) is, measures it with
`widths`, the columns each line takes laid out so, and `room`, what an editor with given options
needs around a number of rows and columns: its rule, gutter, scroll bar's room and status line.

Wrapping breaks a row after white space where the row has room, and in text beyond ASCII where
Unicode's line breaking (UAX #14) allows, as between ideographs; a word longer than a row breaks
where the row ends. Rows are counted only for the lines in view and those a motion crosses, so a
long document costs nothing to wrap. Without wrapping, the text scrolls left to keep the caret in
view.

Printable ASCII is drawn in runs shaped together, so a font's ligatures join; anything else is drawn
alone in its cells, with fallback to other installed fonts. Shaping does not cross characters drawn
alone, so scripts that join letters show them apart, and right-to-left text is shown in the order it
is stored.

## Drawing

Inside a one-unit rule are the text, a gutter of line numbers when they are shown, on the face with
the caret's line's number in the text color, a scroll bar at the right, and the status line along
the bottom. The caret's line is tinted `latched` while nothing is selected. The selection is drawn in
the selection colors while the editor has focus in a focused window, and the inactive selection's
otherwise; a selection running past a line's end shows its newline as a cell. Matches of the last
search are tinted `selectionRow`. The caret is a rule between characters, a box over one (vi's normal
and visual modes, hollow while the window is not focused, and over a tab's last cell), or a line
under one (overwriting, and a vi command waiting for more keys).

The status line, on the face color, shows at its left a message, or a prompt and what has been typed
at it with its own caret, or the mode, and at its right the caret's line and column (`Ln 3, Col 14`),
counting characters. A prompt is in the fixed-width face, as the text it searches or commands is; the
rest is in the UI font. A message stays until the next key. A prompt is a line
of input the keys open, such as a search or vi's command line: it moves as a
[field](README.md#text-editing) does, with Control+K, U, W and H deleting as in a shell, Up and Down,
or Control+P and N, bringing back what was entered before,
Enter to take it and Escape or Control+G to drop it. Text a prompt opens with is selected: typing or
deleting replaces it.

Scrolling stops with the last row at the bottom of the view. The scroll bar counts lines, which rows
only estimate when wrapping, and is not shown while everything fits.

## Pointer

A press places the caret at the nearest boundary, Shift extends the selection, two presses select a
word and three a line, and a drag extends by the same unit, as in a field. A press in the gutter
selects its line. A drag above or below the text keeps scrolling and extending on the scroll bar's
schedule while the pointer stays there. The wheel scrolls rows without moving the caret, except that
vi keeps its cursor on a row shown, and during a drag it extends the selection to the text it brings
under the pointer. The scroll bar works as a scroll region's does. The pointer is the
I-beam over the text.

A secondary press keeps a selection it lands in, or places the caret, and opens Undo, Redo, Cut,
Copy, Paste, Delete and Select All, a [context menu](README.md#context-menus). A press at either
end of the selection is in it, so one below the text keeps a selection that runs to the end of the
document, as Select All's does, and the menu's Paste replaces it. Super+A selects
everything whichever keys the editor uses, leaving vi in visual mode and Emacs's mark active, and
does nothing while the status line's prompt is open.

## The clipboard

The editor gives the window's clipboard its selection as its [text target](README.md#text-editing):
Super+C copies it, Super+X cuts it, and Super+V pastes over it, with line endings made newlines.
Super+Shift+O [plumbs](../../services/open.md#plumbing) the selection, or with none the run of characters
around the caret that are not white space, as a path and a line a compiler printed are.

vi's unnamed register and Emacs's kill ring follow the clipboard: what they take is copied to it
(`Tree::requestCopy`), and vi's `p` and Emacs's `C-y` read it first (`Tree::requestEdit`), so text
copied in another program is put. The clipboard holds at most 64 MB
([`kMaximumClipboardBytes`](../../user-include/window/clipboard.h)); a larger yank or kill stays in
the editor, which puts it without reading the clipboard until the next copy reaches it. vi keeps
whether a register held lines when the clipboard still holds what it copied, and takes text from
elsewhere as lines when it ends with a newline. Named vi registers do not reach the clipboard.
Only a yank joins the clipboard's history; vi's deletions and changes reach the clipboard without
joining it, so `x` and `dd` leave the history as it was. An Emacs kill joins it, and a kill appended
to the last amends that entry rather than adding another (`window::ClipboardKeep`).

## Requests

The editor asks the application for what concerns files through `Options::requested`, after the
input that asked has been handled: to save (`Save`), to save elsewhere (`SaveAs`), to open another
file in its place (`Open`), to start an empty one (`New`), to read the file again (`Revert`), or to
close (`Close`). A request carries a path a person typed, as vi's `:w notes.txt`, or none for the
application to ask with a dialog; `force` to go ahead without saving changes, as `:q!`; and `close`
to close once saved, as `:wq`.

## Keys

The editor claims every key but Control+Tab, which moves focus out of it, so Tab, Enter and Escape
are its own (see [interaction](README.md#interaction)).

Whichever the keys, Super+Z undoes, Super+Shift+Z redoes, and these find and replace as the keys' own
commands do, from any mode of vi's:

| Keys | Effect | Standard keys | vi | Emacs |
|---|---|---|---|---|
| Super+F | Ask what to find | | `/` | `C-s` |
| Super+G, Super+Shift+G | Go to the next or previous match, or ask when nothing was searched for yet | F3, Shift+F3 | `n`, `N` | `C-s`, `C-r` in a search, starting it with the last one |
| Super+Shift+F | Ask what to replace | | `:%s/`, or `:'<,'>s/` in visual mode | `M-%` |

They do nothing while a prompt is open, except that Super+G goes on through the matches of a search
still being typed, with the standard keys and Emacs's.

### Standard keys

The system's keys, as a [field](README.md#text-editing)'s extended to many lines. Clipboard
commands are Super+C, X and V, as everywhere. Saving, opening and the like are the window's
[commands](commands.md), not the editor's keys: the [Editor](../../apps/editor/README.md#commands)
gives them Super+S and the rest. A chord the editor's keys have no use for is left to the window.

| Keys | Effect |
|---|---|
| Arrows, Home, End, Page Up, Page Down | Move, by character, by row and by page; with Shift, select. Home goes to the first character that is not white space, and from there to the line's start |
| Alt+Left, Right | Go to the start of the word before, or the end of the word after, across lines; with Shift, or Control+Shift, select |
| Control+Home, End | Go to the start or end of the text |
| Control+Up, Down | Scroll a row without moving the caret |
| Backspace, Delete; Control+H, D | Delete a character; in an indentation of spaces, Backspace goes back a whole indent |
| Alt or Control with Backspace, Delete | Delete to the start of the word before, or the end of the word after, within the line |
| Control+K | Delete to the end of the line, or at its end the line break; with a selection, delete that |
| Enter | Start a line indented as this one is |
| Tab, Shift+Tab | Type a tab, or spaces to the next stop when tabs are expanded; with lines selected, indent or outdent them |
| Control+], Control+[ | Indent or outdent the selection's lines |
| Alt+Up, Alt+Down | Move the selection's lines up or down |
| Control+Shift+D, Control+Shift+K | Duplicate the line or selection; delete the lines |
| Control+L | Select the line |
| Control+A, Control+E | Go to the start or end of the line; with Shift, select |
| Control+B, F, P, N | As Left, Right, Up and Down |
| Super+A | Select everything |
| Super+Z or Control+Z; Super+Shift+Z, Control+Shift+Z or Control+Y | Undo; redo |
| Super+F; Super+G or F3; Super+Shift+G or Shift+F3 | Find, as the text is typed; the next match; the one before. A pattern without capitals ignores case |
| Super+Shift+F | Replace every match, as one undo step |
| Control+G | Go to a line, or line:column |
| Insert | Overwrite characters as typed |
| Escape | Clear the search's tint, then the selection |

Typing is undone a word at a time, and replacing a selection is a step of its own.

### vi

vi's keys, much as Vim has them by default. The status line shows the mode (`-- INSERT --`), the keys
of a command still being typed, and `recording @a` while a macro is recorded.

- **Modes**: normal, insert (`i a I A o O gi gI`, `<Insert>`), replace (`R`), and visual by
  character (`v`), line (`V`) and block (`<C-v>`), with `gv` to select again and `o` to swap ends.
  `<Esc>`, `<C-[>` and `<C-c>` leave a mode; Alt with a key leaves insert mode and gives the key to
  normal mode, as a terminal's vi sees it, except that Alt+Left and Alt+Right are `<S-Left>` and
  `<S-Right>` in every mode, and in insert mode Alt+Backspace is `<C-w>` and Alt+Delete deletes to
  the end of the word after.
- **Counts and registers** before any command: `3dw`, `2d3w`, `"ayy`, `"Ap` appending to `a`, `"_`
  discarding. `"0` holds the last yank, `"1` to `"9` the deletions of lines and `"-` small ones, `"/`,
  `":` and `".` the last search, command and insertion, and `"+` and `"*` the clipboard, as the
  unnamed register does.
- **Motions**: `h j k l`, arrows, `<BS> <Space>`, `w W b B e E ge gE`, `0 ^ $ g_ |`, `g0 g$ gj gk`
  across wrapped rows, `gg G` and `%` with a count for a line or a percentage, `H M L`, `+ - _ <CR>`,
  `f F t T ; ,`, `%` between brackets, `{ }` between empty lines, `' `` ` `` for marks, `n N * # g* g#`,
  `<C-d> <C-u> <C-f> <C-b> <C-e> <C-y>`, and `zz zt zb` with `z. z<CR> z-`.
- **Operators** `d c y < > g~ gu gU`, doubled for lines (`dd`, `>>`, `gUU`), with any motion, a search
  (`d/pattern`) or a text object: `iw aw iW aW ip ap`, quotes `i" a" i' a' i`` a``, and brackets
  `i( a( ib ab i[ a[ i{ a{ iB aB i< a<`. A motion that ends at the start of a line ends at the end of
  the line before, and `cw` changes to the end of the word, as in Vim.
- **Commands**: `x X s S D C Y p P gp gP J gJ ~ r R u <C-r> . <C-a> <C-x> m q @ @@ & ZZ ZQ <C-g>`.
  `.` repeats the last change with what was typed in it, with a count of its own if given; `@a` plays
  a macro recorded with `qa`…`q`, and a macro's changes undo together. A count before an insert
  repeats what was typed, and an insert or change in a visual block goes onto each of its lines.
- **Insert mode**: `<BS> <Del> <CR> <Tab>`, `<C-w>` and `<C-u>` deleting a word or the line before the
  cursor, `<C-t> <C-d>` indenting, `<C-r>` and a register's name inserting it, `<C-o>` for one
  normal-mode command, and the arrows, which start a new undo step.
- **Searches** with `/` and `?` show the match as the pattern is typed, move to it on `<CR>`, and tint
  every match until `:noh`.
  Patterns are vi's "magic" ones, rewritten as ECMAScript regular expressions matched within a line:
  `\( \) \| \{ \} \+ \? \= \< \>` are operators and the bare characters literal, `\c` and `\C` ignore
  and keep case, and `\a \l \u \x \s \d \w` are classes.
- **Command line** (`:`), with ranges `% . $ 'a '<,'>`, a line number or `/pattern/`, and `+` and `-`
  after them: `:w`, `:w name`, `:wq`, `:x`, `:q`, `:q!`, `:e name`, `:e!`, `:enew`, `:saveas` (sent
  as [requests](#requests)); `:s/pattern/replacement/` with `g`, `i`, `I`, `n` and `e`, its
  replacement taking `& \0 \1`…`\9 \r \t`; `:&`; `:g/pattern/command` and `:v`; `:d`, `:y`, `:j`, `:>`,
  `:<`, `:normal`, `:sort` with `n`, `u`, `i` and `!`, `:undo`, `:redo`, `:noh`, a bare address to go
  to its line, and `:set` with `wrap`, `number`, `list`, `expandtab`, `autoindent`, `cursorline`,
  `ignorecase`, `smartcase`, `hlsearch`, `tabstop=` and `shiftwidth=`, each with `no` before it to
  turn it off. `:q` and `:e` refuse to drop changes without `!`, as Vim does.
- **The pointer** places the cursor on a character, and a drag selects in visual mode.

Not implemented: windows and buffers, folding, `:s` with confirmation, sentences (`( ) is as`), tags
(`it at`), `=`, `gq`, `!`, `<C-v>` in insert mode, and digraphs.

### Emacs

Emacs's keys, with Alt as Meta. The status line shows a prefix or argument still being typed
(`C-x-`, `C-u 4-`) and the echo area's messages.

| Keys | Effect |
|---|---|
| `C-f C-b C-n C-p`, `M-f M-b` or `M-<right> M-<left>`, `C-a C-e`, `M-m`, `M-{ M-}` | Move by character, row, word, line, to the indentation and by paragraph |
| `M-< M->`, `C-v M-v`, `C-l` | Go to the start or end, leaving the mark; page; recenter, then top, then bottom |
| `M-g g` | Go to a line, asked for or given as an argument |
| `C-u`, `C-u` digits, `M-`digit, `M--` | An argument: four for each `C-u`, or the number typed |
| `C-SPC`, `C-x C-x`, `C-x h`, `C-u C-SPC`, `C-g` | Set the mark, swap it with point, mark everything, go back to the mark, quit |
| Shift with a motion | Select, as `shift-select-mode` does |
| `C-k`, `M-d` or `M-<delete>`, `M-DEL`, `C-w`, `M-w` | Kill the line (through its newline when only white space is left), a word, a word back, the region; copy the region. Kills in a row join into one |
| `C-y`, `M-y` | Yank, and replace the yank with the kill before it |
| `C-d`, `DEL`, `M-\`, `M-SPC`, `M-^`, `C-x C-o`, `M-z` | Delete a character; delete white space around point, or leave one space; join to the line before; delete blank lines; kill through a character |
| `RET`, `C-j`, `C-o`, `TAB`, `C-x TAB`, `C-q` | New line with indentation, open a line, insert a tab or indent the region, insert the next key itself |
| `C-t`, `M-t`, `M-u M-l M-c`, `C-x C-u`, `C-x C-l` | Transpose characters or words; change a word's case; change the region's |
| `C-/ C-_ C-x u`, `C-? C-M-_` | Undo, redo |
| `C-s C-r`, `C-M-s C-M-r` | Search as typed, forward or back, for text or a regular expression; again for the next match, wrapping once a search fails; `RET` ends it at the match with the mark where it began, `C-g` goes back |
| `M-%`, `C-M-%` | Replace, asking at each match: `y` or `SPC` to replace, `n` or `DEL` to skip, `!` for the rest, `.` to replace and stop, `q` or `RET` to stop |
| `C-x C-s`, `C-x C-w`, `C-x C-f`, `C-x C-c` | Save, write to a file asked for, open one, close |
| `C-x C-q`, `<insert>` | Read-only mode; overwrite mode |
| `M-x` | A command by name, with `TAB` completing: `goto-line`, `replace-string`, `replace-regexp`, `query-replace`, `query-replace-regexp`, `toggle-truncate-lines`, `display-line-numbers-mode`, `whitespace-mode`, `indent-tabs-mode`, `read-only-mode`, `sort-lines`, `delete-trailing-whitespace`, `upcase-region`, `downcase-region`, `undo`, `undo-redo`, `save-buffer`, `write-file`, `find-file`, `revert-buffer`, `kill-emacs` |

A region is active while it is being made, as in `transient-mark-mode`: typing and Super+V replace
it, `C-y` yanks at point, and a change or `C-g` ends it. The kill ring holds 60 kills. Not implemented: rectangles, registers,
keyboard macros, sentences, s-expressions, and any mode's own keys.

## Accessibility

To an [accessibility provider](README.md#accessibility) the editor is a text field whose value is
its text, up to 64 KB, which it can focus. `Semantics::lines` says how many lines it has and
`Control::lines` gives them, and its reading is the line its caret is on.

## Validation

`meson test -C build/aarch64 'editor document' 'editor control'` runs the host tests: the document
against a string, and the editor driven through a tree with each set of keys, written as vi's
documentation writes keys (`<C-x>`, `<Esc>`), with a clipboard serviced as `ui::Input` services it.
`build/aarch64/apps/editor-test <path>` also writes a picture of an editor as a PPM. These do not
replace a person's checks of how editing feels.

## Limits

- **Fixed-width text.** There is no proportional layout, shaping across characters drawn alone,
  bidirectional reordering, or composed input: keys type what the compositor's US
  [keymap](../../services/windows.md#keyboard-text) gives them.
- **Plain text.** There is no syntax coloring, folding, or knowledge of any language's indentation.
- **One caret.** There are no multiple carets, and block selections are vi's alone.
- **Wrapped scrolling is estimated.** The scroll bar counts lines, not rows.
