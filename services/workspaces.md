# Workspaces (proposal)

This is a proposal for where window management goes next. What the compositor does today is
described in [windows.md](windows.md#layout-and-decorations); this document says what it should
become and the order to build it in. Each phase replaces the corresponding part of windows.md as
it lands, and this document shrinks to what is still ahead.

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

A **stack** is a leaf of the split tree. With one window it looks like today's tile; with more,
its caption becomes a tab strip. Stacking is how a workspace holds many windows without
subdividing the screen into ever-smaller tiles.

A **workspace** owns a tree, a floating layer and its own keyboard focus. Workspaces have names,
and a new one can be left with a default name and named later.

There is no separate *region* or *slot* object. Where an application belongs is a **placement
memory**: the stack an application identity last occupied in a workspace. A stack whose windows
have all closed collapses (its space goes to its neighbors) but keeps its place in the tree while
it remembers an application, so that application reopens there. Collapsed stacks are drawn as
drop targets while dragging, and are forgotten after a period without use or when an arrangement
is built over them.

Labels such as "Editor" or "Reference" are not inferred. They emerge from what the person put
where, and a stack may be given a name.

### Decisions

- **A new window joins the focused stack as a new tab**, unless placement memory names another
  stack. It disturbs no other window. Splitting is one drag or shortcut away. An empty workspace's
  first window fills it.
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
- **Application identity comes from the Loader**, as the `/Desktop/Apps` name it launched, never
  from the client, so a program cannot take another's place or session. Per-instance context, such
  as a project directory, may come from the client, since it only refines placement within its own
  application.
- **Window management stays in the compositor process.** A separate window manager would add a
  round trip to every frame of a drag. The model is host-testable classes beside `Scene`, `Layout`
  and `Seat`, not more of `compositor.cpp`.
- **The Windows key (Super) is the modifier for window management.** The compositor keeps every
  key pressed while it is held, and Super itself, from windows.
- **Layouts are saved in a file under `/Home`, not in the settings store**, which is key-value TOML
  and suits preferences rather than a tree of state. One small document is read once at start and
  rewritten whole, so a structured text file (JSON or TOML) written to a temporary name and renamed
  over the old one is enough; nothing needs queries or concurrent writers.
- **Multiple displays get a saved layout per set of connected displays**, rather than reflowing one
  layout across them: deterministic, and what docking needs. This waits on the compositor driving
  more than one output.

## Phases

### 1. Stacks

Leaves of `Layout` become stacks. The caption becomes a tab strip: one tab looks like today's
caption, and each tab has its own close button. The minimize button goes, since a stack does its
job. A new window becomes a tab in the focused stack. Closing the selected tab selects its
neighbor; closing a stack's last window removes the stack as today. The compositor gains
Super-key shortcuts, starting with switching tabs.

No protocol change. Host tests cover stack membership, selection, and that removing a stack's
last window still restores the arrangement that preceded it.

### 2. Rearranging

Dragging a caption or tab shows drop targets drawn by the compositor: beside, above or below a
stack, or into it as a tab. Keyboard commands move focus to the stack left, right, above or below,
and move a window in a direction. Focus mode draws one stack over the whole work area without
changing the tree, and leaving it restores the arrangement exactly.

### 3. Floating and dialogs

A floating layer above the tree, with frames that move, resize and raise. Every window gets a
float/tile command, and dropping a tab away from any target floats it. `createWindow` gains an
optional parent and size hints; a window with a parent is a dialog, centred on its parent and
given focus. Settings and the shell's power prompt are the first dialogs.

### 4. Workspaces

Several workspaces, each with its own tree, floating layer and focus, kept in memory. The panel
shows the current workspace's name with a menu to switch, create, rename and delete, and Super
shortcuts switch workspaces and send a window to another.

### 5. Identity and persistence

The compositor learns each window's application from the Loader. Every workspace's tree, ratios,
stacks, floating geometry and placement memory are saved under `/Home` and restored at boot, with
no applications launched. Collapsed stacks remember application identities, so a returning
application goes back where it was.

### Later

- The panel's launch field grows into a palette over applications, files, workspaces and commands.
- Drawers: a Super shortcut summons and dismisses a tool, such as a terminal, over the workspace.
- Launching a workspace's applications when it is first activated, then full session restore
  through a protocol applications opt into.
- A saved layout per set of displays, once there is more than one output.
- An optional focus-follows-pointer setting; click-to-focus with click-through stays the default.
- A standard way for background programs to report state to the panel, rather than each drawing
  its own icon.
