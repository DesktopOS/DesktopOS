# Window management (proposal)

This is a proposal for where window management goes next. What the compositor does, including
stacks of tabbed windows, floating windows, workspaces kept across restarts, where an
application's windows go back to, and the decisions behind them, is described in
[windows.md](windows.md#layout-and-decorations). This document holds only what is still ahead;
each item moves into windows.md as it lands.

The aim is that the computer manages window geometry and the person manages intent: windows
fill useful, non-overlapping parts of the screen, arrangements persist, an application comes back
to where it was, and floating is an explicit exception rather than the default.

## Decisions for what is ahead

- **Window kind comes from the protocol, not from self-classification.** A client may say a window
  has a parent (a dialog) and give size hints. A dialog floats over its parent; a fixed-size
  window should float by default. The person can float or tile any window, and that choice is
  remembered per application and overrides the hints. Applications do not declare themselves
  "primary" or "companion".
- **Labels such as "Editor" or "Reference" are not inferred.** They emerge from what the person
  put where, and a stack may be given a name.
- **Per-instance context, such as a project directory, may come from the client**, since it only
  refines placement within the application the Loader named.
- **Multiple displays get a saved layout per set of connected displays**, rather than reflowing one
  layout across them: deterministic, and what docking needs. This waits on the compositor driving
  more than one output.

## Proposed

- A fixed-size hint beside `Window.setSize`, so a window that cannot be resized floats by default.
- Names for stacks.
- Collapsed stacks drawn as drop targets while dragging, and forgotten after a period without use
  or when an arrangement is built over them, rather than only when a workspace's bound on what it
  remembers is reached or it is reset.
- Per-instance context from the client to choose among an application's places in a workspace.
- Dragging a window to a workspace's button on the panel, or between workspaces in an overview.
- The [launcher](../apps/shell/launcher.md), which lists applications, workspaces, settings and
  commands, also finds files.
- Drawers: a Super shortcut summons and dismisses a tool, such as a terminal, over the workspace.
- Launching a workspace's applications when it is first activated, then full session restore
  through a protocol applications opt into.
- A saved layout per set of displays, once there is more than one output.
- An optional focus-follows-pointer setting; click-to-focus with click-through stays the default.
- A standard way for background programs to report state to the panel, rather than each drawing
  its own icon.
