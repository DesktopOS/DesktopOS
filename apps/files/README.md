# Files

`Files` is the file manager: a window browsing one folder at a time, opened from the launcher, run
as `Files [folder]`, or opened for a folder, as the [Open service](../../services/open.md#handlers)
opens Files for `inode/directory`. Without a folder it starts in `$HOME`, or `/Home` when that is
unset; a relative folder is taken from the working directory, and a file it is opened for is shown
selected in its folder. It opens as a tiled window titled with the folder's name.

The window is a [Browser](../../library/ui/files.md): Back, Forward and Up beside an address bar
showing the folder's path, the folder's contents in a table with Name, Size and Modified columns,
and a status line counting them. Each folder in the table has a triangle that shows its contents
beneath it. Its behavior, the sorting rules and the keys it answers are described there; this
program adds the window, its menus, the settings, and cutting, copying, pasting and deleting
files, which [Cut, copy, paste and delete](../../library/ui/files.md#cut-copy-paste-and-delete)
describes, and dragging files to move them, or with Control held to copy them, into a folder in
the same window or another, which
[Dragging and dropping](../../library/ui/files.md#dragging-and-dropping) describes.

The columns' widths, once a divider has been dragged, are kept in `/User/State/Files/Columns.json`
for every Files window, by column key, and read as a window opens.

The window's menu, from the caption icon or Super+M, has Back, Forward, Up and Refresh with their
shortcuts, and Show Hidden Files or Hide Hidden Files, which saves `system.files.showHidden` for
every Files window and file dialog. The Settings window shows the same setting under Files.

Opening a file, by double-clicking it, pressing Enter on it or choosing **Open** from the table's
context menu, asks the Open service to open it with the application chosen for its type
(`Open.files`), and gives the file to write where this window may write it. The status line says
when no application opens it. **Open With…** in the context menu lists the applications that do
(`Open.handlers`), in a dialog of the window naming the file's type, with the one it would open with
selected, and **Always use it for this type of file** keeps the one chosen as the person's choice
for that type in `system.opening` (see
[choosing an application](../../services/open.md#choosing-an-application)). **Open** on a folder
shows it. Super+O in the address bar [plumbs](../../services/open.md#plumbing) its text, or what is
selected in it, a relative path taken from the folder shown, and the status line says when nothing
opens it.

`Files --smoke` lists its starting folder, presents a frame and exits, failing if the folder could
not be listed; the target window tests run it through the Loader.
