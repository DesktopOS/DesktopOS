# tui

`tui` shows a window's controls as text in a terminal and takes keys for them, over
[automation](../../library/automation/README.md). It draws from what the window says of itself, in
the [vocabulary for controls](../../library/description/README.md) `hey` lists, so it works for any
window that offers its controls and needs nothing of the window's program.

```sh
tui              # the windows and applications, to choose one from
tui Settings     # Settings' window
```

The launcher lists it as Text UI, which opens it on its lists in a Terminal of its own; the
launcher's Run row takes a window's name after it, as [`run`](../../services/ssh.md#run) does over SSH.

It declares `windows:automate`, which a shell cannot start it with
([full access](../../library/loader.md#bounded-launches)). Typed at a prompt it has the Open service
open its launcher entry instead, on its lists whatever window was named: in a Terminal of its own on
the desktop, and over SSH [on the same terminal](../../services/ssh.md#a-second-terminal), where it
waits and ends with the entry's status. The entry passes `--here`, with which it never does.

**The window** is named as [`hey`](../hey/README.md) names it.

## Opening applications

Beside the windows is a list of the applications the launcher has, but for `tui` itself and the
entries applications [keep for themselves](../../services/open.md#kept-entries), such as web
applications.
Enter opens one and shows its window; an application of a
[single instance](../../services/open.md#single-instances) that is running shows the window it has.
It opens [off screen](#the-window-itself), and the Terminal keeps the keyboard. One that does not
offer its controls cannot be shown here, which the last line says, and `v` goes to it.

Opening an application gives `tui` no more access than it has. The Open service starts only what is
installed, as itself, bounded by its own manifest and by what a person approved on its
[review sheet](../../services/policy.md#the-review-sheet), and with only the arguments its manifest
gives the entry, so `tui` can neither lend it access nor pass it a command. Bundles from anyone may
[use it](../../library/loader.md#what-a-bundle-may-use) as well. What `tui` does with a window once
it is open, it can do to every window through `windows:automate`, and it does that only for keys
from its own terminal.

## The window itself

Windows opened from `tui` go to a workspace of their own, named Text UI, so nothing covers the
Terminal. One that was open already stays where it is: `h` hides it in that workspace, and brings it
back. `v` goes to the window, wherever it is, to use what `tui` cannot show;
[the keys for workspaces](../../services/windows.md#workspaces) come back. `x` closes it, as its
close button does. In the list of windows these keys are for the selected row's.

A window that the one shown opens goes to that workspace too and is shown next, unless something is
being typed, and so does that of a file opened from it. `q` goes back to the one that opened it.

When `tui` ends, however it does, hidden windows go back where they were, those it opened join the
workspace shown as tabs, and its own goes. That is an ordinary
[workspace, lent to the program](../../services/windows.md#windows-used-off-screen), so the windows
in it can be seen and moved like any others.

While any window is in another workspace than the one shown, the list has them under the workspaces'
names, and one can be used without going to it. Left and Right, or Enter on a name, close and open
what is beneath it.

## Keys

The keyboard is `tui`'s own: moving through the controls here does not move the window's focus, and
typing reaches the window when it is finished.

| Key | Does |
|---|---|
| Tab, Shift+Tab | The next or previous control, in the order the window declares them |
| The arrows | The nearest control in that direction, in the same scroll region first |
| Page Up, Page Down, Home, End | Farther the same way |
| Enter, Space | Presses, toggles or selects; opens a combo box's list; starts typing in a field, slider, spin box or color picker, after what it holds |
| A digit, in a spin box, or `#` in a color picker | Starts typing in place of what it holds |
| Up, Down, Page Up, Page Down, Home, End, in a table | Move its selection; Enter opens the row |
| s, in a table | Goes to its header: Left and Right choose a column, Enter sorts by it, and again the other way, and s or Escape goes back |
| Right, Left, in an outline | Open and close the row; or go to the first row beneath it, and to the one it is beneath |
| Up, Down, Page Up, Page Down, Home, End, in a text of many lines | Scroll it |
| Left, Right, on a slider, spin box or tabs | Step it |
| Escape | Closes the dialog, popup or menu over the window without choosing anything |
| h | Hides the window, or brings it back |
| v | Goes to the window |
| x | Closes the window |
| Ctrl+L | Draws the screen again |
| q | Goes back to the window that opened this one, or to the lists if it was chosen there; or else quits |
| Ctrl+C | Quits |

The first line always says how to leave, and as many of the other keys as fit beside the title. Here
and on the last line a key is bold, and what it does is gray after it.
Letters are `tui`'s own until Enter starts typing, so `q` works wherever the keyboard is but while
something is being typed.

While typing, Enter gives the control what was typed and then runs a field's action, as Enter in the
window does. Tab, Up and Down give it and move on, Ctrl+U clears it, and Escape leaves the control as
it was. What is pasted loses its line breaks.

The last line says what cannot be seen in the drawing: a slider's value and range, a table's row, a
control's tooltip, and why the window refused something.

When the window opens a dialog, popup or menu that offers its controls, `tui` shows that until it
closes. One that does not, such as a [file dialog](../../services/open.md#the-powerbox), has to be
answered in the window itself, which the last line says and `v` goes to; Escape closes a context menu
there. A popup that hangs from a control opens only in a window with the focus, which the Terminal
`tui` runs in has until `v`.

## How a window is laid out

Everything comes from where the window's controls are beside each other
([layout.cpp](layout.cpp)), so an application's own arrangement of rows, columns and grids carries
over without the vocabulary having to describe it:

- Each place controls start at across the window becomes one column of cells, in proportion to the
  window as far as their text allows, so what lines up there lines up here. Where the text does not
  fit, labels break into lines and fields shrink; where that is not enough, everything goes one below
  the other.
- Things whose tops are level share a row. A gap in the window, and the space above a
  [heading](../../library/description/description.capnp), is a blank row.
- A table and a scroll region are laid out by themselves and take the rows left over, with `▴` and `▾`
  at a region's edge where there is more. A region shows all it holds as it is scrolled, whatever
  part of it the window has in view.
- A text of many lines, as an editor has, takes the rows left over too, and starts where the
  window's caret is. A line too long for it goes on below, and a tab reaches the next eighth column.
- A picture is drawn in the middle of its place, two of its pixels to a cell, one above the other,
  as `▀` in the color of the first on the color of the second. The window makes it that small
  (`Automation.image`), so what is sent is what is shown. Where the window is printed rather than
  shown, a picture is only named.
- A window taller than the terminal scrolls as a whole.

Colors are the terminal's own but for a color picker's and a picture's. A control that cannot be used is gray, and
the one with the keyboard is reversed.

Where its input or output is not a terminal, `tui` prints the window once, 100 columns wide, or as
many as `COLUMNS` says, and as tall as it needs. A field is drawn with underscores where it is empty.

A window can say anything of itself, so its text is drawn with every character that does not print as
a space: nothing in it can move the terminal's cursor or change its modes. The layout is bounded by
the screen whatever sizes and counts the window gives, which `tui_test.cpp` checks with random ones.

## What it does not show

- **What a program draws itself**, such as a film or a graph's line. A graph shows its reading. The
  Terminal's window, Chromium's and the windows of programs in Linux offer no controls at all.
- **A context menu's items**, which automation does not reach.
- **Text of several lines** is shown but not edited, and without its selection or colors.
- Home and End in a table of more than 64 rows select the first row whose first cell reads as the
  one there does.

It exits 0, or 1 when the window could not be shown, saying why on standard error, and 2 for
arguments it does not understand. Everything but the terminal and the connection to the window is
tested on the build machine ([tui_test.cpp](tui_test.cpp)), and `useAutomation` in the suite drives
a window with it from a pseudoterminal.
