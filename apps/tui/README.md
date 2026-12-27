# tui

`tui` shows a window's controls as text in a terminal and takes keys for them, over
[automation](../../library/automation/README.md). It draws from what the window says of itself, in
the [vocabulary for controls](../../library/description/README.md) `hey` lists, so it works for any
window that offers its controls and needs nothing of the window's program.

```sh
tui              # the windows, to choose one from
tui Settings     # Settings' window
```

The launcher lists it as Text UI, which opens it on the list of windows in a Terminal of its own; the
launcher's Run row takes a window's name after it. It declares `windows:automate`, which a shell
cannot start it with ([full access](../../library/loader.md#bounded-launches)).

**The window** is named as [`hey`](../hey/README.md) names it.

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
| Left, Right, on a slider, spin box or tabs | Step it |
| Ctrl+L | Draws the screen again |
| q | Leaves the window, for the list if it was chosen there |
| Ctrl+C | Quits |

The first line always says how to leave. Letters are `tui`'s own until Enter starts typing, so `q` works
wherever the keyboard is but while something is being typed.

While typing, Enter gives the control what was typed and then runs a field's action, as Enter in the
window does. Tab, Up and Down give it and move on, Ctrl+U clears it, and Escape leaves the control as
it was. What is pasted loses its line breaks.

The last line says what cannot be seen in the drawing: a slider's value and range, a table's row, a
control's tooltip, and why the window refused something.

When the window opens a dialog, popup or menu that offers its controls, `tui` shows that until it
closes. One that does not, such as a [file dialog](../../services/open.md#the-powerbox), has to be
answered on the screen, and the last line says so.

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
- A window taller than the terminal scrolls as a whole.

Colors are the terminal's own but for a color picker's. A control that cannot be used is gray, and
the one with the keyboard is reversed.

Where its input or output is not a terminal, `tui` prints the window once, 100 columns wide, or as
many as `COLUMNS` says, and as tall as it needs. A field is drawn with underscores where it is empty.

A window can say anything of itself, so its text is drawn with every character that does not print as
a space: nothing in it can move the terminal's cursor or change its modes. The layout is bounded by
the screen whatever sizes and counts the window gives, which `tui_test.cpp` checks with random ones.

## What it does not show

- **What a program draws itself**: a [text editor](../../library/ui/editor.md)'s text, a picture, a
  film, a graph's line. A graph shows its reading. The Terminal's window and the windows of programs
  in Linux offer no controls at all.
- **What automation does not reach**: context menus, and dismissing a menu or popup without choosing
  from it. A table cannot be sorted by its header, nor an outline's row opened or closed.
- **Text of several lines** is shown but not edited, since setting it takes one line.
- Home and End in a table of more than 64 rows select the first row whose first cell reads as the
  one there does.

It exits 0, or 1 when the window could not be shown, saying why on standard error, and 2 for
arguments it does not understand. Everything but the terminal and the connection to the window is
tested on the build machine ([tui_test.cpp](tui_test.cpp)), and `useAutomation` in the suite drives
a window with it from a pseudoterminal.
