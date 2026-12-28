# Session restore

A window outlives the program behind it. When the computer restarts or is shut down, its windows come
back where they were, **asleep**: each is still a tab or a tile with its title and icon, can be moved,
resized and closed, and has no program running. Its program is started as the window is first shown,
and takes the window up again. Nothing a person does not look at is started. The windows of a program
that crashes [fall asleep](#after-a-crash) where they are.

What makes a window come back is in three parts, each kept by what knows it:

| Part | Kept by | In |
|---|---|---|
| Where it was: its workspace, stack, tile or floating area, title | The compositor, with [the workspaces](windows.md#keeping-workspaces) | `/User/State/Compositor/Workspaces.json` |
| What was open in it: its [restore record](#restore-records) | The [Policy service](policy.md) | `/User/State/Policy/Windows.json` |
| How it was left: a [draft](../library/settings.md#drafts) of unsaved text and the like | The program | Its folder of `/User/State` |

The system never works out from outside what a program was doing: a program that says nothing of a
window comes back only as an application to open afresh.

## Restore records

A program says how it comes back to a window with `Window.setRestore`
([window.capnp](compositor/window.capnp)), again each time that changes, and the compositor passes the
record to the Policy service half a second after the first change not yet passed on. The record is
[restore.capnp](../library/window/restore.capnp), and as plain values, with the rules for what one may
hold, [`<window/restore.h>`](../user-include/window/restore.h):

- An **id** the program chose for the window, unique among its own.
- **Arguments** for the program.
- The **files** open in it, each with a line and column, or a **URL**.

A program built with the toolkit calls `ui::WindowHost::setRestore`, and one without
`window::Window::setRestore`. Either makes up an id for a record that has none. A program that keeps
something of its own for a window, such as a draft, uses that id for both, so what it finds at the next
start is that window's. `Window.setRestore` answers whether the record was kept, and `Window.asleep`
lists the ids of the program's sleeping windows, so that a program can let go of what it kept for
windows that are no more.

The compositor keeps a record only from a program that was [opened as itself](open.md): one started by
another program, such as a command run in a Terminal, has its record ignored, since opening it as
itself would give it other access than it had. It keeps the record with the program the Loader says the
connection is of, so a program can neither write nor name another's. A record is dropped when its
window closes, and records with no window left in the saved arrangement are dropped as the compositor
restores it.

## Waking a window

1. As `/User` appears, the compositor reads the arrangement and makes each window in it, asleep. It
   draws the frame and title, and a blank content.
2. `Compositor.asleep` lists the sleeping windows to the Shell, saying which are on screen.
3. For each of those the Shell draws what the window says
   ([asleep.cpp](../apps/shell/asleep.cpp)) through `Compositor.drawAsleep`, a channel to the window's
   content, and asks the Open service for its program with `Open.restore`, naming only the application
   and the window's id.
4. The Open service asks the Policy service for the record and opens the application with what it holds,
   as itself. A [single instance](open.md#single-instances) that is running is handed the opening
   instead. However one is started, its first opening lists all its windows that are asleep
   (`open::Opening::asleep`), for an application that opens them together. For a window of Linux's
   the Open service asks VmManager, which [resumes the guest](vms/bridge.md#windows-that-come-back).
5. The program opens a window with the id its opening carries (`open::Opening::restore`). The compositor
   gives it the sleeping window: the same tab, area and focus. What the Shell drew stays until the
   program's first frame. The window library does this by itself for the first ordinary window of a
   program started to come back to one (`open::restoring`).

A window waits for a person to press **Open** in it rather than starting its program as it is shown when:

- its program keeps no record for it, so a game does not start by itself;
- the computer restarted again within a minute of restoring the windows. Whatever program made it do
  so is not started into the same again;
- its program crashed while the window was on screen, or less than a minute after coming back to it.

An application that has been uninstalled leaves a window that says so. A program that ends, or has not
opened its window within thirty seconds, leaves the window saying it could not be opened, with Open to
try again. A window of Linux's that [nothing there can open again](vms/bridge.md#windows-that-come-back)
says that it was not kept.

A program says that a window is not to come back with `Window::forgetRestore`, as Chromium does of a
private window. Its title is not saved then. A window with no record is saved only where its program is
an application in the [catalog](open.md) opened as itself, and only when it is tiled as that
application's ([where windows go back to](windows.md#where-windows-go-back-to)); a dialog, a drawer and
a window that asked to float are not.

Closing a window, awake or asleep, is for good. Reset Arrangement closes the sleeping windows of its
workspace.

**Reopen windows** in Settings (`system.windows`, `restore`) turns all of it off: the workspaces come
back empty. It is read as the windows would be restored.

## After a crash

The [crash reporter](crashreporter.md) tells the compositor of a program that crashed before its process
ends (`Compositor.programCrashed`, which needs `windows:crashes`). Each of the program's windows that
would come back after a restart falls asleep where it is, a fullscreen one in its frame again, and the
others close. One that was on screen says that the program quit unexpectedly, with **Open**, and with
**Details…** for as long as the crash is on [the bar](crashreporter.md#on-the-desktop). Open takes the
crash off the bar, and ends a program held for a debugger before it opens another. A window that was
hidden wakes as it is next shown.

What a program kept for the window brings it back as after a restart: a record and a draft are written
as things change, not as the program ends.

The windows of a program that ends any other way close with it, whether it ends itself, is ended by a
person, or is ended by the kernel [for want of memory](../kernel/memory/memory.md#reclamation).

## What a record cannot do

- **Open anything but its own application.** The Shell names an application and an id; what is opened
  with comes from what that application itself kept.
- **Gain access.** A restored program is opened as itself, with its approvals read afresh. Of the files
  in its record it is given again only those on its [recent documents](open.md#recent-documents), as each
  was given before. Another is named to it all the same, and it says that it cannot read it.
- **Be asked for by another program.** `Open.restore` needs `open:restore`, and listing, drawing and
  closing sleeping windows `windows:desktop`; only the Shell has them. Records are written through
  `policy:windows`, which only the compositor has, and only the crash reporter has `windows:crashes`,
  so no program can put another's windows to sleep.

## What the applications keep

| Application | Record | Beside it |
|---|---|---|
| Files | The folder shown | |
| Viewer | The files and folders it was given, up to 16, which of them it shows, and a document's page | |
| Editor | The file, with the caret's line and column | A [draft](../apps/editor/README.md#unsaved-changes) of what is not saved, under the window's id |
| Settings | The page shown | |
| Activity | The page shown | |
| Chromium | An id alone | Chromium's own last session of the profile |
| Linux's programs | An id alone | The [saved guest](vms/bridge.md#windows-that-come-back), with the programs running in it |
| Terminal | Its sandbox profile, and a file it was opened with | A [draft](terminal.md#after-a-restart) of its scrollback, directory and running command, under the window's id |

## Testing

The suite's `crashedWindows` opens a program that crashes with a window that comes back and one that
does not, and checks that the first is listed asleep with its crash and the second goes; then a program
that comes back to the window, whose identifier has to stay, that the window keeps the focus through a
lock, and that closing it is for good.
`linuxRestarted` checks [Linux's windows](vms/bridge.md#windows-that-come-back) across a restart. What
the arrangement and the records hold is tested on the build machine, as `workspaces` and `policy
restore records`.
