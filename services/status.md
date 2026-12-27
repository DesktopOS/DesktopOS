# Status

A program says what state it is in, and the desktop shows that as a quiet mark on its tab, its
workspace's button and the bar, or for the few things that cannot wait, as a [toast](#the-toast). A
status is a fact about a window or a [bar item](../library/bar/README.md) rather than a message: there
is one at a time, the newest replaces the last, and it goes when it stops being true. There is no
notification service and no list of messages to clear.

The compositor holds the windows' statuses ([statuses.h](compositor/statuses.h)), and each item's
service or program its item's. The Shell follows them all and draws the bar's part
([apps/shell/statuses.h](../apps/shell/statuses.h)) and the toast
([toasts.h](../apps/shell/toasts.h)). The
record is [status.capnp](../library/window/status.capnp), and as plain values, with the rules for
what one may hold, [`<window/status.h>`](../user-include/window/status.h).

## States

In order of urgency, by which one mark is chosen where several windows share a place:

| State | Means | Its line says | Goes when |
|---|---|---|---|
| Time-critical | Useless if dealt with later: a call, an alarm | What it is about | A person dismisses it, or the program withdraws it |
| Waiting for you | It cannot go on without a person | The question | The program says it has its answer |
| Failed | It stopped with a problem | The reason | A person looks at the window |
| New | There is something a person has not seen | The result, or a summary of what is unread | A person looks at the window |
| Working | It is busy and needs nothing | What it is doing, and how far along if known | The work ends |

The line describes everything outstanding rather than the last event, as "Dana and 2 others" does, so
that a newer message does not hide an older one. It is one line of at most 160 bytes.

A time-critical status also says its kind, a call, an alarm or something else, and can have up to three
buttons. A program withdraws it once it is over, and may leave a quieter one in its place, as a missed
call leaves New.

Looking at a window means giving it the keyboard focus; a dialog or a popup with the focus counts for
the window it belongs to. The compositor judges it, so that every program's status goes the same way:

- A window being looked at never becomes New or Failed. Working and Waiting for you show wherever the
  window is.
- Looking at a window ends its New or Failed, and tells the program.
- A window that can be seen but does not have the focus keeps its status, and marks its own tab and
  nothing above it.

Looking at a bar item means opening its menu or its slider, or pressing its icon if that is all it
does.

