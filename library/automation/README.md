# Automation

A window's controls can be reached from outside it: listed with what each is, what it holds, the
state it is in and where it is, given values and activated as a person would. One protocol serves
[`hey`](../../apps/hey/README.md), which does this from the command line;
[`tui`](../../apps/tui/README.md), which draws a window's controls as text and takes keys for
them; the suite's UI tests, which check what a window shows without looking at its pixels; the
[Inspector](../../apps/inspector/README.md), which shows a window's controls and highlights one over
it; and the Shell's [keyboard hints](../../apps/shell/README.md#keyboard-hints), which label the
focused window's controls for activation by typing.

Every window the toolkit shows serves its controls this way; nothing an application writes is
needed. The controls are the [control tree](../ui/README.md#controls) as its
[accessibility semantics](../ui/README.md#accessibility) describe it, in the desktop's one
[vocabulary for controls](../description/README.md), and each is named by its
[key path](../ui/README.md#state-and-identity).

## Reaching a window

The compositor introduces a program to a window and then stands aside:

```mermaid
sequenceDiagram
  participant P as Program with windows:automate
  participant C as Compositor
  participant W as Window's program
  W->>C: Window.automation (kept waiting)
  P->>C: Compositor.windows
  C-->>P: the windows, which offer their controls
  P->>C: Compositor.automate(window)
  C-->>W: one end of a new channel
  C-->>P: the other end
  P->>W: Automation.get / set / execute
```

- **Offering.** A window offers its controls by keeping a `Window.automation` call waiting, and
  calls it again after each answer. A window that never calls it cannot be reached. The compositor
  keeps up to `window::kMaximumAutomationWaiting` channels for a window that has offered but is not
  waiting, and refuses more with `kBusy`.
- **Listing.** `Compositor.windows` lists every window but the trusted window, tooltips and a
  drag's icon: its identifier, its kind (a window, dialog, panel, popup, menu, HUD surface or
  overlay), the window it belongs to, its program and title, whether it offers its controls,
  whether it is focused, current and on screen, and the workspace holding it. It waits for a change
  when asked with the generation it last answered, as `Compositor.workspaces` does.
- **Asking.** `Compositor.automate` makes a channel, hands the window one end at its waiting
  `Window.automation` and the asker the other. Calls then go between the two programs directly.
  The window serves [`Automation`](automation.capnp) on its end.

A window need not be on screen to be used this way, and a program that shows windows to a person
itself can [keep them off it](../../services/windows.md#windows-used-off-screen) while it does.

These calls need `windows:automate`, which a manifest declares and a bundle may not
([what a bundle may use](../loader.md#what-a-bundle-may-use)). Like any scope it is bounded by the
launcher's authority, so a program started by one without it does not have it
([bounded launches](../loader.md#bounded-launches)). `hey`, `tui`, the Inspector, the Shell and
the test suite declare it.

### The trusted path

Nothing outside reaches the surfaces on which the system asks a person something only they may
answer:

- **The trusted window**, on which Policy shows the review and key sheets
  ([the trusted path](../../services/windows.md#the-trusted-path)), cannot offer its controls:
  `Window.automation` is `kNoCall` for it, and `Compositor.windows` leaves it out. The sheets'
  window hosts do not offer them either.
- **The powerbox's file dialogs**, which the Open service draws in a dialog the program made of its
  own window and takes over ([the powerbox](../../services/open.md#the-powerbox)), are listed as
  that program's dialogs, but the Open service's window host does not offer their controls, so
  `Compositor.automate` refuses them with `kNoCall`.

Automation acts inside the program that serves it, on its control tree, and synthesizes no input
through the compositor, so it reaches only what that program offers. A channel the program kept to
a dialog it gave the powerbox, with `Window.connect`, closes as the Open service takes the dialog
over ([dialogs drawn by another program](../../services/windows.md#dialogs-drawn-by-another-program)).

The suite's `useAutomation` opens a trusted window and a powerbox dialog and checks both.

## The protocol

Calls name a control by its path, the keys from the window's root joined with slashes, or by any
ending of it after a slash: `apply` finds `window/footer/apply` while no node's own key is `apply`,
as [`Tree::find`](../ui/README.md#state-and-identity) matches, and the first such node in
declaration order otherwise. An empty path is the root. Each answer carries the window's
generation, which counts the declarations it has applied since it started, so a caller can tell
whether what it read is still current.

| Call | Does |
|---|---|
| `get(path, depth, first)` | The node and `depth` levels of those inside it, 0 for the node alone, its own children from the one numbered `first` on |
| `rows(path, first, count)` | A table's rows from `first` on, in the order it shows them |
| `lines(path, first, count)` | An editor's lines from `first` on |
| `image(path, width, height, first)` | The picture a control shows, made to fit `width` by `height` pixels, from its row `first` on |
| `set(path, value)` | Gives the node a value, as typing or choosing it would |
| `execute(path, action)` | Focuses, activates, steps, expands or collapses the node |
| `sort(path, column, descending)` | Sorts a table by a column, as its header does |
| `dismiss()` | Closes what is open over the window, or a popup or dialog itself, choosing nothing |
| `changed(since)` | Answers once the generation differs from `since` |
| `settle()` | Answers once no work an action started is under way |

A node reports its role, its name (its text, or what an icon or slider describes itself as), its
tooltip as its description, its value as text, a combo box's options, a range and where in it the
node is, whether it is checked, enabled, focusable, focused, pressed, expanded, secret, a heading or
the default button, whether `set` takes a value, the actions `execute` takes, its bounds in the
window's logical units and the part of them in view, and its children. A value longer than
`description::kMaximumValue` bytes is cut at a character's end and marked cut.

One answer fits in a message, at most 64 KB, so a large tree is given in parts: each node says how
many children it has, and where an answer left some out, reading that node's path from the first one
missing gives more of them, always at least one.
[`automation::Controls::get`](../../user-include/automation/automation.h) does so until the tree
is whole, starting over if the window changed between reads.

A table's node has its columns, the order it is sorted in and how many rows it has. `rows` gives the
rows, as many as fit in an answer: each has a cell for each column, whether it is selected, its
picture, its place in an outline, and its identity, such as the path of a file Files lists.
`automation::Controls::rows` asks until it has all of them, starting over as `get` does.

An [editor](../ui/editor.md)'s node has how many lines it has and the one its caret is on, and `lines`
gives them, each cut to `description::kMaximumValue` bytes, as `rows` gives a table's. A node
showing a [picture](../ui/README.md#images) has its size, and a number that changes when it does, so
a reader need fetch only a new one. `image` gives the pixels, as red, green and blue in sRGB over the
window's face color, no larger than the picture or `automation::kLargestImage` either way. What
another program draws in the picture's place, as a film's, is not given.

A window not yet drawn answers `get` once it has been, since its controls have no place until then.

`set` takes, by role:

| Control | Value |
|---|---|
| Text field | Its whole text, which a newline or other control character, or text past its length limit, makes `kInvalid` |
| Spin box | A number within its range |
| Slider | A number within its range, which lands on a whole step |
| Combo box | One of its options |
| Check box | `on` or `off`; a person cannot make one mixed, so neither can this |
| Radio button | `on`, which selects it; one is turned off only by selecting another |
| Color picker | `#RRGGBB` |
| Table | The first cell of a row, which selects that row |

Each runs what the control runs when a person does the same, such as a combo box's `changed`
action. `execute` takes the actions the node lists: `focus` moves keyboard focus to it, `activate`
does what a press, Space or Enter would, which for a text field is running its action, as an
address bar goes where it was told, `increment` and `decrement` step a slider, spin box,
table's selection or scroll region, and `expand` and `collapse` open and close a combo box's list, a
color picker's panel, or the rows beneath an outline's selected row.

`sort` names a column by its key, and `Table.sorts` says whether a table takes it. `dismiss` closes a
combo box's list or a context menu open over the window, as Escape would. With neither, it closes a
popup, menu or dialog the window host shows for a declaration, as its close button would, which ends
the channel; an application's own window takes `kNoCall`.

A call fails with `kNotFound` for no node at the path, `kNotReady` for a disabled one, `kNoCall`
for a value or action the node does not take or the rows, lines or picture of one with none, and `kInvalid` for a value it does not take. An
answer to `set` or `execute` comes once the window has rebuilt its declaration after the change.
Work the action handed to the window host to finish later, such as saving, may still be running;
`settle` waits for it, and never answers while that work waits for a person, as a file dialog does.

### Highlighting

`Compositor.highlight` draws the selection color over a rectangle of a listed window's content,
given in its logical units, as a drop hint is drawn, and keeps it over the window as the window
moves, until it is replaced or taken away or the window or the connection that asked closes
([windows.md](../../services/windows.md#automation)). The compositor draws it rather than the
window, so inspecting a window changes nothing it draws, and the highlight is where the window
is on the screen, whatever the window's program does. It also needs `windows:automate`.

## The toolkit's side

[`ui::WindowHost`](../../user-include/ui/host.h) offers its window's controls unless
`Options::automation` is off, and the hosts of its declared popups and dialogs offer theirs as it
does. The popup showing a control's overlay, such as a combo box's list, offers none: the control
in the owner's tree reports what the overlay shows. The Open service's file dialog and Policy's
sheets turn it off. The host answers from its tree
([automation.cpp](../ui/automation.cpp)): `Control::semantics` for what a node is, `Control::rows`
for a table's rows, `Control::lines`, `image` and `sort` for those, `Tree::act` for `execute`, and `Tree::set`, which calls `Control::set`, for `set`. After either, it carries out
what the tree asked for, as it does after input, and rebuilds the declaration. Calls waiting on
`changed` or `settle` end when the host stops, and its `idle` waits for them.

An anchored popup opens only for a window with the focus, and closes as it loses it
([anchored popups](../../services/windows.md#anchored-popups)), so activating a control that opens one
in a window without the focus shows nothing. A dialog opens either way.

What the protocol does not reach: the items of a context menu, which are not nodes of the tree;
tooltips; and the window's
[commands](../ui/commands.md), which the launcher runs through the compositor. A window drawn
without the toolkit, such as the Terminal's, offers nothing.

## The client

[`<automation/automation.h>`](../../user-include/automation/automation.h), in
`libautomation.so`, lists the windows (`automation::Desktop`), opens a channel to one and
highlights its controls, and reads, sets and activates them (`automation::Controls`), with plain
values for nodes and windows; the nodes' are the [description library's](../description/README.md).
`description::find` matches a path in a tree read as the window does, and `automation::findWindow`
finds a window by identifier, program or title. The library also carries the schema's code, which
libui serves it with.
