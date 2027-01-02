# Desktop shell

Production boots `Shell` with the environment configured in the root Meson file.
The top bar is one row: a button for each workspace, the launcher's icon, Quick Launch and the
current window on the left, then a spacer, then the icons of the [bar items](#bar-items) services
publish, such as the battery, brightness, volume and Wi-Fi, and a local-time clock at the far right,
written as the [region settings](../../library/locale.md#the-region-settings) have it. A one-unit rule sets the workspaces apart from the
launcher, and Quick Launch from the current window. The controls the UI library has no control for,
the workspace and application buttons and the rules, are the shell's own ([bar.h](bar.h)).
It is dark and translucent, drawn with the bar's HUD palette (`ui::hudColors`). The launcher,
notifications and the menus and sliders it opens are drawn with the denser, outlined palette of
HUD surfaces that open over windows; the Rename dialog and the items' dialogs keep the classic
palette, since the compositor frames them as windows. See
[HUD surfaces](../../library/ui/style.md#hud-surfaces).
Nothing is positioned manually, which gives the icons hit testing; a row divides
leftover width among zero-width children, and the spacer is the only one.

Clicking a menu or slider's bar button again dismisses its popup. Clicking a different
popup button switches to that popup. This uses the shared
[popup trigger input handling](../../library/ui/README.md#interaction).

## Launcher

The launcher's icon, or Super+Space, opens the [launcher](launcher.md): the installed
applications, the clipboard's history, the workspaces, the settings domains, the power actions and
a Run row for any other program, searched as they are typed. Super+Shift+V opens it at the
[clipboard's history](launcher.md#the-clipboard-menu).
It is a [launcher](../../library/ui/launcher.md) of the UI library's, as each application's menu is.

The shell starts nothing itself: the [Open service](../../services/open.md) opens what the
launcher asks for as itself (see [Opening programs](launcher.md#opening-programs)), and a program
that opens no windows, such as `zsh` or `top`, runs in a new Terminal window
(see [Terminal launches](#terminal-launches)), and anything else starts by itself. Launch failures
appear on the bar at the start of the spacer, when they fit there. The clock wakes at minute boundaries, or every second
while its tooltip is targeted, and is an element of the bar. Closing applications leaves the bar
available for another launch.

What the shell opens starts with the initial environment, the one the shell itself starts with, not
the shell's own. Production sets PATH, HOME, SHELL, TMPDIR, TERM, COLORTERM, LC_CTYPE, SSH_AUTH_SOCK and PWD, and leaves
LANG unset so programs follow the [region settings](../../library/locale.md#the-c-library). Shell does not
run zsh startup scripts; `.zshrc` customization applies when zsh starts.

## Emoji

Super+Ctrl+Space opens the [emoji picker](emoji.md), which types what is chosen into the window in
use.

## The guide to the keys

Holding a Super key alone for a moment shows the guide to the keys while it is held
([services/windows.md](../../services/windows.md#the-guide-to-the-keys)): a passive
[HUD surface](../../services/windows.md#hud-surfaces) where the launcher opens, which takes neither
the pointer nor focus. Its left column, headed by the focused window's application, lists that
window's [commands](../../library/ui/commands.md) that have keys, those that cannot run now grayed;
its right column, **Desktop**, the compositor's keys. A window with no commands with keys leaves
only the right one. Letting go of Super, or pressing another key with it, hides it, and it is not
shown while the launcher or the emoji picker is open.

The window's commands are read each time it is shown, and the compositor's keys the first time, since
they do not change. Two columns of 296 units fit a screen 640 units wide. Each row is a line
of text, so a window with more commands with keys, or a larger font, makes the guide taller, and
the compositor holds it inside the screen.

## Keyboard hints

Super+J labels the controls of the focused window, or of the current window while the panel has
focus, so a person can press or type into one by typing its label
([panel events](../../services/windows.md#panel-events)). The Shell reads the window's controls over
[automation](../../library/automation/README.md), and lays a transparent
[HUD surface](../../services/windows.md#hud-surfaces) over the window's content, at its size, on which
each control a press acts on, or that is typed into or moved with the keys, has its label at its
top left, in capitals on yellow. Labels are one letter while there are no more such controls than
letters, the home row first, and two letters beyond that, given in reading order, top to bottom and
then left to right along a line.

Typing a label's letters narrows the labels shown to those they begin. Finishing one takes the
labels away and, once focus is back on the window, which a popup the control opens needs, activates
the control as a press would, or focuses it if it is a field, spin box, slider or table. A letter no
label goes on with starts over, Backspace takes the last letter back, and Escape, Super+J again, a
press or focus leaving the labels takes them away. A window that offers no controls, such as the
Terminal's, or has none to label, shows none; nor does the trusted window, which does not offer
them. Choosing the controls and their labels is [hints.h](hints.h), which `shell hints` tests on the
build machine.

## Power

The [Power service](../../services/power.md) does the work; the shell only
requests and displays, and makes no shutdown decisions itself.

Lock, Sleep, Shut Down and Restart are the launcher's Power menu. Lock asks the [Lock
service](../../services/lock.md) to lock the session, as Super+L does. Sleep suspends the machine
and returns
once it wakes; a machine that cannot suspend leaves "This computer cannot sleep" in the status line,
and the log says which device kept it awake; one that wakes with a device its driver could not
bring back leaves "A device did not wake", and the log names it.

Menus use the [shared menu controls](../../library/ui/README.md#interaction): hover selects a row;
Up/Down wrap through enabled rows, Home/End select the ends, Enter/Space activate, and Escape
or Tab dismiss. The selected workspace has a radio mark in the gutter. Menus scroll if the
output constrains their height.

The machine's power button suspends it without involving the shell; see
[the buttons](../../services/power.md#the-buttons).

The first frame any of the shell's bars presents is also how an installed build says it
works, whichever output it is on: if the loader is counting the build's boots, the shell runs `sysinstall --confirm`
through the Open service, with no window, which stops the count. If the loader
started this build because the newer one never got this far, the status line says
so. See [falling back](../../kernel/boot.md#falling-back).

The battery is a [bar item](#bar-items) of the [Power service's](../../services/power.md#the-battery-on-the-bar).

Hovering over an item's icon or the clock for half a second opens a
[tooltip](../../library/ui/README.md#tooltips) without taking keyboard focus or intercepting
pointer input. An item's tooltip is its own. The clock shows the full
local date, time with seconds and time zone in the same conventions. The clock is as wide as the
widest hour it can show, in the region settings and font the bar is drawn with and at its output's
scale.
Service updates refresh visible tooltips. Leaving, clicking, scrolling or typing dismisses
them, and opening a menu, slider or dialog suppresses them.

## Workspaces

The bar starts with a button for each [workspace](../../services/windows.md#workspaces), in order,
once the compositor has answered `Compositor.workspaces`, which the shell follows so the buttons
change with Super shortcuts too. Each is as wide as its name, up to 160 units, which longer names
are cut short to with an ellipsis. The one shown stands on the field color with the selection color
along its bottom, as a tab does, and a workspace holding no windows has its name in the secondary
color. After its name is the most urgent [status](#status) of the windows in it that are not on
screen. Its tooltip gives its name, how many windows it holds, and for the first nine, the Super key
that shows it.

Pressing a workspace's button shows it. Pressing the shown one's opens a menu below it: Rename…,
Delete Workspace, which is disabled while there is only one, Reset Arrangement, a separator, and New
Workspace. A secondary press on any workspace's button opens the same menu at the pointer, acting on
that workspace. Delete Workspace deletes it, its windows joining the workspace before it; Reset
Arrangement forgets where applications' windows go back to in it, and whether they float there
([windows.md](../../services/windows.md#where-windows-go-back-to)); and New Workspace makes one
with a default name and shows it. The menu below the button is an
[anchored popup](../../services/windows.md#anchored-popups) and closes when it loses focus.

A workspace's button pressed and moved a few units drags the workspace, labeled with its name,
instead of acting as a press; let go over the button without moving, it acts as a press does.
Dropped on a workspace's button on another output's bar, the workspace moves to that output
(`Compositor.moveWorkspace`), keeping its number: one shown is shown there, and one alone on its
output changes places with the one shown there, as Super+Alt and an arrow move it
([windows.md](../../services/windows.md#workspaces)). The bar it came from does not take it. The
drag is the [toolkit's](../../library/ui/README.md#drag-and-drop), carrying the workspace's
identifier in the `application/x-desktop-workspace` format. On the laptop on 2026-11-17, a
workspace dragged between the panel's bar and the monitor's moved to the other display.

A window dragged by its caption or tab and dropped on another workspace's button is sent to that
workspace, as Super+Shift and its number sends it, while the workspace shown stays shown; the
compositor tints and outlines the button's target in the selection color while the window is over
it. Holding the window over the button for a little over half a second instead shows that
workspace with the window in it, still being dragged, so it can be dropped where it should go
there. Each button's target reaches the top and bottom of the panel, neighbors meet halfway
between their buttons, and the first reaches the bar's left edge, so a window pushed against the
top of the screen finds one. The shell gives the compositor these targets whenever a layout of the bar has
moved them ([windows.md](../../services/windows.md#workspaces)).

Rename… opens a dialog of the panel with the workspace's name selected in a field that has
focus, so typing replaces it, and Rename, the default button, so Enter renames; it is disabled
while the field is empty.
Cancel and the close button leave the name alone. The shell asks the compositor for each
change and shows what `Compositor.workspaces` then reports, so a refusal leaves the bar as it
was, with a message beside the field.

## Quick Launch

After the launcher's icon are the icons of the programs pinned to Quick Launch, in order: each
program's own icon, or the generic one, with its launcher entry's name as its tooltip. Pressing one
opens the program as its launcher row does. A secondary press on one offers Move Left, Move Right
and Unpin from Quick Launch, and one on the [current window](#current-window) offers Pin to Quick
Launch, or Unpin when it is there; a program with no launcher entry cannot be pinned.

The programs are the `system.panel.quickLaunch` setting ([panel.json](panel.json)), each named as
the Loader names it, or for a window of an entry its program keeps, such as a browser's web
application, as the compositor names that entry
([where windows go back to](../../services/windows.md#where-windows-go-back-to)): Terminal and Files
unless changed. The shell saves each change to it and follows it, so a change saved by the Settings
window or the `Settings` command reaches the bar too. A program the setting names that has no
launcher entry, as a bundle that has been removed, or an entry its program no longer keeps, is left
off the bar and kept in the setting.

## Current window

After Quick Launch, the bar shows the
[current window](../../services/windows.md#the-current-window) once the compositor reports one:
its program's own icon, or the generic one, and its title, as wide as they are, up to 320 units or
a quarter of the bar, which a longer title is cut short to. The shell follows `Compositor.current`,
so it changes as focus moves and as the window's title does, and finds the icon in the program's
launcher entries, as the window's frame does. Pressing it asks the window for its menu with
`Compositor.currentMenu`, which hangs below the button rather than below the window's caption icon;
pressing it again while the menu is open closes it, as Super+M does. A window with no menu ignores
the request.

## Status

Before the bar items is a mark for the most urgent [status](../../services/status.md) anywhere that is
not on screen, or that waits for a person, and after it how many wait for one. With none, it is not
there. Its tooltip is that status, and pressing it opens the list of them all, in which choosing one
goes to its window or opens its item's menu. Super+; goes to them in turn. The shell follows
`Compositor.statuses` and the bar items' own, and [statuses.h](statuses.h) decides what each place shows,
which the build machine tests.

A time-critical status is shown in the [toast](../../services/status.md#the-toast), a
[HUD surface](../../services/windows.md#hud-surfaces) that [toasts.h](toasts.h) draws. The shell follows
`Compositor.locked` to show less of it over the lock screen, asks the compositor to light a dark display
for a new one, and adds each application that shows one to `system.panel.interrupt`.

## Sleeping windows

The shell draws what each window whose program is not running says, and has the Open service start
the programs of those on screen ([restore.md](../../services/restore.md#waking-a-window)). It follows
`Compositor.asleep`, and [asleep.cpp](asleep.cpp) does the rest. In a window whose program
[crashed](../../services/restore.md#after-a-crash), Details… and Open are the crash's entries of the
crash reporter's bar item: Details… opens its dialog, and Open dismisses it first.

## Bar items

Every icon between the spacer and the clock is a [bar item](../../library/bar/README.md): a service
publishes it under a service name starting `bar.`, and the shell draws what it reports. The shell
declares `bar.*`, opens each such name the system's manifests declare once it has started, and
follows it; an item is on the bar while its service says it is shown. A service that ends is
opened again, which starts it again, and its item leaves the bar only if it cannot be. The items
the system's services publish are listed in [library/bar/README.md](../../library/bar/README.md).

An installed application's item reaches the shell through the compositor, which the shell asks for
each one as it comes, and leaves the bar when the application closes it or ends; the shell draws it
by the rules in [items of applications](../../library/bar/README.md#items-of-applications). Its
menu's Hide from the Bar adds the application to the `system.panel.hidden` setting.

The items are in the order the `system.panel.items` setting lists them, then by name, and those
`system.panel.hidden` lists are left off; each names a service's item by the service and an
application's by the application as the Loader names it ([panel.json](panel.json)). The shell
follows both settings. Choosing a menu entry that copies writes its text to the clipboard from the
bar's window while the menu has focus, and one with a link opens it through the Open service.

An item's menu and slider are anchored popups centered below its icon, which close when they lose
focus. A slider has focus as it opens, so the arrow keys move it a step and Page Up and Down a page;
the pointer drags it or moves it to a press beside the thumb, and the wheel moves it a step. The
shell sends each move, one at a time and the latest once the last is answered, and ignores what it
hears from the item while its own moves are being sent, since those answers are behind the slider;
it reads the item again once sending stops. An item's dialog is the panel's, which the compositor
centers over the screen and frames, with its fields, a line saying what is happening or why the
last submission failed, its submitting button, the default, and Cancel. Closing a dialog empties
its fields, a secret one's included, and closing it after submitting leaves the item to finish what
it started. [items.h](items.h) draws them; its views are tested on the build machine.

## Notifications

An item that announces, as the brightness and volume do for their keys and the volume for
headphones' own controls, shows its notice in a
passive [HUD surface](../../services/windows.md#hud-surfaces) at the right under the bar: the
item's picture, a meter and its text, in the HUD's colors ([notice.h](notice.h)). It stays for
1.5 seconds after the last announcement, so a key held down keeps it up, following the level as the
item reports it. A slider or Settings changing the level announces nothing. Nothing tests this
automatically; it was checked on the screen under QEMU with the volume keys.

While a [toast](../../services/status.md#the-toast) is up, the notice is its last row.

A saved [screenshot](#screenshots) shows a notice as well, as long as a level's.

## Screenshots

Super+Alt+1 saves a picture of the screen, Super+Alt+2 of the focused window, and Super+Alt+3 of a
rectangle drawn with the pointer, which Escape or a click cancels. The compositor takes the picture
([what is in one](../../services/windows.md#screenshots)), and the Shell, the only program with
`windows:screenshots`, saves it and says so in a [notification](#notifications).

Pictures go to `~/Screenshots`, which is made for the first, or to the folder the
`system.screenshots.folder` setting names ([screenshots.json](screenshots.json)). Each is named for
the local date and time it was taken, as `Screenshot 2026-12-08 14.32.05.png`, with a number after
the time for another in the same second, so none replaces another. It is a PNG in the display's own
space, which it names, with alpha only where a picture of a window has some. Compressing it takes a
while, so a thread of its own does ([screenshots.cpp](screenshots.cpp)), and pictures taken one
after another are each saved.

The bar says when there is no window to take one of, when the screen cannot be pictured, and when
the file cannot be written. The suite's `useScreenshots` checks the names, the folder and that a saved
picture decodes to the one taken.

## Testing

`Shell --smoke` opens the panel, paints the bar, opens the launcher with "s" typed in it,
paints it, and exits. The test suite runs it: the bar's layout, the workspace and current window
buttons, the workspaces' drop targets, dragging a workspace's button onto another output's bar,
the items' views and the icon's hit testing are checked on the build machine, the
launcher's model by `launcher model`, and the HUD surface protocol by the suite's `useHud`, and this
covers them together.

`Shell --smoke-item <service> [entry]` opens the item's popup once it is on the bar and stops once
it is drawn, or with an entry of its menu, chooses that entry once it is enabled and stops once the
dialog it opens is drawn. The test suite runs `Shell --smoke-item bar.wireless other-network` with
the simulated radio, which waits for a scan to enable Other Network; see
[wireless testing](../../drivers/wireless.md#testing-under-qemu) for service and radio coverage.

## Terminal launches

`Terminal` opens a new terminal with zsh running in it. From an existing command
shell, `Terminal [--hold] [program [arguments...]]` can run another terminal program
instead. Each instance runs one program and owns its screen and a
[pseudoterminal](../../services/terminal.md#pseudoterminals), whose slave end it gives its child
as all three standard streams. It preserves arguments and environment, and waits for that child.
Child exit closes the window and supplies Terminal's exit status. With `--hold`, the window stays
open after the child exits, showing its status, until it is closed; keys then only move the view. A
child that exits with 0 closes it when it drew on a screen of its own and left nothing to read, or
when the Terminal's `keepOpen` [setting](../../services/terminal.md#settings) is off.
Closing the window terminates the immediate child and closes the master end, a hangup for
everything still holding the slave end; there is no process-group or recursive descendant
termination facility.

Only that child and the programs it passes the slave end on to write to the window.
A program started with no streams has no terminal (see
[standard streams](../../services/output.md#standard-streams)), so the Loader
starts a command-line program launched from the bar as `Terminal --hold program`, in
a window of its own rather than one already open. A command-line program is one that declares no use
of `windows`, or only `windows:automate`, which is for other programs' windows. See
[terminal behavior](../../services/terminal.md) for stream and foreground contracts.

## Compositor integration

`createWindow(role=panel)` claims one output's undecorated desktop panel, and the Shell opens a
bar on every output in use: first on the built-in display, or on the first output in use, then on
each other as `Compositor.outputs` reports it in use. A bar is kept once opened, since the
compositor hides a panel while its output is not in use and shows it again after. The bars are
alike, the first included: the Shell runs while any of them does, and a bar ending leaves the
others as they are. The compositor
reserves 29 logical units above tiled applications on that output: the bar's 22-unit controls
with 3 above and below, and the one-unit rule the shell draws along its bottom edge. A larger UI
font makes it taller by the growth the controls take ([type](../../library/ui/style.md#type)). On a
display with [a camera in it](../../services/windows.md#beside-a-camera), the bar is at least as tall
as the rows beside that, with what is at its left and at its right on either side.
Closing the panel releases the reservation.

Each bar shows the workspaces on its output, its shown one pressed, and tells the compositor where
they are, so a window dropped on one goes there. The current window is on the bar of the output
it is on (`Compositor.current`). The launcher, the guide to the keys, keyboard hints, and an item's
menu, slider or dialog open on the bar that was used to ask for them, the compositor's own events
reaching the current output's bar, and a notification on the current window's bar. When that bar
is hidden, as the built-in display's is behind a closed lid with another display in use, or has
ended, they go to the first bar still running on an output in use instead. The clock,
Quick Launch and the bar items are on every bar.

The panel uses the same frame leases and Skia drawing boundary as other clients.
Its geometry does not require CPU pixel mappings in the compositor protocol.
