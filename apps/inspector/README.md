# Inspector

The Inspector shows what a window's controls are to a program outside it, over
[automation](../../library/automation/README.md): the windows, the controls of the one chosen, and
what the control chosen is, holds and takes, with a highlight over it in its window. It is in the
launcher as Inspector.

- **Windows.** The list on the left is `Compositor.windows`: each window's program, with what it is
  when it is not an application's window, as "Shell (panel)", its title and its number, dimmed for
  one that offers no controls, such as the Terminal's, and kept current as windows open, close and
  change title.
- **Controls.** Choosing a window reads its controls into the outline on the right, one row per
  control: its key, role, name and value, dimmed while it is disabled. Right and Left open and close
  a row's controls, as in Files. The outline is read again after the window's controls change, at
  most a few times a second, so a window rebuilding as the pointer crosses it is not read on every
  motion, and is redrawn only when what it shows changed, so the Inspector can inspect itself.
- **The control chosen.** Below the panes are its path and where the part of it in view is, its role,
  name, description and state, and its value with its range and options. The compositor highlights
  the part in view over the window (`Compositor.highlight`), following the window as it moves, until
  another control or window is chosen or the Inspector closes. It asks to float at 600 by 340 units,
  enough for both panes beside a window it inspects.
- **Acting on it.** Set gives it the value field's text, as `set` does, for a control that takes
  one; Enter in the field does the same. A button for each action it takes asks for that action,
  and Enter or a second press on a row activates it. The status bar says what happened, or why the
  window refused.

It declares `windows:automate`, which no bundle may, and is opened as itself from the launcher. It
runs from the suite with `--smoke`, which ends at its first frame.
