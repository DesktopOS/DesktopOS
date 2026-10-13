# Launchers

A launcher is a searchable tree of menus and actions shown in a dark, translucent surface: a search
field over a list of rows. The Shell's [launcher](../../apps/shell/launcher.md), which starts
programs and stops the machine, is one. This file is the behavior every launcher shares and the
library code that implements it.

## Behavior

A launcher opens at the top of its tree, showing its menus and actions in the tree's order.
Choosing a menu, with the arrow keys and Enter or by clicking, replaces the list with that menu's
contents.

Typing filters at any time and from any level: the search field always has the keyboard, and the
list shows every match in the whole tree, each with the menu it lives in ("Power"). Menus match as
well, so "pow" offers **Power ›**. Enter chooses the selected row, which is the top match until the
arrow keys move the selection.

| Key | Effect |
|---|---|
| Up, Down | Move the selection, wrapping; focus stays in the field |
| Enter | Choose the selected row; on a menu, open it |
| Right with an empty field | Open the selected menu |
| Backspace with an empty field | Go up a level |
| Escape | Clear the field; if it is empty, go up a level; at the top, close |

Choosing an action closes the launcher, as does a click anywhere else, which takes its focus. At
most ten rows are shown, scrolled to keep the selected one in view; the wheel scrolls them. Rows
never take keyboard focus from the field. While browsing, a row shows the keys that choose it
without the launcher, such as "Super+,", where a search result shows its menu instead.

### Matching and order

Matching ignores case. A row's score is its best tier, best first:

1. The text is the row's whole name.
2. The text is a prefix of the name.
3. The text is a prefix of a later word in the name.
4. The text is a prefix of one of the row's keywords or of a later word in one, so "reboot" finds
   Restart.
5. The text's characters appear in order in the name ("sttg" finds Settings).

Within a tier, rows are ordered by usage history, then applications before other rows, then
alphabetically. Browsing a menu without typing uses the menu's own order, so history never reorders
a menu.

History is kept per row identity, a key stable across runs and unique in the tree, as a count and a
last-used time that counts half as much for each 30 days since. It records choices made in that
launcher only, at most 256 rows, in a file of its owner's [program state](../settings.md#program-state); nothing
is written there until the file has been read, since the user volume may attach after the owner
starts. A launcher may keep none.

### Destructive actions

An action can be marked destructive. Chosen by browsing to it, it runs at once. Reached through a
search, the first Enter turns the row into a confirmation ("Shut Down?", "Press Enter again") and
only a second Enter runs it, so typing a letter and pressing Enter can never run it on its own.
Moving the selection or typing forgets the confirmation.

### Commands

A launcher may also offer what is typed as a command, in a **Run** row; only the Shell's does, and
[its launcher.md](../../apps/shell/launcher.md#running-a-command) describes it. Without commands,
history's remembered commands are not offered either.

## Code

| Piece | Header | What it is |
|---|---|---|
| Model | [model.h](../../user-include/ui/launcher/model.h) | The tree (`Item`), matching, ordering, history, confirmation and keys. Pure policy, tested on the build machine (`launcher model`) |
| Rows | [rows.h](../../user-include/ui/launcher/rows.h) | `RowControl`: a picture or icon, the name, a detail and a menu's arrow |
| Panel | [panel.h](../../user-include/ui/launcher/panel.h) | The field over the rows, the scrolling, the keys taken before the field sees them, and history's file |

A `Panel` is what an owner shows. It builds its content each time the owner's view is built, says
the size the surface should be, and answers keys through `Panel::key`, which the owner installs as
its surface's `intercept`. It asks its owner, through `Panel::Hooks`, to rebuild, to close, to run a
command, and to give each row its picture, which only the owner knows. Its colors are the HUD
palette, `ui::hudColors` ([style.md](style.md#hud-surfaces)), and it is drawn into a
[translucent](../../services/windows.md#translucent-windows) buffer; what is behind is not blurred.

## Limitations

- A row's selection is not reported to accessibility (`Semantics` has no selected state).
- A row's shortcut is text the owner writes; nothing checks it against the keys that answer it.
- An item has no picture of its own, only what the owner's `look` hook gives its row, and nothing
  marks one as checked or disabled.
