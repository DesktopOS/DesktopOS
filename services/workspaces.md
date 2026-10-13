# Workspaces (proposal)

This is a proposal for where window management goes next. What the compositor does today,
including stacks of tabbed windows, floating windows, workspaces kept across restarts, where an
application's windows go back to, and the Super-key shortcuts, is described in
[windows.md](windows.md#layout-and-decorations); this document says what it should become and
the order to build the rest in. Each phase moves into windows.md as it lands, and this
document shrinks to what is still ahead.

The aim is that the computer manages window geometry and the person manages intent: windows
fill useful, non-overlapping parts of the screen, arrangements persist, an application comes back
to where it was, and floating is an explicit exception rather than the default.

## Model

```text
Workspace          a named task context; one per screen at a time
  Tree             splits whose dividers are fractions, as Layout's are today
    Stack          a leaf: zero or more windows shown as tabs, one at a time
      Window
  Floating layer   framed windows placed by the person, above the tree
```

A **stack** is a leaf of the split tree, with its windows as tabs. Stacking is how a workspace
holds many windows without subdividing the screen into ever-smaller tiles.

A **workspace** owns a tree, a floating layer and its own keyboard focus. Workspaces have names,
and a new one can be left with a default name and named later.

There is no separate *region* or *slot* object. Where an application belongs is a **placement
memory**: the stack an application identity last occupied in a workspace. A stack whose windows
have all closed collapses (its space goes to its neighbors) but keeps its place in the tree while
it remembers an application, so that application reopens there. This much is built; see
[windows.md](windows.md#where-windows-go-back-to). Still to come: collapsed stacks drawn as drop
targets while dragging, and forgotten after a period without use or when an arrangement is built
over them, rather than only when the bound on what a workspace remembers is reached or it is
reset.

Labels such as "Editor" or "Reference" are not inferred. They emerge from what the person put
where, and a stack may be given a name.

### Decisions

- **A new window joins the focused stack as a new tab** unless placement memory names another
  stack, which it does only for an application with no window open in the workspace.
- **No learning and no "remember this arrangement?" prompt.** A workspace is always its current
  arrangement and always persists, with an explicit command to reset it.
- **Window kind comes from the protocol, not from self-classification.** A client may say a window
  has a parent (a dialog) and give size hints (minimum, preferred, fixed). A dialog floats over its
  parent; a fixed-size window floats by default. The person can float or tile any window, and that
  choice is remembered per application and overrides the hints. Applications do not declare
  themselves "primary" or "companion".
- **Floating is a toggle, not a role.** Moving between the tree and the floating layer is a new
  `configure`, which clients already handle. `panel` and `overlay` stay fixed at creation, and
  `overlay` goes back to meaning menus and popups only.
- **Application identity comes from the Loader**, as the `/Desktop/Apps` name it launched or the
  full path of anything else, such as a bundle, never from the client, so a program cannot take another's place or session. Per-instance context, such
  as a project directory, may come from the client, since it only refines placement within its own
  application.
- **Window management stays in the compositor process.** A separate window manager would add a
  round trip to every frame of a drag. The model is host-testable classes beside `Scene`, `Layout`
  and `Seat`, not more of `compositor.cpp`.
- **The Windows key (Super) is the modifier for window management**, as it already is for stacks.
- **Layouts are saved in the compositor's state under `/User/State`, not in the settings store**,
  which holds preferences a schema describes and a person changes, not state a program keeps. One
  small document is read once at start and rewritten whole, so a JSON file written to a temporary
  name and renamed over the old one is enough; nothing needs queries or concurrent writers.
- **Multiple displays get a saved layout per set of connected displays**, rather than reflowing one
  layout across them: deterministic, and what docking needs. This waits on the compositor driving
  more than one output.

## Phases

### Later

- A fixed-size hint beside `Window.setSize`, so a window that cannot be resized floats by default.
- Collapsed stacks drawn as drop targets while dragging, and forgotten after a period without use
  or when an arrangement is built over them.
- Per-instance context from the client, such as a project directory, to choose among an
  application's places in a workspace.
- Dragging a window to the panel's workspace button, or between workspaces in an overview.
- The panel's launch field grows into a palette over applications, files, workspaces and commands.
- Drawers: a Super shortcut summons and dismisses a tool, such as a terminal, over the workspace.
- Launching a workspace's applications when it is first activated, then full session restore
  through a protocol applications opt into.
- A saved layout per set of displays, once there is more than one output.
- An optional focus-follows-pointer setting; click-to-focus with click-through stays the default.
- A standard way for background programs to report state to the panel, rather than each drawing
  its own icon.