A status goes with its window or item, is not kept across a restart, and has no effect on sleep: a program
that needs the computer awake takes a [power hold](power.md#holding-the-machine-awake).

## Where it shows

A mark appears at each step between a person and the window:

| Place | Shows | For which windows |
|---|---|---|
| Tab or caption | The window's own mark, and its line as a tooltip | Every window |
| Workspace's button | The most urgent mark in the workspace | Those not on screen |
| Bar item | Its own mark on its icon, and its line in the tooltip | Every item on the bar |
| Bar | The most urgent mark anywhere, and how many are waiting for a person | Those not on screen, and every window and item waiting for a person |

Each state's mark has a shape as well as a color, drawn by `drawing::drawStatus`
([`<drawing/status.h>`](../user-include/drawing/status.h)) wherever it appears: a red disc with an
exclamation mark, an amber disc with a question mark, a red cross, a blue dot, and a ring filled as
far as the work is. On a tab it is between the icon and the title, and a tab too narrow for both goes
without ([Layout and decorations](windows.md#layout-and-decorations)). The tooltip is drawn by the
compositor beneath the tab, once the pointer has rested on it for half a second, and goes as the
pointer leaves or presses. A window that is fullscreen has no caption, and hides the bar on its
output.

With nothing to report, the bar shows nothing extra. Pressing its mark opens the list: a row for each
window or item with a status, with its mark, line, title and workspace, in order of urgency and then
newest first. Choosing a row goes to its window, or opens the item's menu. A status with no line is
named by its state. An item a person has hidden from the bar shows only a time-critical status.

### The status key

Super+; goes to the most urgent status, a window's by bringing it forward and an item's by opening its
menu, and from that one, to the next in the list's order, and after the last to the first. While a
toast is up and does not have the keyboard, it moves the keyboard there instead. The compositor sends
it to the panel as `status` ([Panel events](windows.md#panel-events)), and the Shell chooses, since
the order is the list's.

## The toast

A time-critical status is shown over whatever a person is doing, at the top right under the bar, or at
the top over a fullscreen window: the program's icon and name, the line, the buttons its program gave
it, and a cross. It stays until it is answered, dismissed or withdrawn.

- **A button** is passed to the program, which may then bring one of its windows forward
  ([Activation](windows.md#activation)).
- **The cross** ends the status and tells the program. Pressing the text goes to the window, or opens
  the item's menu, and leaves the status as it is.
- **The keyboard** stays where it is as a toast appears. Super+; moves it to the toast's first button,
  where Tab and Enter work it and Escape dismisses the status the focus is in. It goes back once the
  toast closes.
- **A press counts** only once what is in the toast has stayed in place for half a second, so one meant
  for what was there before does nothing.
- **Several programs** each have their own part, the newest at the top, up to three. A program with
  more than one has only its newest there. The rest are in the list.
- **It appears** on the display in use, is left out of [screenshots](windows.md#screenshots), and makes
  no sound. A volume or brightness [notification](../apps/shell/README.md#notifications) meanwhile is
  its last row.

A dark display is lit for a new one, as by a key, and goes dark again after its usual time; a
[closed lid](windows.md#display-blanking) keeps it dark, and a sleeping computer does not wake.

Over the lock screen, the toast shows only the program and the kind, such as "Incoming call", with
Dismiss. The line and the program's buttons show once the session is unlocked. The lock screen keeps the
keyboard.

### Who may interrupt

A program needs `windows:interrupt`. An installed application is given it on its
[review sheet](policy.md#the-review-sheet), and a program started from a Terminal has it with
[full access](../library/loader.md#declared-use). [Linux's programs](vms/bridge.md#notifications) have
it from the start, but for a [Linux tool](vms.md#linux-tools), which has a review sheet. The
time-critical status of a program without it is shown as Waiting for you, without its buttons.

An application is listed in the `system.panel.interrupt` setting, on the Panel page of Settings, once it
has interrupted, where it can be turned off. That takes effect at once, on a status already showing too.

A bar item's time-critical status interrupts if its service's manifest declares the scope, or for an
[application's item](../library/bar/README.md#items-of-applications), if the application was given it.
The system's own are not listed in the setting.

What a program in a Terminal reports is never time-critical ([Program
status](terminal.md#program-status)).

## Where it comes from

| Source | Status |
|---|---|
| A Terminal | How a long command ended, and what programs in it [report](terminal.md#status) |
| Files | Working with progress for a copy, move or delete that takes [more than two seconds](../library/ui/files.md#progress-and-errors), then New or Failed |
| Chromium | Downloads as Working with progress, Waiting for you while one needs keeping, then New or Failed. A site's notifications as New, with the latest one's title and how many others are open |
| Linux's programs | Their [notifications](vms/bridge.md#notifications), as a site's, on the program's window, or its [tray icon](vms/bridge.md#tray-icons) while it has none. Time-critical for one marked critical and for an incoming call |
| The battery's item | Time-critical once it is [almost empty](power.md#the-battery-on-the-bar) |
| The crash reporter's item | Failed, naming what [crashed](crashreporter.md#on-the-desktop), or that the [GPU](crashreporter.md#the-gpu) failed |
| The desktop | Waiting for you, on the window of a program it has [something to ask](#what-the-desktop-asks) for |

### What the desktop asks

The desktop can have something to ask a person on a program's behalf, as the Policy service does for
[proposed settings](policy.md#proposed-settings). It is asked once they are at the program's window.
Until then the window is Waiting for you with the question as its line, in place of what the program
says, whose own status shows again after.

`Compositor.attend` does this. It takes the sessions of the program and of those that launched it, nearest
first, and the window is that of the first with one, or else one of the application it names. It
answers once that window is looked at, at once if it is already or there is no such window, and
as it closes. The caller's connection ending withdraws it. Only a program given `windows:trusted`, the
Policy service, may call it. Choosing such a status brings the window forward, and its program is not told.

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

A bar item's status is part of its state, `BarItem.State.status`: a service or program sets
`bar::State::status` and publishes it. [`bar::Publisher`](../library/bar/README.md#publishing-an-item)
stops showing a New or Failed status once a person has looked, and one that was dismissed, until the item
publishes another. A button of a time-critical one calls `activate` with its id, and dismissing calls
`dismissed`.

`Compositor.light` lights a dark display, and `HudPlacement.toast` and `lockedToast` place the toast's
[HUD surface](windows.md#hud-surfaces).

A working status keeps its serial and the time it began as its line and progress change, so work that
reports each step does not move about the list, and progress is kept in hundredths, so reporting every
byte wakes nobody.

## Testing

`window statuses` tests the compositor's rules on the build machine, `window frames` where the mark is
drawn, `terminal reports` what a Terminal makes of what programs write, and `declarative controls`
what the bar, the list and the toast show. `idle blanking` tests lighting a dark display, and
`input routing` that a toast leaves the keyboard alone. The suite's `useStatus` sets, lists, chooses and clears statuses
against the running compositor, and lists the one a program in a Terminal reports.
