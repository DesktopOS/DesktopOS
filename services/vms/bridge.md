# Windows of Linux's programs

A graphical program in the [Linux guest](../vms.md) opens its windows on the host's desktop, tiled,
tabbed and framed as any other. In Linux, the *window bridge* is a Wayland compositor without a
screen. Each window a program opens there, the worker opens here, as a window of its own
([worker/bridge.cpp](worker/bridge.cpp)). It draws what the bridge sends, and tells it what a person
does in the window.

The bridge is the [linux-windows] port, in the Linux component's image. It is built on wlroots, and
runs Xwayland for X11 programs. The agent starts it when a program first connects to its sockets
([the session][linux]), and it ends once nothing has used it for a while. Wayland is spoken only in
Linux: the host knows its own [window protocol](../windows.md), and nothing of Wayland's or X11's.

[linux-windows]: https://github.com/desktopos/DesktopOS-Ports/blob/master/linux-windows/README.md
[linux]: https://github.com/desktopos/DesktopOS-Ports/blob/master/linux/README.md

## The connection

The bridge connects to port 1028 of the host's, and the worker and it exchange the messages of
[vms/bridge.h](../../user-include/vms/bridge.h), which is in the SDK the port is built with and
describes each. The worker takes the connection once the agent has said Hello, on a channel from the
thread that moves sockets' bytes to its main thread. What Linux sends is checked as any caller's is:
a message that makes no sense ends the connection, and closes its windows.

