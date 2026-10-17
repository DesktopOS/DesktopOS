# Files

`Files` is the file manager: a window browsing one folder at a time, opened from the launcher or
run as `Files [folder]`. Without a folder it starts in `$HOME`, or `/Home` when that is unset; a
relative folder is taken from the working directory. It opens as a tiled window titled with the
folder's name.

The window is a [Browser](../../library/ui/files.md): Back, Forward and Up beside an address bar
showing the folder's path, the folder's contents in a table with Name, Size and Modified columns,
and a status line counting them. Each folder in the table has a triangle that shows its contents
beneath it. Its behavior, the sorting rules and the keys it answers are described there; this
program adds the window, its menus, the settings, and cutting, copying, pasting and deleting
files, which [Cut, copy, paste and delete](../../library/ui/files.md#cut-copy-paste-and-delete)
describes.

The columns' widths, once a divider has been dragged, are kept in `/User/State/Files/Columns.json`
for every Files window, by column key, and read as a window opens.

The window's menu, from the caption icon or Super+M, has Back, Forward, Up and Refresh with their
shortcuts, and Show Hidden Files or Hide Hidden Files, which saves `system.files.showHidden` for
every Files window and file dialog. The Settings window shows the same setting under Files.

Opening a file says in the status line that no application opens it, since there are no file
associations yet. See the [limitations](../../library/ui/files.md#limitations).

`Files --smoke` lists its starting folder, presents a frame and exits, failing if the folder could
not be listed; the target window tests run it through the Loader.
