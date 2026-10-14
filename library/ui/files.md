# Browsing files

The [Files application](../../apps/files/README.md) and the system's open and save dialogs are one
implementation in `libui.so`, under `desktop::ui::files`:

| Part | Header | What it does |
|---|---|---|
| Browser | [browser.h](../../user-include/ui/files/browser.h) | Holds a folder's listing, its sort, filter, selection and history, and declares the toolbar, address bar, [table](README.md#tables) and status line that show them. |
| FileDialog | [dialog.h](../../user-include/ui/files/dialog.h) | A Browser with a file name, a choice of file types, and Open or Save and Cancel, declared as a [dialog](README.md#declared-popups) of the owner's window. |
| Listing, settings, keys | [listing.h](../../user-include/ui/files/listing.h) | Lists folders through the filesystem services, follows `system.files`, answers a browser's keyboard shortcuts, and wires all three into a `SystemFileDialog`. |

The Browser and FileDialog read nothing themselves: navigation asks the owner to list a folder
(`Browser::Options::load`) and the owner hands the listing back (`Browser::listed`). That keeps them
in the `declarative controls` host test ([controls_test.cpp](../../apps/settings/controls_test.cpp)),
which gives them listings by hand, while [listing.cpp](listing.cpp) holds what needs the running
system.

## Browsing

A Browser shows one folder. Its toolbar has Back, Forward and Up, then an address bar showing the
folder's path; typing a path there and pressing Enter goes to it, relative to the folder shown, with
`.` and `..` resolved. A path naming a file shows its folder with the file selected. A path that
cannot be listed leaves the folder as it was and the status line says why. Back and Forward go
through the folders shown, and Up shows the folder holding this one with this one selected. Alt+Left,
Alt+Right and Alt+Up do the same, as does Backspace when focus is not in a text field, and F5 lists
the folder again; a window host's intercept passes events to `Shortcuts` for these.

The table has Name, Size and Modified columns. Folders always come before files, whichever column
the table is sorted by and whichever way; within each, names compare ignoring case (then by case, so
the order is the same every time), and ties in size or time go by name; descending turns all of that
around. The table starts sorted by name, A to Z, and pressing a column's header sorts by it or turns
the order around. Sorting keeps the selected entry selected. Sizes are in units of 1024 with one
decimal below ten (`1.5 KB`, `12 KB`), and times are the local date and minute. Opening a folder, by
double-clicking it or pressing Enter, shows it; opening a file goes to the owner's `opened`.

A listing comes from `Directory.list` in batches, so a folder costs one walk and a call per batch
rather than a call per name. A symbolic link is shown as a folder when what it names is one, which
takes a walk per link. Listings arrive as the window host's
[asynchronous work](README.md#window-host): the host draws the folder when it arrives, and a listing
for a request a later navigation replaced is dropped. The folder shown is not watched; F5 lists it
again.

### Hidden files

Names beginning with a dot are hidden by the Unix convention; no volume here records a hidden
attribute. They are shown unless `system.files.showHidden`, schema
[files.json](files.json), says otherwise. The setting is shared by the Files application, whose
window menu changes it, and every file dialog, and each follows changes to it as they are saved. The
status line counts the hidden entries left out.

## Dialogs

A program shows an open or save dialog by keeping a `SystemFileDialog`, calling `show` with a
request, and attaching `popup()` to an element of its window host's declaration while `shown()`:

```cpp
ui::files::SystemFileDialog dialog(executor, host);

dialog.show({.mode = ui::files::FileDialog::Mode::Open,
             .path = current,
             .filters = {{"Pictures", {"png", "jpg", "jpeg", "bmp"}}},
             .chosen = [&](std::string path) { use(path); }});

// In the host's view:
if (dialog.shown()) {
  root.popups.push_back(dialog.popup());
}
```

The dialog is a [declared dialog](README.md#declared-popups) of the owner's window, 600 by 420 units,
holding the Browser's toolbar and table, a File name field, a Files of type list, a status line, and
Open or Save beside Cancel. It starts in the request's folder, or the folder of the file it names
with that file selected, or in its home folder, `/Home` by default, when that cannot be listed.
Choosing a type shows only the files it matches, by extension and ignoring case; folders are always
shown, and "All files" is always offered last.

Selecting a file puts its name in the File name field. Open or Save, which Enter presses, acts on
that name: a folder's name opens the folder; a name with a slash goes to that path's folder; Open
chooses a file in the folder and refuses a name that is not there; Save chooses a new name at once,
and for an existing file first asks, in a dialog of the dialog, whether to replace it. Double-clicking
a file does what Open or Save would with its name. Cancel, Escape and the dialog's close button
close it without a choice. Save does not add an extension.

The dialog runs in the program's process and returns a path, which the program then opens with its
own access. A dialog that hands back a capability for only the chosen file, so a program need not
reach the rest of the filesystem, is a [proposal](../ui.md#shared-platform-work); every program
reaches the whole namespace today.

## Limitations

- Only the details view exists, with one selection; there is no icon view, multiple selection,
  renaming, copying, moving, deleting or drag and drop.
- Columns cannot be resized.
- The folder shown does not update when its contents change until it is listed again.
- Files cannot open anything yet: there are no file associations, so the Files application says so
  in its status line.
