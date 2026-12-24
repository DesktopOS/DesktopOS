# Status

A program says what state it is in, and the desktop shows that as a quiet mark on its tab, its
workspace's button and the bar. A status is a fact about a window rather than a message: there is
one at a time, the newest replaces the last, and it goes when it stops being true. There is no
notification service and no list of messages to clear.

The compositor holds the windows' statuses ([statuses.h](compositor/statuses.h)), and the Shell
follows them and draws the bar's part ([apps/shell/statuses.h](../apps/shell/statuses.h)). The
record is [status.capnp](../library/window/status.capnp), and as plain values, with the rules for
what one may hold, [`<window/status.h>`](../user-include/window/status.h).

## States

In order of urgency, by which one mark is chosen where several windows share a place:

| State | Means | Its line says | Goes when |
|---|---|---|---|
| Time-critical | Useless if dealt with later: a call, an alarm | What it is about | A person answers it, or the program withdraws it |
| Waiting for you | It cannot go on without a person | The question | The program says it has its answer |
| Failed | It stopped with a problem | The reason | A person looks at the window |
| New | There is something a person has not seen | The result, or a summary of what is unread | A person looks at the window |
| Working | It is busy and needs nothing | What it is doing, and how far along if known | The work ends |

The line describes everything outstanding rather than the last event, as "Dana and 2 others" does, so
that a newer message does not hide an older one. It is one line of at most 160 bytes.

A time-critical status is shown as Waiting for you.

Looking at a window means giving it the keyboard focus; a dialog or a popup with the focus counts for
the window it belongs to. The compositor judges it, so that every program's status goes the same way:

- A window being looked at never becomes New or Failed. Working and Waiting for you show wherever the
  window is.
- Looking at a window ends its New or Failed, and tells the program.
- A window that can be seen but does not have the focus keeps its status, and marks its own tab and
  nothing above it.

A status goes with its window, is not kept across a restart, and has no effect on sleep: a program
that needs the computer awake takes a [power hold](power.md#holding-the-machine-awake).

## Where it shows

A mark appears at each step between a person and the window:

| Place | Shows | For which windows |
|---|---|---|
| Tab or caption | The window's own mark, and its line as a tooltip | Every window |
| Workspace's button | The most urgent mark in the workspace | Those not on screen |
| Bar | The most urgent mark anywhere, and how many are waiting for a person | Those not on screen, and every one waiting for a person |

Each state's mark has a shape as well as a color, drawn by `drawing::drawStatus`
([`<drawing/status.h>`](../user-include/drawing/status.h)) wherever it appears: a red disc with an
exclamation mark, an amber disc with a question mark, a red cross, a blue dot, and a ring filled as
far as the work is. On a tab it is between the icon and the title, and a tab too narrow for both goes
without ([Layout and decorations](windows.md#layout-and-decorations)). The tooltip is drawn by the
compositor beneath the tab, once the pointer has rested on it for half a second, and goes as the
pointer leaves or presses. A window that is fullscreen has no caption, and hides the bar on its
output.

With nothing to report, the bar shows nothing extra. Pressing its mark opens the list: a row for each
window with a status, with its mark, line, title and workspace, in order of urgency and then newest
first. Choosing a row goes to its window. A status with no line is named by its state.

### The status key

Super+; goes to the window with the most urgent status, and from the window of one, to the next in the
list's order, and after the last to the first. The compositor sends it to the panel as `status`
([Panel events](windows.md#panel-events)), and the Shell chooses, since the order is the list's.

## Where it comes from

| Source | Status |
|---|---|
| A Terminal | How a long command ended, and what programs in it [report](terminal.md#status) |

## The calls

`Window.setStatus` says what a window's program is doing, and answers with the state it is taken as:
none for a New or Failed while a person is looking. A tiled or floating window can have one, but not a
dialog, a popup or the panel. A record that breaks the rules `window::problemOf` checks is refused and
changes nothing. Programs reach it through `window::Window::setStatus`, or in the toolkit
`ui::WindowHost::setStatus`, which keeps the latest and forgets one that has been seen.

The program hears what a person does with its status as input:

| Event | When |
|---|---|
| `statusChosen` | The status was chosen, from the list or with the status key; the window comes forward after it |
| `statusSeen` | Looking at the window ended its New or Failed |
| `statusAction` | A time-critical status was answered with the button it names, or dismissed when it names none |

`Compositor.statuses` lists each window with a status, with its program, title, workspace, whether it
is on screen and when the status began, and then waits for a change. `Compositor.showStatus` brings a
window forward by its status, or answers a time-critical one, which it names by `serial` so that an
answer to one status never reaches the next. Both need `windows:desktop`, since a line can say what a
person is doing in another program.

A working status keeps its serial and the time it began as its line and progress change, so work that
reports each step does not move about the list, and progress is kept in hundredths, so reporting every
byte wakes nobody.

## Testing

`window statuses` tests the compositor's rules on the build machine, `window frames` where the mark is
drawn, `terminal reports` what a Terminal makes of what programs write, and `declarative controls`
what the bar and the list show. The suite's `useStatus` sets, lists, chooses and clears statuses
against the running compositor, and lists the one a program in a Terminal reports.