The bridge connects again whenever its connection ends, as it does when a [saved
guest](../vms.md#saved-guests) resumes in another worker, and opens every window again, which then
[come back](#windows-that-come-back) to their places. Popups are not opened again.

A guest with a window open or a [tray icon](#tray-icons) on the bar is in use: it is not [paused or
saved](../vms.md#idle-guests) for being idle. The connection alone does not count.

## Identity

The worker acts as [the Linux component](../../library/loader.md#linux), so the windows are those of
one application, Linux, whichever program opened them. Beside `windows` and `power.hold`, it is
given `windows:interrupt` for [notifications](#notifications), `windows:bar` for [tray
icons](#tray-icons), and `open` and `open:entries` for [applications](#applications) and [links and
files](#links-and-files), and is otherwise [restricted](../vms.md#the-worker).

A window is named by its title, and has the name and icon of the [application](#applications) it is
of, where that has an entry: the one whose desktop file, `StartupWMClass` or program has the name
the program gives the window (Wayland's app ID, or X11's class). One without an entry has Linux's
name and icon, and [goes back](../windows.md#where-windows-go-back-to) where others of that name
were.

## Windows

- **A toplevel** is a tiled window. One whose size is fixed floats at it. A program is told it is
  tiled on every side, so that it draws no shadow, and is asked to leave its frame to the host.
- **A toplevel with a parent** is a dialog of the parent's.
- **A popup** is a popup of the host's, beside the rectangle it is anchored to. One that does not
  take the keyboard, such as a tooltip, takes no input.
- **An X11 window** is one of these by its type, its transience and whether it is override-redirect.
  X11 has no scale, so on a scaled display its windows are drawn at 1 and enlarged, but for those
  that [cover the display](#x11-programs-that-cover-the-display). Every toplevel is at the top left
  of X's screen, and a popup's place there is taken as one in its window. A menu beside an open one
  of the same window is its submenu, which opens on the menu's other side where the display has no
  room, and X is told where each popup went.
- **Fullscreen** works from either side: a program may ask, and Super+Enter tells it. One that asks as
  it opens gets it even where the host [remembers](../windows.md#where-windows-go-back-to) its last
  window in a tile, as it does a game that leaves fullscreen before it ends.
- **Closing** a window asks the program, which may first ask a person.

A program draws at the scale of its window's display. A picture drawn for a size the window no longer
has is not shown: the bridge waits for the program to draw the new one, up to 200 ms, after which it
shows what there is at the new size.

### X11 programs that cover the display

An X11 program that asks to cover the display, as a game or a video player does, draws each of its
pixels, whatever the display's scale. X's screen is the display's size in pixels, so a game finds
that resolution, and the lower ones X offers with it.

- **Which windows.** Those whose own program has asked, for as long as they cover the display. One
  that a person covers it with, by Super+Enter, is enlarged as it was in its tile, so that its text
  stays the size it was, unless its program has asked before.
- **Cursors and popups** of such a window are in pixels as it is, and so is the pointer's position.
  What a program draws at a fixed number of pixels is small on a dense display.
- **A lower resolution** that the program sets, as a game's settings do, is that of its window, which
  X enlarges to the display. Only that program sees it, and only for windows it made before it set it:
  one made after is the display's size.
- **On another display** than the one X's screen was, X's screen becomes that display as the window
  covers it.

### Pictures

- **Without a GPU** for Linux's programs, the bridge draws windows on the processor. A picture's
  pixels cross the connection, only where they changed, and the worker copies them into the window's
  buffers.
- **On [the GPU](../vms.md#the-gpu)**, the bridge draws windows with OpenGL, and the worker attaches the
  memory it drew in to the host's window ([`Window.attach`](../windows.md#buffers-drawn-on-a-gpu)), so
  nothing is copied. Where a program's own buffer is all there is in a window, that buffer is
  attached, and the bridge draws nothing. The bridge shows a buffer once the GPU has finished drawing
  it. What the compositor does not take, as when it composes on the processor, the bridge reads back
  and sends as pixels.

The worker says which it is as the bridge connects, by the layouts of GPU memory the display shows
(`WELCOME`). The bridge chooses how to draw once, as it starts. When the GPU is reset, it draws every
window again.

### Focus

A window a program opens while one of Linux's has the focus takes it, as on the host. While none
has, the worker asks VmManager (`VmHost.forward`), which lets the window come forward
([`Compositor.allowActivation`](../windows.md#activation)) where a person is using a program that
launched one running a command in Linux, as Terminal is in use when a command is typed in it. An
application opened from the launcher or with a file may come forward as the host's own may.

A popup of the host's takes the keyboard, and Linux is not told: its window keeps the focus there,
and gives the popup the keys itself. Chromium closes a menu whose window loses the focus.

A program that is running already asks for its window to come forward (`ACTIVATE`), as when a second
start of it hands over a file, and the compositor decides by the same rule. Every program has the
bridge's standing token for that in `XDG_ACTIVATION_TOKEN`, and in `DESKTOP_STARTUP_ID` for GTK 3.

## Windows that come back

After the computer restarts, Linux's windows [come back](../restore.md) as the host's do, asleep in
their places, and the guest resumes as the first of them is shown.

As the computer stops, no program is asked to close its windows: the guest is
[saved](../vms.md#as-the-computer-stops) with them open. A window's restore id is made of a number the
bridge draws at random as it starts, which it tells each worker (`HELLO`), and the window's own number,
so it is the same in the worker the guest resumes in. There the bridge asks for every window again, then
says that it has (`ASKED`), and each takes the place of the one asleep under its id. All of the guest's
windows come back at once, since its programs do, though only one was shown.

To wake a window, the Open service asks VmManager (`VmManager.restore`), which starts the guest and
asks its worker whether the window is open there (`VmGuest.returns`). Where it is not, because an update
[discarded the saved guest](../vms.md#as-the-computer-stops) or the computer lost its power, the window's
application is opened afresh, and its first window takes the sleeping one's place. A window whose
program has no [entry](#applications), and one of an [isolated guest](../vms.md#isolated-guests) or a
[Linux tool](../vms.md#linux-tools), then cannot be opened, and says so.

With **Reopen windows** turned off, each program is asked to close its windows as the computer stops.

## Applications

The launcher lists Linux's graphical applications with the host's. The agent reads the desktop
entries in `/usr/share/applications` and `/usr/local/share/applications` of every
[environment](../vms.md#environments) and in the user's `~/.local/share/applications`, with their
icons, and tells the worker of them as it connects and when they change
([Application](agent.md#applications)). The worker has the Open service
[keep an entry](../open.md#kept-entries) for each, of the Linux component's, and forget those that
are gone ([worker/applications.cpp](worker/applications.cpp)). The entries stay while no guest runs.

- **Which.** Up to 64, but for those an entry hides (`NoDisplay`, `Hidden`), those for other
  desktops, those that run in a terminal and those whose program is not there. One of the user's own
  opens in the first environment that has its program.
- **Names.** An application with the name of one of the system's is listed with " (Linux)" after its
  own.
- **Opening one** has the Open service ask VmManager (`VmManager.open`), which starts Linux if it
  must and has the agent start the application, with no terminal and as no command's child. It
  counts as a command until it ends, so the guest is in use, and its windows come forward as the
  opener's would. The last of what it wrote to standard error is logged if it fails.
- **Files and addresses.** An entry's `MimeType` is what it opens, so Linux's applications are among
  the host's [handlers](../open.md#handlers). Before one opens a file, the file's folder is
  [shared](../vms.md#shared-folders) as the folder a command runs in is, asking if it is not yet. A
  file in `/Volumes/Linux` is opened at its path in Linux.

Packages bring applications nobody asked for, such as `xterm`'s UXTerm. A person
[hides](../../apps/shell/launcher.md#hidden-applications) one from the launcher, and it stays hidden
however often its entry is kept again.

## Notifications

The bridge is the notification server of Linux's programs (`org.freedesktop.Notifications` on their
message bus), for `notify-send`, Electron, GTK, Qt and the rest. It shows no list of notifications:
what a program's are about is the [status](../status.md) of its window, or of its [tray
icon](#tray-icons) while it has none, which the bridge sends as `STATUS`, and the worker sets.

| Notifications | Status |
| --- | --- |
| Any not looked at | New, with the newest one's title and how many others there are |
| One marked critical, or in the category `call.incoming` | Time-critical, with its title, its text and its first three buttons, until its program withdraws it or a person answers it |

- **Which window.** The one used last of the program that sent it, which the bridge finds by its
  process, or by the nearest one that started that process, as a script's `notify-send` is of the
  program that ran the script. Failing those, the window has the name the notification gives as its
  desktop entry or its application. A program's tray icon is found the same way, and what it shows
  moves to the first window the program opens. One from a program with neither is closed at once as
  expired, since there is nowhere for it to show.
- **Choosing the status** is a click on its notification: the program hears that its default action
  was invoked, with the token its window comes forward with. A button of a toast invokes its own.
  Both close the notification, unless it is `resident`.
- **Looking at the window**, or opening the icon's menu, closes its notifications, except one that
  interrupts, and one sent while the window has the focus closes at once. The program hears that a
  person dismissed them.
- **How long one lasts** is not the program's to say, since the status is there until it is seen. One
  marked `transient`, as a change of song is, goes after the time it gives, or 5 seconds.
- **Interrupting** can be [turned off](../status.md#who-may-interrupt) for each application that has a
  [launch entry](#applications), and for the others together, as Linux.

The pictures and sounds of notifications are not used. GTK would send its own through the portal, which
has no `Notification` here, so the agent has it use the server (`GNOTIFICATION_BACKEND`).

## Tray icons

The bridge is also where Linux's programs put their tray icons, the
[StatusNotifierWatcher](https://www.freedesktop.org/wiki/Specifications/StatusNotifierItem) of their
message bus. Each is an [application's item](../../library/bar/README.md#items-of-applications) on
the bar, which the worker publishes ([worker/tray.cpp](worker/tray.cpp)) from what the bridge sends
as `TRAY` and `TRAY_MENU`, so a program that closes its window and goes on in its tray icon is still
there, and Linux with it.

- **Whose it is.** The item is of the application with a [launch entry](#applications) that the
  program's window, its icon's name, its program or the script it runs is known by, and is otherwise
  Linux's. Its menu is headed with that application's name, and Hide from the Bar hides the icons of
  that application.
- **Its picture** is the one the program draws, or the application's icon where the program only
  names one.
- **Pressing it** opens its menu, which the program serves as `com.canonical.dbusmenu`, with its
  submenus, check marks and choices. One without a menu is activated. After either, the program may
  bring a window forward.
- **Its status** is that of the program's [notifications](#notifications) while it has no window. An
  icon that asks for attention is New then too, until its menu is opened.
- **One that is passive** is not on the bar.

## Links and files

[worker/exchange.cpp](worker/exchange.cpp) passes links and files between Linux's programs and the
host's. Both have the [shared folders](../vms.md#shared-folders), at the same paths, and the user's
home in Linux, `/home/<name>` there and [`/Volumes/Linux`](../vms.md#linux-files-on-the-host) here.
What a person gives Linux from elsewhere is under `/run/desktop/host`, where Linux has the folders
above those shared. [places.h](worker/places.h) puts one side's path for a file in place of the
other's.

- **Links.** An address, file or folder a program opens with `xdg-open`, `$BROWSER` or the portal is
  opened by the host's program for it, as one a program of the host's opens is. Where the host has
  none, or does not have the file, the environment's own `/usr/bin/xdg-open` opens it, if it has
  one.
- **File dialogs.** A program that asks the portal for a file dialog, as Electron's and GTK's do,
  gets the host's, over its window, or in one of its own if the program has none. What a person
  chooses that no shared folder holds is shared with Linux by itself: a file to open, to read; one
  to save as, to change; a folder, to change.
- **Copied and dragged files.** A list of files is given to each side with its own paths, and the
  host's programs take a list from Linux as files where they have every one. Files copied on the
  host are offered to Linux as such a list. Files a drag drops on a window of Linux's are shared as
  those chosen are, to change where the host's program may. Pasting shares nothing: a program is
  given the paths of files no shared folder holds, and does not find them there.

What is shared by itself is until the guest stops or is saved, up to 256 at once. Its folder holds
nothing else in Linux, and takes no other name.

## Input

Keys are sent by their place on the keyboard, and Linux's layout is the US one. The host's
[commands](../windows.md#window-commands), which have Super, reach a program as its own chords:

| Host | Linux |
| --- | --- |
| Super+C | Control+Insert |
| Super+X | Shift+Delete |
| Super+V | Shift+Insert |
| Super+A | Control+A |
| Super+Comma | Control+Comma |
| Super with another key the host leaves to programs | Control with that key |

The chords for copying are the older ones because a terminal in Linux takes Control+C for its own.

The pointer's position is its pixel in the window, which a Wayland program on a scaled display is
given as a fraction of a unit.

A wheel's click is one in Linux too. Fingers on a touchpad scroll by a distance, which each of Linux's
toolkits multiplies by a factor of its own, whatever the display's scale. The bridge sends a distance
between them: where the host's own programs move 40 units, Chromium's and Electron's move about 60,
GTK 3's and Qt's 30 to 40, Firefox 20 and GTK 4's 12. The host does the coasting after a flick, so
the bridge tells a program that the fingers stopped only a quarter of a second after the last
movement, when the program no longer coasts on by itself.

[Text no key typed](../windows.md#inserted-text), such as an emoji, goes to a Wayland program as an
input method's would, by text-input-v3, once it says that the field a person is in takes text. Where
none does within a tenth of a second, and in any X11 program, it is pasted: the bridge copies and
selects it in Linux, sends Shift+Insert, and puts back what was copied and selected half a second
after the program read it, or two seconds later where none did. The host's clipboard and its history
have no part in it. A Linux program that pastes within that time pastes the text too. Text that comes
before the last has gone in goes in with it.

Such a program also says by text-input-v3 where its caret is, which the bridge passes on as CARET, for
the host to open its emoji picker beside ([the caret](../windows.md#the-caret)). X11 programs, and
Wayland's that take no text from an input method, say nothing of theirs.

A program that locks the pointer [captures](../windows.md#relative-pointer-capture) the host's, and
one that inhibits shortcuts captures [the keyboard](../windows.md#keyboard-capture). Cursors a
program names are the host's; one it draws is shown as it drew it.

## The clipboard and drags

What a program copies is read from it at once and put on the [host's clipboard](../clipboard.md), in
the forms that has: text, HTML, RTF, PNG, SVG and a list of addresses. What a password manager marks
as a password is kept as a secret. What the host's clipboard holds is offered to Linux as one of its
windows gets the focus, before the program hears that it has, and as it changes while one has. It is
read only when a program pastes. `wl-paste` and `wl-copy` show a window for the moment they run, as
only a window with the focus may use the clipboard. The primary selection, for a middle click, stays
in Linux.

A drag out of a program's window is a [drag](../windows.md#drag-and-drop) of the host's, with the
picture the program gives it, and a drag over one offers the program what it carries. What is dragged
between two of Linux's windows goes the same way. Something only its own program understands is
dragged as a form only Linux's windows take.

## Appearance

Linux's programs are told whether the host's color scheme is a dark one, by the luminance of its
window color, through the settings portal and as it changes. The portal also names GTK's theme,
Adwaita or Adwaita-dark, for the programs that know of no scheme. GTK 3 has no theme by the second
name, so the agent writes one that is its own dark style and has `XDG_DATA_DIRS` find it.

The portal also names the fonts [Appearance](../../library/ui/style.md#type) gives window text and
terminal text, as GTK's `font-name` and `monospace-font-name`, in points: 13 units is 9.75 points.
It asks for grayscale antialiasing and slight hinting at a text scale of 1. GTK under Wayland takes
these from the portal alone, and draws without antialiasing where it is not told to. Chromium's
window text follows GTK's. The fonts themselves are the [desktop's](../vms.md#fonts).

## Limitations

- A process started by root in an environment cannot open X11 windows.
- There is no accessibility, and there are no input methods of Linux's.
- Once text is [pasted](#input) for a program, what an X11 program had copied is offered again only
  in the forms the host's clipboard has, and what one had selected is no longer selected.
- A file dialog chooses one file, where a program asks for several.
- A program that saves through a temporary file beside the one chosen cannot outside a shared
  folder.
- Programs that draw their own file dialogs, as X11's do, show Linux's files.
- X11's programs are not told of the color scheme.
- An icon that is an XPM image is not shown.
- Applications that run in a terminal are not in the launcher.
- The screen programs are told of is the first display as it was when the bridge connected, until an
  X11 program [covers another](#x11-programs-that-cover-the-display).
- An X11 program in a tile, a game among them, is enlarged on a scaled display.
- A tray icon given by name does not show the picture of that name, and one put in X11's system tray
  is not shown.
- A sandboxed program that notifies through a portal, as Flatpak's do, is not heard.
- D-Bus services an environment installs are not started on demand: the message bus is one for all
  environments, and does not see their files.
