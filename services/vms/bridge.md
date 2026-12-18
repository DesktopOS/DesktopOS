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
guest](../vms.md#saved-guests) resumes in another worker, and opens every window again. Popups are
not opened again.

A guest with a window open is in use: it is not [paused or saved](../vms.md#idle-guests) for being
idle. The connection alone does not count.

## Identity

The worker acts as [the Linux component](../../library/loader.md#linux), so the windows are those of
one application, Linux, whichever program opened them. It is given `windows` and `power.hold` for
them, and is otherwise [restricted](../vms.md#the-worker) as before.

## Windows

- **A toplevel** is a tiled window. One whose size is fixed floats at it. A program is told it is
  tiled on every side, so that it draws no shadow, and is asked to leave its frame to the host.
- **A toplevel with a parent** is a dialog of the parent's.
- **A popup** is a popup of the host's, beside the rectangle it is anchored to. One that does not
  take the keyboard, such as a tooltip, takes no input.
- **An X11 window** is one of these by its type, its transience and whether it is override-redirect.
  X11 has no scale, so on a scaled display its windows are drawn at 1 and enlarged.
- **Fullscreen** works from either side: a program may ask, and Super+Enter tells it.
- **Closing** a window, or stopping the computer, asks the program, which may first ask a person.

A program draws at the scale of its window's display. A picture drawn for a size the window no longer
has is not shown: the bridge waits for the program to draw the new one, up to 200 ms, after which it
shows what there is at the new size.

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
launched one running a command in Linux, as Terminal is in use when a command is typed in it.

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

A program that locks the pointer [captures](../windows.md#relative-pointer-capture) the host's, and
one that inhibits shortcuts captures [the keyboard](../windows.md#keyboard-capture). Cursors a
program names are the host's; one it draws is shown as it drew it.

## The clipboard and drags

What a program copies is read from it at once and put on the [host's clipboard](../clipboard.md), in
the forms that has: text, HTML, RTF, PNG, SVG and a list of addresses. What a password manager marks
as a password is kept as a secret. What the host's clipboard holds is offered to Linux while one of
its windows has the focus, and is read only when a program pastes. The primary selection, for a
middle click, stays in Linux.

A drag out of a program's window is a [drag](../windows.md#drag-and-drop) of the host's, with the
picture the program gives it, and a drag over one offers the program what it carries. What is dragged
between two of Linux's windows goes the same way. Something only its own program understands is
dragged as a form only Linux's windows take.

## Appearance

Linux's programs are told whether the host's color scheme is a dark one, by the luminance of its
window color, through the settings portal and as it changes.

## Limitations

- A process started by root in an environment cannot open X11 windows.
- There is no accessibility, and there are no input methods.
- The screen programs are told of is the first display as it was when the bridge connected.
- D-Bus services an environment installs are not started on demand: the message bus is one for all
  environments, and does not see their files.
