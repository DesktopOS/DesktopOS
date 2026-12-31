# Browsing files

The [Files application](../../apps/files/README.md) and the system's open and save dialogs are one
implementation in `libui.so`, under `desktop::ui::files`:

| Part | Header | What it does |
|---|---|---|
| Browser | [browser.h](../../user-include/ui/files/browser.h) | Holds a folder's listing, its sort, selection and history and what is sought below it, and declares the toolbar, address bar, [tables](README.md#tables) and status line that show them. |
| FileDialog | [dialog.h](../../user-include/ui/files/dialog.h) | A Browser with a file name, a choice of file types, and Open or Save and Cancel, which the Open service shows as the whole of a dialog window, or an owner declares as a [dialog](README.md#declared-popups) of its own window. |
| Listing, following, settings, keys | [listing.h](../../user-include/ui/files/listing.h) | Lists folders through the filesystem services, lists the folders shown again when they change, follows `system.files` and answers a browser's keyboard shortcuts. |
| SystemFileDialog | [listing.h](../../user-include/ui/files/listing.h) | Asks the [Open service](../../services/open.md#the-powerbox) for an open or save dialog over one of the program's windows. |
| Operations | [operations.h](../../user-include/ui/files/operations.h) | Copies, moves, deletes and renames files and makes folders on a thread of its own. |
| Search | [search.h](../../user-include/ui/files/search.h) | Finds what a browser [seeks](#searching) below the folder it shows, with Operations of its own. |
| Organizer | [organizer.h](../../user-include/ui/files/organizer.h) | Cuts, copies, pastes, deletes and renames a browser's files and makes folders in the window showing it, with Operations: the clipboard, the commands and context menu items that do it, the questions they ask, and the notice of how far it has come and what failed. The Files application and the Open service's file dialogs each keep one. |
| Renaming | [renaming.h](../../user-include/ui/files/renaming.h) | Makes new names for [several entries](#renaming-several) at once, and declares the dialog that asks how. |
| Notice | [notice.h](../../user-include/ui/files/notice.h) | Declares that [notice](#progress-and-errors), from a request's progress and failures. |
| PreviewPane | [preview_pane.h](../../user-include/ui/files/preview_pane.h) | What a preview shows of one file, with its controls: a picture, text, a recording or film playing, a document's pages, an archive's entries or a card. The preview window and the [Viewer](../../apps/viewer/README.md) show one. |
| PreviewWindow | [preview_window.h](../../user-include/ui/files/preview_window.h) | A modeless dialog showing the browser's selection in a pane, which Space opens and closes and which follows the selection. |
| Previewer | [preview.h](../../user-include/ui/files/preview.h) | Decodes a file for a pane in a helper restricted to reading that one file. |
| InfoWindow | [info_window.h](../../user-include/ui/files/info_window.h) | A modeless dialog saying [what is known](#info) of the browser's selection, or of the folder it shows. |
| Examiner | [examine.h](../../user-include/ui/files/examine.h) | Finds that out, with Operations of its own. |

The Browser and FileDialog read nothing themselves: navigation asks the owner to list a folder
(`Browser::Options::load`) and the owner hands the listing back (`Browser::listed`), and so with
searching (`Options::search`, `found`). That keeps them in the `declarative controls` host test
([controls_test.cpp](../../apps/settings/controls_test.cpp)), which gives them listings by hand,
while [listing.cpp](listing.cpp) holds what needs the running system.

## Browsing

A Browser shows one folder. Its toolbar has Back, Forward and Up, then an [address
bar](#the-address-bar), and with `Options::views` a button for each of the [views](#views). Back and
Forward go through the folders shown, and Up shows the folder holding this one with this one
selected. `commands` gives the window these and Refresh as [commands](commands.md), on Super+[,
Super+], Alt+Up and F5, each enabled while the browser can do it, with [Search](#searching) on
Super+F and the Sort By menu ([Details](#details)). Refresh lists the folder again, with those
opened in it, and looks again for what is sought. Alt+Left and Alt+Right go back and forward too
([standard ids](commands.md#standard-ids)), except in a text field, where they move by a word.
Backspace when focus is not in a text field goes up too, a key of the browser's own that a window
host's intercept passes to `Shortcuts`.

The status line says how many entries are shown, how many of them are selected and how large the
files among those are, how many are [hidden](#hidden-files), and how much room is free on the
folder's volume: `12 items, 3 selected (4.5 MB), 2 hidden, 120 GB free`. The room is asked of the
namespace after each listing (`Browser::room`), and left out where the volume is read only or does
not say. While something is sought it says that more is being looked for, `Searching, 12 items`,
that there was more than a search finds, `10000 items, more not shown`, and how many files and
folders could not be read.

A middle press on a folder in the table, or on a part of the path, gives it to `Options::aside`,
which the Files application opens in [another
tab](../../apps/files/README.md#opening-files), and leaves the folder shown as it is.

An owner can put parts of its own left of the table (`Options::beside`), as the Files application puts
its [sidebar](../../apps/files/README.md#the-sidebar).

### The address bar

The address bar is a [path field](README.md#path-fields): it shows the folder's path as its parts,
`/` and then each folder in it. Pressing one shows that folder, with the one below it on the way to
the folder left selected, as Up does. Pressing beside them edits the path as text; Enter goes to it,
relative to the folder shown, with `.` and `..` resolved. A path naming a file shows its folder with
the file selected. A path that cannot be listed leaves the folder as it was and the path as it was
typed, and the status line says why. A path that begins with `~`, alone or before a slash, begins at
the home folder (`Options::home`). Escape, or going elsewhere in the window, puts back the
folder's path. The folder being listed again as something in it changes leaves alone what is being
typed.

As a folder's name is typed, the rest of the first by name that begins so, ignoring case, is shown
after the caret in gray, and Tab, Right or End takes it, with a slash after it for the next. The names
come from the folder the path typed so far names, listed through the owner where the browser has not
listed it already. A hidden folder is offered only while hidden files are shown or once a dot is
typed.

### Searching

Search, on Super+F, opens a field after the address bar (`Browser::narrow`). The folder shown
narrows at once to the entries whose names hold what is typed there, ignoring case, and those found
in the folders below it arrive under them. Folders come first in each of the two parts, sorted by
the column the table is. **Contents**, beside the field and in the window's menu as Search Contents,
also finds the text files that hold what is typed, in the folder shown and below it. It is off each
time the field opens.

What is found is shown as details without the outline, whichever [view](#views) is chosen, with a
Folder column after the names: the path from the folder shown to the one each is in. Sorting by it
lasts as long as something is sought. Each is an entry like any other, to open, preview, drag, copy,
rename or delete, and files can be [dropped](#dragging-and-dropping) on a folder among them. **Show
in Folder**, on Super+R and in the context menu, goes to the folder one is in with it selected
(`Browser::locate`).

The first entry is selected until a person selects another (`leading`). Enter in the field opens the
selection, and Down moves to the entries. Escape closes the field and shows the folder as it was,
with the entry in it that is, or holds, what was selected. Showing another folder closes the field
too, and going back does not open it again.

A search

- stays on the volume of the folder it starts in, except from `/`, which takes in the volumes mounted
  directly there, such as `/Desktop`, `/User` and `/tmp`, and none under `/Volumes`;
- finds symbolic links by their names and does not follow them;
- leaves out hidden files, and everything in hidden folders, while they are [hidden](#hidden-files),
  and always leaves out [the Trash](#the-trash);
- finds folders and, in a file dialog, only the files its type shows;
- ends at 10,000 entries.

`Search` answers a browser's `Options::search` on a thread of its own, through `Operations::search`
([search.cpp](search.cpp)). It starts once nothing has been typed for 150 ms, gives the browser what
it has found ten times a second, and is canceled when the field changes or closes or another folder
is shown. What the last search found stays until the next finds something or ends. There is no
index: each search reads every folder below the one shown, a call to the filesystem for each to open
it and one for each batch of its names, with the folders on the way to it kept open so no path is
walked again.

Contents are compared as bytes, a file read 256 KB at a time, with the case of letters ignored as
volumes ignore it in names ([textsearch.h](textsearch.h)). A file with a zero byte in its first 256
KB is not text and is passed over, UTF-16 among them. Nothing is parsed, so text in a PDF, an
archive or a document kept as one is not found.

What a search found is not followed as folders are ([below](#following-the-folder)), so what other
programs do to it shows once it is refreshed. What the window's own requests move, rename, delete or
restore does show (`Browser::changed`): entries that have gone are left out, and those made are
looked at on their own.

### Views

A folder is shown in one of three views (`View`), which a person picks with the toolbar's buttons
and an owner with `viewAs`; `Options::viewed` hears of a button, so an owner can keep the choice.
The view is the browser's, whichever folder it shows. All three sort and hide entries by the same
rules and share selecting, the context menu and [dragging and dropping](#dragging-and-dropping), and
changing the view keeps the selection. While something is [sought](#searching) the buttons are
disabled, and the view chosen returns afterward. The Files application has all three, and the file
dialogs only details.

- **Icons** shows each entry as a [tile](README.md#tables), a picture over its name, across
  and then down in the order they are sorted by. Icons are always arranged so. There are no positions
  of a person's own to keep, by design. The pictures are 32, 64, 96 or 128 units (`iconSize`,
  `resizeIcons`), and a [thumbnail](#thumbnails) takes the place of the page where the owner gives
  one.
- **Details** shows a row for each entry with its size, type and modified time, as below, and
  [folders within folders](#folders-within-folders) in an outline.
- **Columns** shows a [column](README.md#columns) of names for each folder from the root to the one
  shown, with the next folder on the way selected in each, and one more for the contents of a folder
  selected alone in the last.

The folder shown is the column the selection is in, which the address bar, the title, the status
line and Paste go by, so selecting a folder shows its contents without leaving the one it is in. A
press on another column goes to its folder first, and Back returns. Right goes into the folder
selected, selecting its first entry, and Left comes out to the folder holding this one, as Up does.
Opening a folder goes to its column too. The columns scroll across to show the one for a folder newly
selected. Dragging the bar after a column changes its width, which columns shown later take;
`columnWidth` gives it and takes it back, so an owner can keep it with `Options::resized`.

The owner lists the other columns' folders as it does those opened in an outline, and follows them
the same way (`opened`, `Options::outlined`). A step to a column already there uses its listing, so
it shows at once. A column whose folder cannot be listed is empty, and the status line says why for
the folder selected.

### Thumbnails

The browser asks its owner for the picture of what an entry holds as it draws the entry's tile
(`Options::thumbnail`), and draws the folder or page until there is one. A thumbnail is drawn as
large as the icons are, keeping its proportions, but no larger than a pixel of it to a unit, so a
small picture stays small and sharp. One with nothing transparent in it has a thin edge, which keeps
a white page from running into the table.

`Browser::inView` gives the entries whose tiles are in view, so an owner can make only those, and
`pictured` ([preview.h](../../user-include/ui/files/preview.h)) says whether a name is of a type
worth trying: a picture, a PDF, or a document or book that may carry a picture of itself. The
[Files application](../../apps/files/README.md#thumbnails) makes them with
[Previewer](#decoding-pictures-and-reading-text) and keeps them. The file dialogs show details and
have none.

### Details

The table has Name, Size, Type and Modified columns, whose dividers can be dragged to resize them
(see [tables](README.md#tables)). In a narrow window the others shrink to leave Name some room. Each
row shows a folder or a page, or the picture `Options::icon` gives it, as Files gives a share's mount
point a network drive; `columnWidths` gives the widths and takes them back, so an owner can keep
them, and `Options::resized` says when dragging changed them. Folders always come before files,
whichever column the table is sorted by and whichever way; within each, names and types compare by
the locale's collation, with runs of digits by their value (`file2` before `file10`) and then by
their bytes, so the order is the same every time, and ties in size, type or time go by name;
descending turns all of that around. The table starts sorted by name, A to Z, and pressing a column's
header sorts by it or turns the order around, as choosing it in the Sort By menu does in any view
(`sortOn`), where Descending turns it around too (`reverse`).
Sorting keeps the selected entry selected. The sort is the browser's, whichever folder it shows:
`sorting` gives it, `sortBy` takes it back, so an owner can keep it, and `Options::sorted` says when
a person changed it. Sizes are in units of 1024 with one decimal below ten
(`1.5 KB`, `12 KB`), and times are the locale's short local date and time, both in the locale's
numbers. The locale is `Options::locale`, en-US unless the owner gives another, and
`conventions` changes it: the Files window follows the [region settings](../locale.md), and the Open
service gives a dialog them as they are when it opens. Opening a folder, by
double-clicking it or pressing Enter, shows it; opening a file goes to the owner's `opened`.

The type is what the [registry of file types](../../services/open.md#file-types) calls the type a
name's extension names, as `PNG picture` for `photo.png` (`Types::describe`). An extension no type
has shows as itself, as `XYZ file`, a name without an extension of letters and digits as `File`, and
a folder as `Folder`. The files themselves are not read, so one whose name does not fit its contents
shows the type its name gives it, while opening it goes by its contents.

### Folders within folders

A browser made with `Options::outline` shows its details as an [outline](README.md#tables): each
folder has a triangle that shows its contents beneath it, a level further in, and hides them again,
as Right and Left do on a selected folder. Opening one asks the owner to list it through
`Options::load`, as navigation does, and its contents appear when the listing comes back; they are
sorted and hidden by the same rules as the folder shown, folders first within each
folder. `disclose` opens and closes a folder by path, and `opened` lists those open, which
`Options::outlined` hears change. Hiding a folder's contents hides those of every folder within
it, and a selection among them moves to the folder. Opening a folder within one, by
double-clicking it or pressing Enter, shows it as the folder; showing another folder closes every
folder opened in the last. Each entry the table shows is an `Item`: the entry, its path, how deep
it is and whether it is open. The status line counts every row shown. The Files application's
browser and a file dialog's are outlines.

A listing comes from `Directory.list` in batches, so a folder costs one walk and a call per batch
rather than a call per name. A symbolic link is shown as a folder when what it names is one, which
takes a walk per link. Listings arrive as the window host's
[asynchronous work](README.md#window-host): the host draws the folder when it arrives, and a listing
for a request a later navigation replaced is dropped.

### Following the folder

The folder shown is listed again whenever a name in it changes, so a file another program makes,
renames, writes or removes there appears as it would after F5, and so is each folder opened beneath
it in an outline or shown in another column. A `FolderWatch` follows each through a
[`vfs::PathWatch`](../../services/files.md#following-a-path) over the folder's contents, which the
owner points at each folder the Browser reports through `Options::shown`, and at those it reports
opened through `Options::outlined`; the Files window and a `SystemFileDialog` while it is open do
this. A change lists only the folder it was in; F5 lists them all. Changes within 200 ms of each other are listed once,
200 ms after the last. Writes are reported when their pages are collected, which can be seconds
after the write; see [directory watching](../../services/files.md). Only the folder's own names
count: a change inside a folder within it does not list it again, though a folder's modified time
can change with it.

Listing again keeps the selection, by path, the folders opened and the scroll. The folder shown
waits for a listing of it or a navigation already under way, and is then listed once more unless
another folder is shown. When the folder shown has been removed, the Browser shows the nearest
folder above it that is still there; a folder opened beneath it in an outline that can no longer be
listed closes, and the status line says so unless the folder is gone. Each new watch also calls back
as it starts, whether or not the folder is still there, which lists the folder a second time just
after it arrived; that keeps a change made between the listing and the start of the watch from being
missed, the folder's own removal included.

### Hidden files

Names beginning with a dot are hidden by the Unix convention; no volume here records a hidden
attribute. They are shown unless `system.files.showHidden`, schema
[files.json](files.json), says otherwise. The setting is shared by the Files application, whose
window menu changes it, and every file dialog, and each follows changes to it as they are saved. The
status line counts the hidden entries left out.

### Selecting

A browser selects one entry unless it is made with `Options::multiple`, which lets its table select
several as a [table](README.md#tables) does: Control with a press adds an entry or takes one away,
Shift with a press or a navigation key selects a run of them, a drag from beside the names or
between tiles selects those the box it draws touches, and Super+A selects every entry shown. Typing
selects the next entry whose name begins with what is typed, or else holds it. `selection` is the
entry the keyboard is on, which a preview follows and which opening, the toolbar's Up and the file
dialogs act on; `selectedItems` is every entry selected, in the table's order. `selectedPaths`
leaves out an entry within a folder also selected, which goes with the folder, and is what cutting,
copying, dragging and deleting take. The selection is kept by path as the rows change: when the
folder is listed again or sorted, as more is [found](#searching), and when a folder opened beneath
it is listed or closed, which leaves out what was selected among its contents and, when the keyboard
was on one of them, selects the folder. The Files application's browser and a file dialog's select
several. Enter gives them all to `Options::several`, which the Files application opens; a dialog,
which has none, chooses only the entry the keyboard is on.

## Cut, copy, paste and delete

An `Organizer` does these for a browser in the window showing it, the Files application's and each
file dialog's alike. Its items close the table's context menu (`Organizer::menu`), after the
owner's own, which open and preview the selection: Cut, Copy and Paste, Paste Into Folder on a
folder, Duplicate, then Rename and Delete, then New Folder ([below](#new-folders-and-renaming)). A
secondary press selects the row under it first, unless it is among several selected, or nothing below
the rows, where only Paste and New Folder can be chosen; with several selected, Paste Into Folder is
left out and Rename asks what to call them ([below](#renaming-several)).
Its commands (`Organizer::commands`) give Super+X, Super+C and Super+V the first three, Super+D
Duplicate, Delete moving to [the Trash](#the-trash) and Shift+Delete deleting for good, while the
table has focus, as the owner says, and `Organizer::history` gives Super+Z and Super+Shift+Z [undoing
and redoing](#undo), unless text is being edited; in the address bar or a dialog's File name field
they edit its text as usual.
Paste goes into the folder holding the selection, which in an outline may be one opened beneath
the folder shown, or into the folder shown when nothing is selected; Paste Into Folder goes into
the selected folder. Cut, Copy, Duplicate and Delete take every entry selected (`selectedPaths`).
Duplicate copies each into the folder it is in, under a copy name, and leaves the clipboard as it was.

Cutting or copying writes the clipboard in [two formats](../../services/windows.md#clipboard):
`application/x-desktop-files` (`kClipboardFiles`), holding `cut` or `copy` and then each path,
separated by NULs (`clipboardItems`, `parseClipboard`), and plain text with a path on each line, so
copied files paste into text as their paths. The plain text is left out when the two would not fit
in the clipboard's 64 MB, and the status line says when the files alone do not. The compositor
takes them only from a program that sees them, and for a cut may change them
([files cut and copied](../../services/windows.md#files-cut-and-copied)), which the Files application
and the Open service always do; otherwise the status line says the clipboard did not take them. A
window with an
organizer reads the clipboard as it shows and again as it is focused (`observe`), offering Paste only
when it holds files and drawing the pictures of files cut half transparent until they are pasted. A paste reads it again. Pasting files cut moves them, and clears the clipboard if
it still holds them; pasting files copied copies them and leaves them there to paste again.

`Operations` does the work on a thread it starts with the first request, one request after
another, and hands each result back on the executor's thread, while the window says [how far it has
come and what failed](#progress-and-errors). A copy copies a folder with everything in it,
copies a link as a link, and keeps modified times where the volume keeps them. A file copied within
a desktopfs volume is [cloned](../../services/files.md#clones), sharing its blocks until either copy
is written; one copied within a share, or between two shares of a server, is
[copied by the server](../../services/files.md#copying-within-a-file-system); and one copied anywhere
else is read and written. A file cut from the folder it is pasted into stays where it is, a folder is
not pasted into itself or a folder within it (`within` compares names ignoring case, as volumes do),
a file copied into its own folder is given a copy name (`pasteName`: `report copy.txt`, then `report
copy 2.txt`), and a move between volumes copies and then deletes. Closing the Files window during a
paste or delete [asks first](#progress-and-errors). Closing a file dialog cancels it and drops those waiting, and waits for it to end without holding up
the Open service drawing it (`Operations::finish`), which goes on serving other programs meanwhile;
the program that asked for the dialog hears what was chosen once it is done.

### Names already taken

A folder pasted where a folder has its name is merged with it: what is in one goes into the other.
Anything else whose name is taken is asked about before the paste begins. `Operations::clashes` finds
those names, including the ones within folders that would be merged. For one, the dialog shows the
size and time of the file pasted and the one there, and has **Keep Both**, which gives the one pasted
a copy name, **Replace**, and **Cancel**, which pastes nothing. For several, it lists them, all
selected at first, and **Replace**, **Keep Both** and **Skip** set what is done about the rows
selected before **Copy** or **Move** goes ahead. A skipped file that was cut stays where it was, with
the folders holding it.

What is replaced goes to [the Trash](#the-trash), or is deleted where there is none, and the dialog
says which. A copy that replaces something is first made whole under a hidden name beside it, so one
that fails or is canceled leaves what was there. A name taken after the question was asked is kept,
and the file pasted given a copy name.

### The Trash

Delete moves the entries selected to the Trash of the volume they are on, without asking. Each
desktopfs volume mounted writable has one ([trash.h](../../user-include/ui/files/trash.h)):
`/User/State/Files/Trash` on the user volume, and `.Trash` at the top of any other, made as something
is deleted and removed once it holds nothing. Nothing leaves it by itself. FAT volumes, shares and
`/tmp` have none, and neither do mount points, what is in the Trash, or a folder holding it. Delete
asks before deleting those for good, as Shift+Delete always does: everything in them goes at once,
and cannot be undone.

As entries begin to go, either way, the one in the row after the last of them is selected, or the one
before the first when they end the list, so pressing Delete again deletes the next
(`Browser::leave`). It stays selected if they cannot be deleted. As they go, the rows or icons after
them slide [into their place](README.md#animation), in the Trash too.

What one request deletes is in a folder of the Trash named for the Unix time, with the items in
folders numbered from 0, beside a record of the same name:

```
1798646400.json     {"deleted": 1798646400, "from": ["Home/a.txt", "Home/b.txt"]}
1798646400/0/a.txt
1798646400/1/b.txt
```

[Files' Trash](../../apps/files/README.md#the-trash) lists it (`trashed`), puts items back and
empties it. `from` is where each item was, by its path on the volume, so it is right wherever the volume is
mounted. The record is written before anything moves, and is removed with the last of its items. The
Trash is found through the namespace's mounts (`trashPlaces`), as each request begins.

### Undo

Undo, on Super+Z, takes back the last request of the window that changed something: a paste or a
drop, a delete to the Trash, a rename or a new folder. Redo, on Super+Shift+Z, does it again. The
commands name what they do, as `Undo Move of 3 items`. A window remembers its last 100 requests while
it is open, and forgets what it had undone when it does something new. Neither runs while a request
is under way.

Each request answers with the steps it took (`Operations::Result::steps`): an entry moved, added, or
put in the Trash, or a folder removed once what it held had moved. `Operations::undo` takes them back
from last to first, and the steps that takes are the redo. What was moved goes back, what was put in
the Trash comes out, and what was added goes to the Trash, except a folder holding nothing, which is
removed. On a volume without a Trash that deletes the entries added for good, so the window asks
first.

Undoing never replaces anything. Where something else has the name by then, or the entry has gone, it
says so in the [notice](#progress-and-errors) and goes on with the rest. Files deleted for good do not
come back, and undoing a paste that replaced files on a volume without a Trash does not restore them.

### Progress and errors

The status line says what a paste or delete is doing as it begins. Once one has run for two seconds,
a notice between the table and the window's last lines (`Organizer::notice`,
`Browser::Options::notice`) says it instead, with how much is done, how long the rest takes at the
rate so far, and how many more wait, and has a **Cancel** button. The notice takes its room from
the table and neither the keyboard nor the pointer from the window, which goes on working as usual.
A folder is made and an entry renamed on a thread apart, so neither waits for a long copy.

What there is to do is counted first, which takes a walk of each folder. A copy is measured in
bytes, with each file, folder and link counting as 64 KB more toward the bar, and a delete, or a copy
of nothing but empty files and folders, in items. A move within a volume renames, and is not
counted. A file is copied a megabyte at a time and written back as it goes, every 4 MB to 64 MB as
the volume takes in about a quarter of a second, so the bar follows what has reached the volume.

What cannot be copied, moved or deleted is left out and the rest goes on. The notice lists each
with the reason, as `Could not copy project/notes.txt: permission denied.`, as they happen once it is
showing progress and otherwise at the end, until its **Close** button is pressed. It lists the first
100 and counts the rest. A failure to make a folder or to rename is listed there too. A volume that is
full or read-only ends the request. A folder moved between volumes is deleted only once everything
in it has been copied, so one copied in part is in both places.

The window's [status](../../services/status.md) says the same to a person who is elsewhere
(`statusOf`): Working, with how much is done, while the notice shows progress; New once what it showed
is done, as `Copied film.mkv to Media`, and `, and 2 more` for others since the window was last looked
at; and Failed, with the first reason, when something could not be done, however long it took.
Canceling leaves nothing. A file dialog has no status.

An owner that keeps something made of files, as Files keeps [their
thumbnails](../../apps/files/README.md#thumbnails), can have Operations say which file is about to be
deleted for good, on its thread and before the file goes (the constructor's `deleting`, and the
Organizer's). A file put in the Trash is not deleted until it leaves the Trash so.

Canceling ends the request before the next megabyte or file. What was finished stays, and a file
copied in part is removed, as it is when a copy fails.

Closing the Files window while a paste or delete is under way or waiting asks whether to stop it
(`Organizer::mayClose`): **Stop and Close** cancels it and closes the window, and **Keep Open** goes
on. The question goes away if the work ends first, and the window stays. The computer stopping
cancels it without asking, since the program is ended a few seconds later
([the sequence](../../services/power.md#the-sequence)). So does closing a file dialog, or choosing
a file in it.

## New folders and renaming

New Folder, on Control+Shift+N and last in the table's context menu, makes a folder where a paste
would go: beside the selection, or in the folder shown when nothing is selected. It is named `New
Folder`, or `New Folder 2` and so on where that is taken, and its name is then edited where it is
shown. While something is [sought](#searching), New Folder closes the search first. Rename, on F2
and in the context menu, edits the name of the one entry selected the same way, and asks about
[several](#renaming-several). Neither runs
while something is being asked. Rename and the context menu's items run only while the table has
focus, and New Folder from the window's menu wherever the focus is.

`Browser::edit` puts a [field in place of the name](README.md#tables), in every view, with all but
the extension selected, as `report` of `report.txt`; a folder's name, and a name whose only dot
begins it, is selected whole. An entry not listed yet, as a folder just made is not, is edited once
it is. Enter takes what was typed, and so does the keyboard going elsewhere, as with a press on
something else. Escape leaves the name as it was, as showing another folder or view does.

The name is taken with spaces trimmed from its ends. One that is empty, holds a slash, is
`.` or `..`, or that something else in the folder has, comparing names ignoring case as volumes do,
is refused, and the field stays with the reason beneath it. Left with such a name, the entry keeps
its own, and the status line gives the reason. Changing only a name's capitals changes only them. An
owner answers whether a name is refused (`Browser::Options::renamed`); the organizer does for Files
and the file dialogs (`Organizer::rename`).

Either can be [undone](#undo), a folder made and then named in two steps. `Operations` makes the
folder or renames the entry on its thread (`makeFolder`, `rename`), and replaces nothing: a name that
something took meanwhile is a [failure](#progress-and-errors). The entry renamed is selected once its
folder is listed again (`Browser::reveal`).

### Renaming several

With several entries selected, Rename opens a dialog (`Renaming`,
[renaming.h](../../user-include/ui/files/renaming.h)) that makes their new names by one rule, over a
table of each name and the new one, which follows what is typed:

- **Replace text** puts one text in place of another wherever a name holds it, ignoring case unless
  Match case is checked.
- **Number** follows each name with a number, or puts it before, in the order the entries are shown.
  A name typed there takes the place of each file's own. The number typed as the first says how many
  digits each has at least, so 001 goes on to 002.
- **Add modified date** adds the date each was modified, as `2026-12-31`, after the name or before
  it.
- **Change capitals** makes the letters lowercase, uppercase, or capital only at the start of each
  word or of the name, by the locale's rules ([`Locale::capitalize`](../locale.md#the-locale-library)).

A file's extension stays as it is. Replace text and Change capitals reach it too once Include
extensions is checked. Names are trimmed as one typed is.

A new name that cannot be used is marked with why: it is empty, holds a slash, is `.` or `..`, is
longer than 255 bytes, is the same as another of the new ones, or belongs to something else in the
folder. The name of an entry that is itself renamed is free, so two can exchange theirs. Rename stays
disabled while any is marked, or while no name changes. The names are checked again against the folder
as Rename is pressed.

`Operations::rename` with several renames them as one request, in line with pastes and deletes, whose
[progress](#progress-and-errors) the notice shows, and it is one request to [undo](#undo). What is in
a folder is renamed before the folder. Where one entry's new name is another's old one, the other is
renamed first, and where they go around in a circle, one of them has a hidden name beside the others
until the rest are done. A request canceled stops between these. An entry that cannot be renamed
keeps its name, and the rest go on. All of those renamed are selected.

## Dragging and dropping

A browser made with `Options::drag` lets its rows be [dragged](README.md#drag-and-drop) out. A row
carries its entry, and a row among several selected carries every one of them (`selectedPaths`),
labeled with how many there are, in three formats (`dragItems`): the clipboard's `kClipboardFiles`, marked `copy`
since the drop's action rather than the mark says whether it moves; `text/uri-list` (`kUriList`),
a `file:` URI a line, each line ending in CR LF, with every byte but a letter, digit, slash and
`-._~` percent-encoded, for programs that take URIs; and plain text with the paths. It hands over the
entries too ([drag and drop](../../services/windows.md#drag-and-drop)), to change as far as the
dragging program may, so a confined program they are dropped on can open them. The drag offers a
move, a copy or a link, which [Files' sidebar](../../apps/files/README.md#the-sidebar) takes. What a drag carries, the paths it hands over included, fits in the clipboard's 32
KB: the plain text and then the URIs are left out when they would not, more than
`window::kMaximumDragFiles` (64) entries are not handed over, so only a program that sees them
already, such as another Files window, can take them, and entries whose paths alone do not fit are
not dragged, which the status line says.

A browser made with `Options::dropped` takes drops of `kClipboardFiles` on its table, from itself or
another window (`dropping`, `drop`). A drop on a folder's row goes into that folder, which is drawn
as the target; a drop on a file goes into the folder holding it, drawn on that folder's row when it
is one opened in the outline; and a drop below the rows goes into the folder shown (`landing`).
While something is [sought](#searching), only folders' rows take drops. It moves the files when the
drag offers a move, so unless Control asks for a copy, which then copies them; a link is not taken.
The target cannot see what is dragged until it is dropped, so unlike Windows it does not choose a
copy for files from another volume; a move between volumes copies and then deletes, as a paste does.
A drag from the same window shows what it carries, so a folder held over itself or a folder within
it, or files held where a move would leave them where they are, is refused while it is held there. A
drop leaves out a folder dropped into itself, and a move of files into the folder they are in does
nothing; the rest goes to `Options::dropped` as a `FileList`, `cut` for a move, with the folder.

The Files application and the file dialogs move or copy what is dropped with
`Organizer::transfer`, as they paste, asking about [names already taken](#names-already-taken), with
the same [progress and errors](#progress-and-errors). A file dialog's rows
drag and take drops as the Files application's do. The Open service has taken the dialog over from
the program that asked for it ([the powerbox](../../services/open.md#the-powerbox)), so files
dropped on it are not given to that program, and its rows dropped on another program's window are
given as the Open service sees them, as the Files application's are.

## Dialogs

A program shows an open, save or Choose Folder dialog by keeping a `SystemFileDialog` and calling
`show` with a request:

```cpp
ui::files::SystemFileDialog dialog(executor, host);

dialog.show({.mode = ui::files::FileDialog::Mode::Open,
             .path = current,
             .filters = {{"Pictures", {"png", "jpg", "jpeg", "bmp"}}},
             .chosen = [&](ui::files::SystemFileDialog::Chosen chosen) { use(chosen.path); }});
```

The dialog is the [powerbox](../../services/open.md#the-powerbox): the program makes a dialog of
its window (`window::Window::makeDialog`) and hands it to the Open service, which draws a
`FileDialog` in it from its own process, listing folders as it sees them. The program sees nothing
of the folders browsed; the file chosen is added to what it sees before `chosen` hears its path, and
goes on the application's [recent documents](../../services/open.md#recent-documents), which
`Open.recent` gives it again in a later run. A request's `failed` hears why a dialog could not be
shown. Waiting counts as the host's work, and `cancel`, which the owner calls when stopping, closes
the dialog. The dialog holds the Browser's toolbar and table, a File name field, a Files of type list, a status line, and Open or Save
beside Cancel. It opens 600 by 420 units (`FileDialog::kWidth` and `kHeight`), or at the size a
person last gave a file dialog by its frame, with its columns as wide as they were last dragged,
whichever program showed it ([the powerbox](../../services/open.md#the-powerbox)). It starts in the
request's folder, or the folder of the file it names with that file selected, or in its home folder,
`/Home` by default, when that cannot be listed, with no folder opened beneath it and nothing
selected. Choosing a type shows only the files it matches, by extension and ignoring case; folders
are always shown, and "All files" is always offered last.

Its browser works as the Files application's does: an [outline](#folders-within-folders) that
selects [several entries](#selecting), [searches](#searching), shows a [preview](#previews) on
Space, and [cuts, copies, pastes and deletes](#cut-copy-paste-and-delete) and [drags and
drops](#dragging-and-dropping) them with the Open service's organizer. A secondary press on a row
opens its context menu: Open on a folder, which shows it; on a file, what Open or Save does with its
name, as double-clicking it does (`choose`); Choose on a folder in a Choose Folder dialog; Preview;
and the items the owner adds (`FileDialog::Options::menu`), which for the Open service are the
organizer's.

Selecting a file puts its name in the File name field. Open or Save, which Enter presses, acts on
that name in the folder holding the selection, which may be one opened beneath the folder shown or
[found](#searching) below it, or in the folder shown when nothing is selected (`where`). The entry a
search selects by itself counts for Open and not for Save. A folder's name opens the folder; a name
with a slash goes to that path's folder; Open chooses a file in that folder and refuses a name that
is not there; Save chooses a new name at once, and for an existing file first asks, in a dialog of
the dialog, whether to replace it. A request's `check` sees each path a Save would choose first, and
may refuse it, with why in the status line, or add a caution the person must agree to in that
question, asked then for a new name too; the Open service checks for the files the namespace
protects ([the powerbox](../../services/open.md#the-powerbox)). Double-clicking a file does what
Open or Save would with its name. Cancel, Escape and the dialog's close button close it without a
choice. Save does not add an extension.

A Choose Folder dialog (`FileDialog::Mode::Folder`) lists only folders, with a Folder field in
place of the file name and type, a request's `note` above the buttons, and Choose. Choose with no
name chooses the folder shown, and with a folder's name, which selecting one puts there, that
folder, in the folder holding the selection; a name with a slash goes to that folder, and going
into a folder empties the field. Its
`check` sees each folder before it is chosen, as a Save's does; the Open service refuses folders
holding applications' data. A `SystemFileDialog` request's `write` asks for the folder to change as
well as read, and the program then sees it every time it starts
([chosen folders](../../services/open.md#chosen-folders)).

A program that saves by writing a temporary file beside the one chosen and renaming it over it
cannot do so where it was given only that file; it writes the file itself.

## Info

Super+I opens an `InfoWindow` saying what is known of what is selected, or with nothing selected of
the folder shown, and closes it again, as does Escape or the window's close button. It is the `info`
[command](commands.md), Info, which the Files application's menu and its table's context menu have.
Like the [preview window](#previews) it is a [modeless
dialog](../../services/windows.md#dialogs) that follows the selection and never takes the keyboard,
and both can be open. While text is being edited, Escape is the text's.

| Row | |
|---|---|
| Where | The folder it is in; for several, only where that is the same for all |
| Links to | A link's target, as the link has it. The rows below are then about what it leads to |
| Size | In units and to the byte, with what it takes on disk where that is less ([allocated size](../../services/files.md#allocated-size)); for a folder, or several entries, the size of everything in them |
| Contains | For a folder, or several entries, how many files and folders there are, however deep. The folders selected among several count too |
| Modified | When it was last written |
| Permissions | Whether it can be read, written and run, taking account of a volume that cannot be written, and its mode as `ls` shows it ([permissions](../../services/files.md#permissions)) |
| SHA-256 | A file's checksum, once **Calculate** is pressed, with a button that copies it |

Folders are measured on a thread of the `Examiner`'s (`Operations::contents`), and the size and the
counts go up as it goes, the size ending in "…" until it is done. Selecting something else, or
closing the window, ends it. It reads folders as a [search](#searching) does ([walk.h](walk.h)): it
stays on the volume the folder is on, except that `/` takes in the volumes mounted in it, and it
counts links without following them. The size of a link to a folder is
not given. How many folders could not be read is said below the rows.

A checksum is calculated by [OpenSSL](../../ports/openssl/README.md) on the same thread, over a bar
showing how far it has come and **Cancel** (`Operations::digest`). `libcrypto.so` is loaded the first
time one is asked for, so a window that calculates none never maps it.

Selecting the entry again, or its folder being listed again with another size or time for it, finds
everything out again. What changes deeper in a folder does not.

## Previews

Space, while a browser's table has focus and something is selected, opens a `PreviewWindow` showing
it, and Space again closes it, as does Escape or the window's close button. It is the `preview`
[command](commands.md), Preview, which the Files application's menu lists and its table's context
menu offers, as a file dialog's context menu does. Space typed while the table is finding a name
(typing selects the next row whose name begins with what was typed) stays part of the name.

The window is a [modeless dialog](../../services/windows.md#dialogs) of the browser's window,
which opens beside it where there is room and covers as little of it as it can otherwise. It never
takes the keyboard, so the browser keeps it, and presses on the browser reach the browser: moving
the selection, with the arrows or the pointer, shows the newly selected entry, and the window is
titled with its name. Its owner answers its keys through its own window
(`PreviewWindow::accept`), Escape included. Listing the folder again shows the selection again only
if it changed, by its size or its modified time.

The **Full Screen** button at the end of its status line shows what it shows over the whole
display (`PreviewWindow::fullscreen`): the dialog is declared fullscreen
([`Popup::fullscreen`](README.md#declared-popups)), which the compositor grants a modeless dialog
while its parent has the focus ([windows](../../services/windows.md#layout-and-decorations)). The
browser stays focused beneath it, so the arrows still move the selection and the window shows each
entry in turn over the display. The button then offers to leave; Escape leaves full screen before
it closes the window, and Super+Enter, or focusing another window, leaves too, which the window
follows. While it is full screen, its pane is given the room the screen has, as though a person had
resized it to that, and once it leaves it forgets that size, so it fits what it shows again.

A file is shown as the picture it holds, a pixel of it to a device pixel (an
[image](README.md#images) of `ImageSize::Pixel`), over a status line giving its size in pixels,
its format and its length: `3,840 × 2,160 JPEG, 215 KB`; an animation plays in the same place
([below](#decoding-pictures-and-reading-text)), and a font is shown as a picture of a specimen of
it ([fonts](#fonts)), a PDF a page at a time ([documents](#documents)), and a recording as a
card that plays it ([recordings](#recordings)), a film as its pictures, which play
([films](#films)), an archive as a list of what it holds
([archives](#archives)), and a document kept as a Zip archive as the picture it carries of itself
([documents that carry a picture](#documents-that-carry-a-picture)). A file holding text is shown as that text
in a read-only [editor](editor.md), in the fixed-width face, its long lines wrapped and with a
scroll bar where it is longer than the window, over a status line giving its lines and length:
`Text, 120 lines, 4.2 KB`, or `Text, the first 21,845 lines of 310 MB` when it is only the start.
Anything else, a folder, or a file that is neither, shows a large page or folder, its name, its
size or "Folder", and its modified time. A file with holes gives what it takes on disk after its
size, `1 TB (3.2 GB on disk)` ([allocated size](../../services/files.md#allocated-size)). A
picture that could not be shown says why: too large, unreadable, or no longer there. With nothing selected it says so. Each file but a folder is decoded,
and its contents, not its name, decide what it is; until its answer comes, the window shows nothing,
at the size it had.

The window sizes itself to what it shows (`PreviewWindow::size`, a [fitted dialog](README.md#declared-popups), from `PreviewPane::fit`):
a picture at its size in device pixels, and text wide enough for its longest line and tall enough
for all of it, each with the status line below, or a card 360 by 280 units for anything else. It
first opens once the first file's answer has come (`ready`), at that size, and takes each new size
as the selection moves, placed beside the browser again. Where what it shows would not fit the
screen, as the compositor's [configuration](../../services/windows.md#window-and-buffer-lifetime)
says it would not, the window is as large as the screen allows: a picture smaller, keeping its
proportions, and text wrapped at the width there is room for, scrolling. The compositor makes it
no smaller than a frame can be, so a tiny picture or a line of text is centered or leaves room
below it. A person moving it leaves it where they put it.

Once a person resizes it by its frame, which its [room](README.md#declared-popups) says
(`Room::resized` and `Room::given`), it gives its pane that size (`PreviewPane::give`, as the
[Viewer](../../apps/viewer/README.md#the-window) gives its pane its window's) and keeps it until it
is closed, whichever
file it shows, and shows what it can at that size: text wraps and scrolls within it, and a picture,
an animation, a page or a specimen is made smaller or larger to fit, keeping its proportions
(`ImageSize::Fit`). Each file shown from then on is decoded for that size, the window's content
but for the status line in device pixels, and anything scalable, an SVG, a page or a specimen, is
drawn to fill it rather than at its own size (`Decoding::fill`). What is shown is decoded again
as the size changes where that shows it better (`PreviewPane::redecode`): anything scalable that
would be drawn two pixels or more larger or smaller, on the page it shows, and a picture decoded
smaller than it is that would be shown larger than it was decoded, never past its own size. Since
each step of a person's drag asks again, the owner waits a quarter of a second first
(`Decoding::settle`, `kSettle`), and decodes only if no later step has asked since. Until the new
answer comes the window goes on showing what it had, made larger or smaller, and keeps it if that
answer fails; an animation decoded again starts from its first frame. A picture a document carries
of itself is only ever as large as it is. Opened again, the window sizes itself to what it shows
once more.

The pane decodes nothing itself: it asks its owner to decode each file (`Options::decode`), for
the size it was given or otherwise for as many pixels as the screen has, so a picture larger than
that is shown at that size, and the owner gives the answer back to the pane (`decoded`), an
animation's later frames one at a time (`frame`), the pages a person turns to, which it asks for
through `Options::ask` (`paged`), and where a recording has got to (`played`), so the window and
its pane run in the `declarative controls` host test, which checks their sizes, pages and
recordings too, and decoding again as a person resizes the window or a viewer gives the pane
another size. An answer for a file no longer shown is dropped, and a folder, or the window closing,
stops the decode under way (`Options::stop`). The Files application and the Open service's file
dialogs decode with `ui::files::decode`, which runs `Previewer` as the window host's work; the
Viewer also decodes the file it shows next ahead of showing it, with `decodeAhead` and `present`.

### Decoding pictures and reading text

A preview decodes the picture a file holds, or reads its text, in Previewer
([main.cpp](../../apps/previewer/main.cpp)),
a helper without a manifest that `Previewer` starts for each file shown through a
[restricted launch](../loader.md#restricted-launch) that keeps only `vfs` and whose view is that one
file and the system's fonts, to read, with the audio service, and with at most 1 GB of memory
(`kPreviewerMemory`): it cannot open the log, start a program or see any other file. A helper for a
file whose name gives it a `video/` type in the [registry](../../services/open.md#file-types) may
also open the GPU (`devices:gpu`), to decode the film there ([films](#films)); the entry is
optional, so one whose launcher does not declare it, as Files, the Open service and the Viewer do,
decodes on the processor. Such a helper also keeps `loader`, since libva loads the GPU's VA-API
driver with `dlopen`, which the Loader serves; it may then start programs too, though none able to
do more than it ([bounded launches](../loader.md#bounded-launches)). A helper for a file whose name
gives it a `video/` or `audio/` type may also open the Media service (`media`), optional in the same
way, which starts a [media extension](../media/extensions.md) for a container or codec the system
does not read or decode itself; the extension runs restricted to nothing but its channel to the
helper. The Files application
sees every file a person has, and the Open service draws the system's file dialogs, so neither
parses what a file holds itself, as the [sniffer](../../services/open.md#the-sniffer) keeps the Open
service from reading a file's contents to learn its type. One helper shows one file, so what a
file does to the decoder reaches no other.

The helper serves the `Preview` interface ([preview.capnp](../../apps/previewer/preview.capnp)) on
its startup channel for as long as the preview shows its file, so it can go on giving what the file
holds after the first answer: an animation's frames, a document's pages and a recording's
playing. The program calls `open` with the path, the
most pixels across and down it wants and the window's scale, and ends the helper, closing the
channel, when the preview moves on or closes. The helper decodes with whichever of Skia's decoders
the system has: PNG, JPEG, GIF, WebP, AVIF, BMP, WBMP and ICO, and an SVG is drawn
([below](#svg)). A picture is turned upright as its
EXIF orientation says, and one larger than asked for is made smaller to fit, keeping its
proportions: JPEG decodes smaller itself, by eighths, and the rest decode whole and are drawn
smaller, smoothed through mipmaps. Its colors, and an animation's, are converted from the color
profile the file carries, if it carries one, and from sRGB otherwise, into the space `open` names
with `primaries`, which `ui::files::decode` takes from the window showing the preview, its output's
space where that composes wide, or into sRGB; the answer's pixels say which, and the image the
toolkit makes of them is tagged with it. A font's specimen, an SVG, a document's page and a
recording's cover are sRGB. An AVIF file's primaries and transfer
function count as its profile ([Skia's patch](../../ports/skia/README.md#patches)). A damaged file shows what decoded of it. A
file larger than 128 MB, or a picture of more than 64 Mi pixels as decoded, is too large.

A GIF, WebP or AVIF with more than one frame is an animation. `open` answers its first frame and how
long it shows, and `nextFrame` each frame after it, decoded over what the frames before it left as
the file says, then made smaller and turned as a picture is. After the last frame come the first
again, as many times as the file says it repeats, which for most is for ever. A frame shows for the
time the file gives it, except that one of 10 ms or less shows for 100 ms, as browsers show them,
since many GIFs give 0. `Previewer::nextFrame` asks the helper for each frame as the one before it
is given, so it decodes while that one shows, and answers it once it is due; a frame that took
longer to decode than the one before it showed is given at once, and those after it are timed from
it. Each frame comes in pages of its own, which the program maps as it does a picture's.
`ui::files::decode` gives the window each frame, which shows it in the last one's place, until the
preview moves on. The status line says the picture is animated.

A file no decoder takes is text if it holds no NUL byte and no more than one byte in a hundred is
not UTF-8 or is a control character other than white space, backspace and escape, so a text in
another encoding or a log with a few terminal sequences still shows, those bytes as the replacement
character. The helper gives at most the first MB of it (`kLargestPreviewText`, cut where a
character begins), saying when there was more, without a UTF-8 byte order mark and with each
`\r\n` or lone `\r` made a newline. Of a file larger than 128 MB only that first MB is read, for
its text; a picture that large is too large. An empty file is neither. Text in UTF-16 is not recognized.

The helper answers with what the file is shown as (a picture, an animation or text), the format, the
picture's own size and the pixels, upright and 32-bit premultiplied in the system's order (Skia's
N32), in pages it hands over to be read, or with the format `Text` and the text's length in the same
way. The answer is checked as anything from outside the program is: the pages hold only pixels, or
the text, and the answer's layout must fit their size and the size asked for, as the text's length
must fit them and the most a preview reads. The program maps them read only as an `SkImage`, which
unmaps them as it goes. A helper that has not answered a call within ten seconds of being asked is
ended. Showing another file ends the helper of the one before, whose decode, if it is under way,
answers `Stopped`, as `stop` does, so a selection moving quickly through a folder decodes only where
it stops. A file the program does not see, or that is not there, is `Missing`, and one that is
neither a picture nor text `Unknown`.

### SVG

A file beginning, after any XML declaration, doctype or comments, with markup that holds an `<svg>`
element in its first four kilobytes is drawn by Skia's SVG renderer
([svg.cpp](../../apps/previewer/svg.cpp), [the port](../../ports/skia/README.md#svg)) as a picture,
format `SVG`: at the size its `width` and `height` give, a CSS pixel to a logical unit, at the scale
`open` gives, or smaller to fit what was asked for, or with `fill` as large as fits it. One sized in
percentages, or not at all, is drawn
at its view box's size, or at CSS's default of 300 by 150 without one. Its text is drawn in the
system's fonts with Skia's primitive shaper, which shapes no complex scripts. Nothing it links to,
an image or a font in another file, is loaded. Markup that does not parse as an SVG is shown as
text, as other XML is.

### Fonts

A file no picture decoder takes that begins as a TrueType or OpenType font, or a collection of
them, is shown as a specimen of the font ([font.cpp](../../apps/previewer/font.cpp)), its first face
for a collection, drawn by the helper as a picture on white: 640 logical units across at the scale
`open` gives, or smaller to fit what was asked for, or with `fill` as large as fits it. A font with Latin letters shows its alphabet,
capitals and small letters, its digits and some punctuation, where it has them all, and then "The
quick brown fox jumps over the lazy dog" at 12, 18, 24, 36, 48 and 72 units, each cut off at the
right margin. A font without them shows, at those sizes, the first sentence of a list in Greek,
Cyrillic, Hebrew, Arabic, Devanagari, Thai, Japanese kana, Chinese and Korean that it has every
character of, and a font with none of those, such as one of symbols or emoji, the first 64
characters it has, eight to a row. Text is shaped with HarfBuzz, which takes the script and its
direction from the text, and drawn with Skia's FreeType typeface, color glyphs in color. The window
shows it a pixel to a device pixel, as a picture, and its status line names the font's family and
its style, as its weight and slant say, then the kind of font and the file's length:
`Cousine Regular, TrueType font, 523 KB`. A font FreeType does not read, such as WOFF, which the
system's FreeType is built without, is shown as a file.

### Documents

A file holding a PDF (`%PDF-` within its first kilobyte) is shown a page at a time, each drawn by
[PDFium](../../ports/pdfium/README.md) in the helper ([pdf.cpp](../../apps/previewer/pdf.cpp)), on
white, a point to 4/3 of a logical unit at the scale `open` gives, as a page shows on the web at
100%, or smaller to fit what was asked for, or with `fill` as large as fits it. `open` answers the
page it was asked to draw first (`page`, the first unless the window is drawing the page it shows
again at a new size, and the last for one past it), the number of pages and the title the
document's information gives, and `page` draws any other, which
`Previewer::page` asks for. The window shows the page as it shows a picture, with its status line
saying which page it is, `Page 2 of 12, PDF, 1.2 MB`, after buttons going to the page before and
the page after (`PreviewPane::turn`), each enabled while there is one. They ask the owner through
`Options::ask`, which `ui::files::ask` answers with the page, given to `paged`; a person pressing
again before a page arrives asks for the one after that, and only the page asked for last is shown.
A page that could not be drawn leaves the one before.

Annotations are drawn as their stored appearances, form fields among them. PDFium is built without
a JavaScript engine, so a form's scripts do not run. A font the document names without embedding it
is looked for in the system's fonts, `/Desktop/Fonts`, which `Previewer` lets the helper read as
well as the file, and otherwise drawn with PDFium's own; a person's fonts are not offered to it. A
document that cannot be opened without a password is `Locked`, which the window says, and one that
does not open is `Failed`.

### Recordings

A file holding a recording, as its contents rather than its name say, is shown as what its tags
call it and played by the helper itself ([sound.cpp](../../apps/previewer/sound.cpp)): WAV and
AIFF, FLAC and MP3 through [dr_libs](../../external/dr_libs), compiled into Previewer with the
media engine ([dr_libs.cpp](../media/dr_libs.cpp)), and Ogg
Vorbis and Ogg Opus through [libvorbisfile](../../ports/libvorbis/README.md) and
[opusfile](../../ports/opusfile/README.md). An MP3 must begin with its ID3v2 tag or a frame header.
`open` answers the format, the title, artist and album its tags give (ID3v2.3 and 2.4 frames, an
AIFF or WAV file's INFO list, or the Vorbis comments FLAC, Vorbis and Opus carry), how long it plays,
and the picture it carries, its front cover where it says which that is, drawn at most 200 logical
units on its longer side. A recording with more than two channels plays its first two, which are the
front left and right in the usual layouts. A recording kept in a container the
[media engine](../media/README.md) reads, AAC or Opus in an MP4 file (fragmented or not), AAC, Opus
or Vorbis in a WebM or Matroska file, or AAC in ADTS frames, is played through the engine instead,
named by an MP4 file's tags, with its format the codec's, such as `AAC`.

The helper plays it through the [audio service](../../services/audio.md), which the restricted
launch lets it open, so the samples never reach the program showing the preview; the Files
application and the Open service declare `audio` so they can let it. `play` connects when first
asked, configures a stream at the recording's own rate, and keeps up to four buffers of up to 1,024
frames queued while it plays; `pause` stops queuing, so what is queued, a few hundredths of a
second, still plays; `seek` takes effect once what was queued before it has played. `playback`
answers where it has got to, counted as frames the service has taken, whenever something changes:
a quarter of a second more played, playing, pausing, seeking or reaching the end. A recording that
reached its end plays from the start again when asked to.

The window shows a recording as a card 400 units wide: the cover, or a page without one, the title
in the heading face (the file's name when its tags give none), the artist and album, and a button
playing and pausing it, a play or pause symbol for what pressing it does, beside a slider going
through it and the time played and how long it is, over a status line giving the format, the length and the file's length: `MP3, 4:05, 4.2 MB`.
`ui::files::decode` starts it playing as soon as it is shown, as Quick Look does, and follows
`playback`, giving each answer to the window's `played`. The button and the slider ask through
`Options::ask`. After them comes the volume: a speaker that mutes and unmutes it, shown struck
through while muted or turned all the way down, and a slider from 0 to 100 percent of the way up
the same decibel scale as the system's volume ([gainOf](../../user-include/audio/volume.h)), 100,
as it was recorded, by default. How loud the pane plays lasts from file to file
(`PreviewPane::volume`, `muted`, `level`); before a recording or film starts playing it is told how
loud to play (`Preview.volume`, `audible`), and a change reaches what plays at once. The helper
sets its audio stream's own gain, so the system's volume still applies over it. The preview window
keeps it while its program runs; the Viewer keeps it in its settings (`Options::leveled`). Where there is no audio output, as on a machine with no sound device, the controls
give way to "There is no sound output to play it on." until something plays. Showing another file
ends the helper, and with it the sound.

A keyboard's [media keys](../../services/windows.md#media-keys) play and pause what the preview
window plays, and stop it at its start (`PreviewPane::press`). The window's owner reports
`PreviewPane::media` to its `window::MediaSession` each time it declares the window.

### Films

A file holding a film, in a container the [media engine](../media/README.md) reads and a codec it
decodes, H.264, HEVC, VP8, VP9 or AV1 in an MP4, QuickTime, WebM or Matroska file, is shown as its pictures, played by the helper
([movie.cpp](../../apps/previewer/movie.cpp)), which reads the file where it is rather than whole,
since a film is often far larger than the 128 MB a picture may be. `open` answers its first
picture, upright as the file says to turn it and no larger than asked for, its size, how long it
lasts, and its format, the container and codecs (`MP4, H.264, AAC`); a film in a codec the system
does not decode answers `unknown` with its format, which the card shows.

A thread of the helper's own decodes the pictures that follow, a few ahead, and keeps each for the
surface the film is shown on (below), and the helper commits each to it once the film's clock
reaches it, a picture the clock has passed giving way to the next once that is due too. A 4:2:0
picture not turned goes to the surface as its samples, at its own size
([video samples](../../services/windows.md#buffers-of-video-samples)), NV12 or P010 as its depth
says, with its matrix and range, and the compositor makes colors of them and scales them as it
draws them. The surface is described with the film's primaries and HDR curve
([color](../media/README.md#what-a-pictures-colors-are)). Where the GPU decoded it, the helper attaches the memory it was decoded into to the
surface the first time a picture is decoded there, and from then on commits that buffer for each
picture decoded into it, holding the picture from the decoder until the compositor stops reading
it, so nothing is copied; where the compositor takes no such buffer, as where it composes on the
CPU, it reads the picture back from the GPU instead and commits a buffer it acquired, as for one
decoded on the processor. Any other is drawn
into pixels: on the processor at its own size, which takes no scaling arithmetic, and on the GPU at
the surface's size, or its own where that is smaller, the GPU scaling it as it makes its colors. A
picture the clock has passed so far that the next is due too is decoded but not drawn, so decoding
that falls behind catches up by drawing less, still drawing one at least every quarter of a second,
and a film paused or ended stops at the picture where its clock stands. The clock is the position of
the sound being heard while it plays, by the [latency](../../services/audio.md#latency) the audio
service gives ([soundclock.h](../../apps/previewer/soundclock.h)), and the system's clock otherwise:
before
the sound has caught up with a seek, after it has ended, and where there is no audio output, where
the film plays silently. The sound plays as a recording's does. `seek` goes to the last picture
decoding can begin with, shows it at once, decodes on to the time asked for, and shows that picture
at once too, so a slider dragged through a paused film shows where it is. `playback` answers as a
recording's does, from the film's clock. A film ends once its length, its pictures' or its
sound's, whichever is longer, has passed and its sound has stopped, and plays from the start again
when asked to.

The first picture, and those that follow until the film first plays, are decoded on the processor.
As it first plays, the helper opens a decoder on the GPU
([decoding on the GPU](../media/README.md#decoding-on-the-gpu)), where its codec and the GPU allow,
on a thread of its own, since that loads the VA-API driver, and the decoding thread changes to it:
it decodes again from the key picture before the last picture it gave, showing none up to that one,
and goes on from there. A decoder on the GPU that refuses a packet, fails to draw a picture, or
takes 128 packets in a row without giving one, before it has drawn a picture, is replaced by the
processor's again the same way; once it has drawn one, the processor's decoder goes, with the
memory it holds. So a film decoded ahead and never played, as the Viewer's next, opens nothing on
the GPU, and one that plays holds a GPU context until its helper ends. Changing over from a
position far after a key picture, as after seeking a paused film before playing it, costs as much
decoding as a seek there does.

The window shows a film's picture, a pixel to a device pixel, or smaller to fit, keeping its
proportions, on black, over a status line giving its size, format, length and the file's length:
`320 × 180 MP4, H.264, AAC, 0:01, 41 KB`. Its controls, a recording's button, slider and times, lie
over the foot of the picture on a [HUD panel](README.md#layers), as the desktop's own dark,
translucent surfaces are drawn, so the film fills the room they would take beside it. Once it has
played for three seconds with the pointer still, the controls hide, and the cursor with them where
it is over the film; moving the pointer over the film brings both back, as do pausing, seeking and
reaching the end. The film's own playing is what is timed (`PreviewPane::resting`), so the host
tests time it without a clock and a film that stalls keeps its controls. A preview window is at
least wide enough for them, 400 units, and tall enough that they cover only part of the film.

`ui::files::decode` gives the pane's picture an `Embedded` ([images](README.md#images)), so whichever
window lays the picture out, the preview window rather than the browser's that owns it, embeds a
surface beneath it ([embedded surfaces](../../services/windows.md#embedded-surfaces)), and hands it
to the helper (`Preview.present`), then plays the film, whose pictures the helper commits to the
surface as they are due. The window draws only the first picture, until the helper's `playback`
says a picture shows on the surface (`Playback::showing`), and from then on leaves the picture's area
transparent for the surface to show through, drawing its controls over it, so it draws none of the
pictures that follow, and a person resizing it makes the pictures larger or smaller without decoding
them again. The surface is the only way a film's pictures are shown: where the window cannot embed
one or the helper refuses it, which is an error that the log reports, the film does not play, and
the pane shows its first picture under a line saying it could not be shown playing, where its
controls would be.

An owner with a HUD of its own, as the [Viewer](../../apps/viewer/README.md#the-window) has, sets
`Options::controls` false: the pane then lays no controls over a film and leaves them off a
recording's card, nor hides the cursor, and the owner lays `PreviewPane::controls` on its HUD
instead, while `plays` says there is something to play and `foot` how tall the status line is that
its HUD keeps above.

### Documents that carry a picture

A Zip archive that is a document kept as its parts, or a comic book kept as its pages, is shown as
the picture it carries of itself ([thumbnail.cpp](../../apps/previewer/thumbnail.cpp)), read out of
the archive with libarchive and decoded as any picture is, rather than as a list of its parts:

| What | How it is known | Its picture | Its title |
|---|---|---|---|
| Office Open XML: `Word document`, `Excel workbook`, `PowerPoint presentation`, `Visio drawing` | `[Content_Types].xml`, and its main part | `docProps/thumbnail.jpeg` or `.png`, which Office saves only when asked to | `dc:title` in `docProps/core.xml` |
| OpenDocument text, spreadsheet, presentation or drawing | its `mimetype` part | `Thumbnails/thumbnail.png`, which LibreOffice always saves | `dc:title` in `meta.xml` |
| `EPUB book` | its `mimetype` part | the cover its package file names: the item whose properties say `cover-image`, or the one its `cover` meta names | `dc:title` in its package file |
| `iWork document` | its `Index/` parts | `preview.jpg`, or `QuickLook/Thumbnail.jpg` | |
| `comic book` | pictures alone, with perhaps a `ComicInfo.xml` | the first picture by name | |

The package files are read with [Expat](../../ports/expat/README.md). The window shows the picture
as it shows any, with a status line giving the title, if there is one, the kind and the file's
length: `Report, Word document, 48 KB`. A document carrying no picture, as most Word documents do,
or one whose picture does not decode, is shown as a file whose card says its kind before its length.
Office's own EMF and WMF thumbnails are not drawn.

### Archives

A file [libarchive](../../ports/libarchive/README.md) recognizes as an archive
([archive.cpp](../../apps/previewer/archive.cpp)), tried after everything above but text, and that
is not a document carrying a picture ([above](#documents-that-carry-a-picture)), is shown as
a list of what it holds, read from its entries' headers without extracting anything: each entry's
path within it, whether it is a folder, and its size and modified time where the archive gives them,
in the archive's order. The format is the archive's and the compression around it, if any: `ZIP
archive`, `7-Zip archive`, `tar archive, xz`. At most the first 5,000 entries are listed
(`kLargestListing`), or as many as fit in a MB of listing, and a damaged archive lists those before
the damage; either says it holds more. Listing a compressed tar decompresses as far as its last
header, so a large one takes as long as that does, within the ten seconds a helper is given.

The helper gives the listing as text, a line for each entry with its type, size, time and path
separated by tabs, from whose path it takes any control character; the program reads it back into
`Preview::entries`, leaving out a line it cannot read. The window shows the entries in a table of
their names, sizes and times, 560 units wide and as tall as the entries, within the screen, over a
status line giving the format, how many entries there are and the file's length:
`tar archive, gzip, 3 items, 4.2 KB`, or `the first 5,000 items`.

The suite's `usePreviews` decodes a PNG at its own size and smaller, a JPEG reduced and one its
EXIF orientation turns, a BMP and an animated AVIF, plays an animated GIF that repeats, checking
each frame's color and that they keep to their durations, and one that ends after its last frame,
shows specimens of a Latin font, one filling the size asked for, an Arabic one and an emoji one,
draws two pages of a PDF, one asked to be drawn first and filling the size asked for, its text in a
font it does not embed and one locked by a password, draws an SVG with a size, one with only a view
box, one with text and one filling the size asked for, checks XML that is not
SVG is text, shows the thumbnails a Word and an OpenDocument text carry, an EPUB's cover and a comic's first page,
says what an Excel workbook without one is, lists a Zip, a 7-Zip and tar archives in gzip, bzip2, xz and Zstandard, written by libarchive, and
one too long to list whole, opens a recording in each format it plays, made by [recordings.cpp](../../apps/testsuite/recordings.cpp) (FLAC in verbatim frames, MP3
as frames of silence, Vorbis and Opus with the system's encoders), checking its tags, length and
cover and that it seeks, and where the machine has a sound device plays each to its end, reads text with a byte order mark
and each line ending and the start of a long one, and checks a file holding NUL, a missing file and
a decode another overtakes.

## Limitations

- What was replaced is put back with the capitals the file that replaced it had, where they differ.
- A file dialog opens or chooses the entry the keyboard is on, not every entry selected.
- A file that fails to copy cannot be tried again from the notice. Closing a file dialog during a
  paste or delete cancels it without asking.
- A preview of a document other than a PDF shows only the picture it carries, if any, never its
  text.
- A preview never shows a picture at more than its screen's pixels, nor a picture a document carries
  at more than its own, so zooming in is not possible.
- A film's pictures are decoded and drawn on the processor, and copied to the program showing them;
  what the [media engine](../media/README.md#limitations) does not read or decode is not shown.
