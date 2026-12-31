# Files

`Files` is the file manager: a window browsing folders, opened from the launcher, run
as `Files [folder]`, or opened for a folder, as the [Open service](../../services/open.md#handlers)
opens Files for `inode/directory`. Without a folder it starts in `$HOME`, or `/Home` when that is
unset; a relative folder is taken from the working directory, and a file it is opened for is shown
selected in its folder. It opens as a tiled window titled with the folder's name.

The window is a [Browser](../../library/ui/files.md): Back, Forward and Up beside [an address
bar](../../library/ui/files.md#the-address-bar) showing the folder's path as parts to press, a button
for each of the [views](../../library/ui/files.md#views), [the sidebar](#the-sidebar) left of the
folder's contents, and a status line counting them. The contents are shown as icons, as a table of
details with a triangle on each folder that shows its contents beneath it, or as columns, one for
each folder from the root to the one shown. Its behavior, the sorting rules and the keys it answers are described there; this
program adds the window, its menus, the settings, a [preview](../../library/ui/files.md#previews) of
the selected entry, [what is known of it](../../library/ui/files.md#info), selecting several entries ([selecting](../../library/ui/files.md#selecting)),
[searching](../../library/ui/files.md#searching) the folders below the one shown,
and cutting, copying, pasting, deleting and renaming files and making folders, which
[Cut, copy, paste and delete](../../library/ui/files.md#cut-copy-paste-and-delete) and
[New folders and renaming](../../library/ui/files.md#new-folders-and-renaming) describe, and dragging files to move them, or with Control held to copy them, into a folder in
the same window or another, which
[Dragging and dropping](../../library/ui/files.md#dragging-and-dropping) describes. A paste or
delete that takes more than a couple of seconds shows its progress in a notice under the table,
where what failed is listed too, and closing the window meanwhile asks first
([progress and errors](../../library/ui/files.md#progress-and-errors)).

How the window is laid out is the same for every folder, kept in the program's
[state](../../library/settings.md#program-state) as it changes and read as a window opens: the view
last chosen, details at first, how wide the column view's columns are and how large the icons are in
`/User/State/Files/View.json`, the widths of the details' columns, by column key, in `Columns.json`
once a divider has been dragged,
the column the entries are sorted by and which way in `Sort.json`, and the sidebar's width in
`Sidebar.json`. After a restart each window
[comes back](../../services/restore.md) with the folder it showed.

## The sidebar

The sidebar ([sidebar.h](sidebar.h)) lists the folders a person keeps as **Favorites**, at first
`/Home`, `/` and `/User`, then the **Volumes** mounted under `/Volumes`, by name, a share drawn
as a network drive and any other as a disk, and then [the **Trash**](#the-trash). A click on one shows
it and gives the table the keyboard. In the list, Up and Down move the selection and Enter shows the one selected. The folder
shown is the one selected, where it is in the list. The splitter beside the sidebar makes it wider or
narrower, and in a narrow window it gives way to the table.

- **Moving and copying files.** Files dragged onto a favorite or a volume, from this window or another,
  are moved into it, or with Control held copied, as they are when
  [dropped on a folder](../../library/ui/files.md#dragging-and-dropping) in the table. Files dragged
  onto the Trash are deleted, as Delete deletes them.
- **Adding.** Folders dragged between two favorites are added where the line shows, and those dragged
  below the list after the last. They stay where they are on the volume. A folder held over the place
  it is in already is added beside it.
  **Add to Favorites** in the table's context menu adds the folders selected after the last
  favorite, and with nothing selected **Add This Folder to Favorites** adds the folder shown. A
  volume's context menu in the sidebar has it too. Only folders can be favorites.
- **Removing.** **Remove from Favorites** in a favorite's context menu, and in the table's when every
  folder selected is a favorite.
- **Reordering.** A favorite dragged within the list goes where the line shows. It carries only its place
  in the list, so dropped anywhere else it does nothing.
- **Opening in a tab.** A middle click on a favorite or a volume, or **Open in New Tab** in its context
  menu, opens it in [another tab](#opening-files).

A favorite is a path. It stays when its folder is moved, renamed or on a volume that is not there,
and the status line says so when it is clicked. The favorites are the setting `apps.files.favorites`
([settings.json](settings.json)), a list of paths that every Files window follows.

The volumes are the namespace's mounts (`Vfs.mounts`) directly under `/Volumes`, learned as the
window opens and again whenever a name in `/Volumes` changes ([volumes.h](volumes.h)).
**Disconnect** in a share's context menu disconnects it ([Shares](#shares)), and **Eject** in a USB
disk's [ejects it](#ejecting-a-disk).

### Ejecting a disk

**Eject**, in the window's menu and in the context menu of a USB disk's volume in the sidebar or in
`/Volumes`, writes everything back to the disk and unmounts all of its volumes
([`Vfs.eject`](../../services/storage.md#ejecting-a-disk)). A notice under the folder says when the
disk can be removed, and stays until it is closed. The volumes are mounted again when the disk is
next plugged in. A window showing one of them leaves it for `/Volumes`.

Where a file on the disk is still being written, a question names it first, since ejecting leaves it
incomplete. When something cannot be written back, the notice says so and the volume stays mounted.
The disk holding the running system or the user volume has no Eject.

## Thumbnails

As icons, a picture, a PDF, and a document or book that carries a picture of itself are shown as a
small picture of what they hold ([thumbnails.h](thumbnails.h)). **Larger Icons** and **Smaller
Icons**, or the wheel with Control held, take the icons through 32, 64, 96 and 128 units, for every
folder.

Only what is in view is made, in order, by up to four helpers at a time, each
[Previewer](../../library/ui/files.md#decoding-pictures-and-reading-text) restricted to the one file.
Scrolling past a file stops what is being made of it. A file no thumbnail can be made of shows the
page every file does, and is not tried again until it changes or the window has let go of it. Files
reads none of these files itself.

Each window keeps up to 64 MB of thumbnails in memory. On disk they are WebP files of at most 256
pixels a side in `/User/State/Files/Thumbnails`, which every window shares
([thumbnailstore.h](thumbnailstore.h)). Files decodes only those, which it wrote. Each is named for its
file's volume, its number there, its length and its modified time, so a file that is renamed or
moved on its volume keeps its thumbnail and one that is edited gets another. The folder is a cache:
deleting it loses nothing.

- **Which are kept.** Those of files on the user volume and on SMB shares. For any other volume, such
  as a USB disk, they stay in memory.
- **How much.** 256 MB, or a hundredth of the user volume where that is less. Past that, those shown
  longest ago go until three quarters is left. While less than a twentieth of the volume is free, no more are
  written.
- **How long.** 30 days after a thumbnail was last shown. A file deleted for good in Files takes its
  thumbnail with it, also as the Trash is emptied.

## The Trash

**Trash** in the sidebar and the window's menu shows what is in [the
Trash](../../library/ui/files.md#the-trash) of every volume in place of a folder
([trashview.h](trashview.h)): each item's name, the folder it was in, its size and when it was
deleted, the last deleted first until a header sorts them otherwise. The status line says how many
there are and how much they hold, once the folders among them have been measured, on a thread of its
own. The list follows what other windows and programs do to the Trash. Back, or anything in the
sidebar, leaves it.

- **Put Back** moves the items selected to where they were, making the folder they were in if it has
  gone. One whose name something else has by now stays in the Trash, and the notice says so.
- **Delete…** asks whether to delete the items selected for good.
- **Empty Trash…** asks whether to delete everything listed for good.

Once the items selected have gone, the one in the next row is selected, as in a folder.

Undo and Redo work as they do in a folder, so putting back is undone by deleting again.

## Commands

The window's [commands](../../library/ui/commands.md), which its menu, from the caption icon or
Super+M, lists in this order and its keys run:

| Command | Id | Keys | |
|---|---|---|---|
| Back, Forward, Up | `back`, `forward`, `up` | Super+[, Super+], Alt+Up | The browser's ([files.md](../../library/ui/files.md#browsing)), enabled while it can go there |
| Refresh | `refresh` | F5 | List the folder again |
| Search | `search` | Super+F | Open the field that [finds files](../../library/ui/files.md#searching) by name in the folder shown and below it |
| Search Contents | `search-contents` | | While the field is open, also find the text files that hold what is typed; checked while on |
| Show in Folder | `locate` | Super+R | Go to the folder that the one entry selected was found in |
| Sort By | `sort-name`, `sort-size`, `sort-type`, `sort-modified`, `sort-descending` | | A submenu of what entries are sorted by, for every folder. Choosing the one in use, or Descending, turns the order around |
| View as Icons, View as Details, View as Columns | `view-icons`, `view-details`, `view-columns` | Ctrl+1, Ctrl+2, Ctrl+3 | Show folders so, in this window and those opened after; the one chosen is checked. Disabled while something is sought, which is shown as details |
| Larger Icons, Smaller Icons | `larger-icons`, `smaller-icons` | Super++, Super+- | Change the size of the icons, in this window and those opened after, while folders show as icons; Super+= and turning the wheel with Control held do so too. See [thumbnails](#thumbnails) |
| Trash | `trash` | | Show [the Trash](#the-trash) |
| Open in New Tab | `open-tab` | Super+T | Open the folder selected, or the one shown, in [another tab](#opening-files) |
| Open Terminal Here | `terminal` | Super+Shift+T | Open a [Terminal](../../services/terminal.md#opening-files) in the folder selected, or the one shown |
| Preview | `preview` | Space | Open a window showing the selected entry, which follows the selection, or close it, while the table has focus; see [previews](../../library/ui/files.md#previews) |
| Info | `info` | Super+I | Open a window saying the size, modified time, permissions and checksum of what is selected, or of the folder shown, or close it; see [info](../../library/ui/files.md#info) |
| Undo, Redo | `undo`, `redo` | Super+Z, Super+Shift+Z | Take back what the window last did to files, or do it again, unless text is being edited; see [undo](../../library/ui/files.md#undo) |
| Cut, Copy, Paste | `cut`, `copy`, `paste` | Super+X, Super+C, Super+V | Enabled while the table has focus, with something selected, or for Paste, with files to paste; Cut and Copy take every entry selected |
| Duplicate | `duplicate` | Super+D | Copy every entry selected beside itself, under a copy name, while the table has focus |
| Rename | `rename` | F2 | Edit the name of the one entry selected where it is shown, or [rename several](../../library/ui/files.md#renaming-several) by a rule, while the table has focus |
| Delete | `delete` | Delete | Move the selected entries to [the Trash](../../library/ui/files.md#the-trash), or ask to delete them where there is none, while the table has focus |
| Delete Permanently… | `delete-permanently` | Shift+Delete | Ask to delete the selected entries for good, while the table has focus. In the Trash its key is Delete |
| Put Back | `put-back` | | In the Trash, move the selected items back to where they were |
| New Folder | `new-folder` | Ctrl+Shift+N | Make a folder beside the selection, or in the folder shown, and edit its name |
| Copy Path | `copy-path` | Super+Shift+C | Copy the paths of the entries selected as text, a line each, or the path of the folder shown |
| Empty Trash… | `empty-trash` | | In the Trash, ask to delete everything in it for good |
| Connect to Server… | `connect` | Super+K | Connect a share another machine serves; see [Shares](#shares) |
| Disconnect | `disconnect` | | Disconnect the share selected, or the one the folder shown is on |
| Eject | `eject` | | [Eject](#ejecting-a-disk) the USB disk selected, or the one the folder shown is on |
| Show Hidden Files | `hidden` | | Checked while on; saves `system.files.showHidden` for every Files window and file dialog |

While the Trash is shown, the commands that act on a folder are disabled or left out, and Back leaves
it.

A mouse's side buttons, a two-finger swipe across a touchpad, and Alt+Left and Alt+Right outside the
address bar also go back and forward ([standard ids](../../library/ui/commands.md#standard-ids)), as they do in the file dialogs the
Open service shows.

Super+A in the table selects every entry shown, and in the address bar selects its text. In the
address bar, Super+X, C and V, Delete and Space edit its text instead. The table's context menu has
the commands that act on what is selected, with their keys, and adding to and removing from [the
favorites](#the-sidebar); with nothing selected it is about the folder shown, and has what to sort by
too. Escape closes the
preview window, and then the info window, which never have the keyboard themselves. The Settings window shows the
hidden files setting under Files.

The application's own domain, `apps.files` ([settings.json](settings.json)), holds
[`favorites`](#the-sidebar) and `shortcuts`, keys for these commands in place of their own, by id
(see [rebinding](../../library/ui/commands.md#rebinding)), kept in
`/User/State/Files/Settings.json`. Files has no settings window of its own, so the `Settings` command
changes the keys: `Settings set apps.files.shortcuts.refresh Ctrl+R`.

## Shares

**Connect to Server…** connects a share another machine serves, through SmbFs
([services/smb.md](../../services/smb.md)), in a dialog of the window
([shares.cpp](shares.cpp)):

1. **The server**: its name or address, as `nas.local`, `smb://nas.local/Media` or
   `\\nas.local\Media`, typed or filled in by choosing one of the servers the list shows as they are
   found on the local network ([finding servers](../../services/smb.md#finding-servers)), and a user name, which may be left empty to log on as whoever the key agent
   keeps a login for there. SmbFs lists the server's shares (`Shares.list`), or connects the one
   the address names.
2. **A login**, asked for when the key agent keeps none for the server, or keeps one the server
   refuses: a user name, a password, and **Remember the password**, checked at first. SmbFs logs on
   with it and has the agent keep it once the server accepts it, in its store when remembered and
   for the session otherwise (`Shares.logOn`; see
   [logging on](../../services/smb.md#logging-on)). A password the server refuses is asked for
   again, saying so.
3. **A share**, chosen among those the server lists that hold files, when the address named none.

**Connect at startup**, on the step that connects, also saves the share, to be connected again each
time the machine starts ([saved shares](../../services/smb.md#saved-shares)). The share connected,
the window shows it, at the mount point SmbFs answered under `/Volumes`.
Whatever stops a step is said in the dialog in a person's terms, such as a server that cannot be
reached or a share it does not have.

The namespace's mounts (`Vfs.mounts`) say which folders are shares: those whose sources are
`smb://` URLs, learned with [the volumes](#the-sidebar), so a share connected at startup after the
window opened is drawn as one. A share's mount point shows a network drive rather than a folder, in
the table as in the sidebar. **Disconnect**, in the window's menu and, for a share, its context menu
in either, has SmbFs write the share back and unmount it, and
the window leaves it for `/Volumes`. SmbFs is opened only while Connect to Server is shown and to
disconnect, so a window that does neither starts nothing. Files declares `smb` to open it
([files.json](files.json)).

## Opening files

Opening a file, by double-clicking it, pressing Enter on it or choosing **Open** from the table's
context menu, asks the Open service to open it with the application chosen for its type
(`Open.files`), and gives the file to write where this window may write it. The status line says
when no application opens it. **Open With…** in the context menu lists the applications that do
(`Open.handlers`), in a dialog of the window naming the file's type, with the one it would open with
selected, and **Always use it for this file type** keeps the one chosen as the person's choice
for that type in `system.opening` (see
[choosing an application](../../services/open.md#choosing-an-application)). **Open** on a folder
shows it. Super+Shift+O in the address bar [plumbs](../../services/open.md#plumbing) its text, or what is
selected in it, a relative path taken from the folder shown, and the status line says when nothing
opens it.

With several entries selected, Enter and **Open** open each: a file with the application for its type
and a folder in another tab. More than ten are asked about first.

**Open in New Tab**, and a middle click on a folder, on a part of the path or in the sidebar, show the
folder in a Files window of its own, which joins the window's
[stack](../../services/windows.md#layout-and-decorations) as a tab.

`Files --smoke` lists its starting folder, presents a frame and exits, failing if the folder could
not be listed; the target window tests run it through the Loader.
