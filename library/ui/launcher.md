# Launchers

A launcher is a searchable tree of menus and actions shown in a dark, translucent surface: a search
field over a list of rows. The Shell's [launcher](../../apps/shell/launcher.md), which starts
programs and stops the machine, is one, and so is every application's
[menu](#application-menus). This file is the behavior every launcher shares and the library code
that implements it.

## Behavior

A launcher opens at the top of its tree, showing its menus and actions in the tree's order, with
separators between the groups the tree divides them into. Choosing a menu, with the arrow keys and
Enter or by clicking, replaces the list with that menu's contents.

Inside a menu, a back button left of the search field goes up a level, as do a mouse's back button
and a touchpad's two-finger swipe back ([commands.md](commands.md#standard-ids) says what makes
one). Each leaves any search, clearing the field, since it was begun from the menu being left; the
forward button and a swipe forward do nothing. The back button takes no focus from the field.

Typing filters at any time and from any level: the search field always has the keyboard, and the
list shows every match in the whole tree, each with the menu it lives in ("Power"). Menus match as
well, so "pow" offers **Power ›**. Enter chooses the selected row, which is the top match until the
arrow keys move the selection. A menu kept out of search from elsewhere (`Item::searched`) is found
by its own name only; while it is open, typing searches it alone, its matches in its own order
within each tier.

| Key | Effect |
|---|---|
| Up, Down, Ctrl+P, Ctrl+N | Move the selection, wrapping and passing over separators; focus stays in the field |
| Enter | Choose the selected row; on a menu, open it |
| Right with an empty field | Open the selected menu |
| Left, Backspace or Ctrl+H with an empty field | Go up a level |
| Escape with something typed | Clear the field, staying in the open menu |
| Escape with an empty field | Close, from any level |
| Ctrl+Shift+P, Shift+Delete | What the selected row's `Item::pin` and `Item::forget` do, staying open; the field's for a row without them. The row that takes a forgotten one's place is selected |

Choosing an action closes the launcher, as does a click anywhere else, which takes its focus. Rows
never take keyboard focus from the field. While browsing, a row shows the keys that choose it
without the launcher, such as "Super+,", where a search result shows its menu instead. A search
shows no separators.

A launcher asks to be as tall as all its rows, growing and shrinking as typing changes them. Where
the compositor gives it less room than that, below a window's caption icon or above the bottom of
the screen, it shows the rows that fit, those at its ends cut off there, and a scroll bar beside
them: a thumb in a channel, which can be dragged, or pressed beside to bring it to the pointer. The
wheel or a touchpad scrolls them by the distance moved, as it does a
[scroll region](README.md#interaction). The rows scroll to keep the selected one whole in view, and
the selection moves with them when they are scrolled away from it.

An action that cannot run now (`Item::enabled`) is shown grayed; choosing it does nothing, and it
stays open. One that turns something on and off (`Item::checked`) shows a box in place of its
picture, checked while it is on, or a radio button, filled while it is on, when it is one of a set
of which one is on (`Item::radio`). Both states reach an accessibility provider.

### Matching and order

Matching ignores case. A row's score is its best tier, best first:

1. The text is the row's whole name.
2. The text is a prefix of the name.
3. The text is a prefix of a later word in the name.
4. The text is a prefix of one of the row's keywords or of a later word in one, so "reboot" finds
   Restart.
5. The text's characters appear in order in the name ("sttg" finds Settings).

Within a tier, rows that can run come before those that cannot, then rows are ordered by usage
history, then applications before other rows, then alphabetically. Browsing a menu without typing uses the menu's own order, so history never reorders
a menu.

History is kept per row identity, a key stable across runs and unique in the tree, as a count and a
last-used time that counts half as much for each 30 days since. A row, or a menu around it, can keep
none (`Item::recorded`), as the Shell's Clipboard menu, whose rows are copies, does. It records choices made in that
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
| Model | [model.h](../../user-include/ui/launcher/model.h) | The tree (`Item`), matching, ordering, history, confirmation and keys, and `place`, which makes a tree with submenus from a list naming each entry's menu. Pure policy, tested on the build machine (`launcher model`) |
| Rows | [rows.h](../../user-include/ui/launcher/rows.h) | `RowControl`: a picture, icon, box or radio button, the name, a detail and a menu's arrow, and for a taller row, a note below the name; `SeparatorControl`; `ListControl`, which places the rows in view and takes the wheel; `ScrollBarControl`, the flat scroll bar; and `BackControl`, the back button |
| Panel | [panel.h](../../user-include/ui/launcher/panel.h) | The field over the rows, the height to ask for and the scrolling within what was given, the keys taken before the field sees them, and history's file |
| Application menu | [menu.h](../../user-include/ui/launcher/menu.h) | A panel shown as a window's menu; see below |

A `Panel` is what an owner shows. It builds its content each time the owner's view is built, for
the height its surface was given, says the size the surface should ask for, and answers keys
through `Panel::accept`, which the owner installs as its surface's `intercept` and which also
takes the side buttons and swipes. It asks its owner, through `Panel::Hooks`, to rebuild, to close, to run a
command, and to give each row its picture, which only the owner knows. Its colors are the HUD
palette of a surface over windows, `ui::hudColors` with `HudSurface::Popup`
([style.md](style.md#hud-surfaces)), and it is drawn into a
[translucent](../../services/windows.md#translucent-windows) buffer; what is behind is not blurred.

## Application menus

An application's commands are in its windows' menus: there is no menu bar, and an application
offers no other menu of its own. A window's menu is a launcher over the window's
[commands](commands.md), a row for each in the order they are declared, in the submenus and groups
they declare ([commands.md](commands.md#menus)), with the keys that run it, grayed while it is
disabled and with its box or radio button if it is a toggle, and with the typing, keys, matching,
history and confirmation above.
It is asked for by the window's caption icon and by Super+M, which the compositor sends the window
as `menu` requests, and the compositor places it with its top left corner just below the caption
icon ([Window menus](../../services/windows.md#window-menus)). A second request closes it, as do
choosing an action, Escape with nothing typed and a click anywhere else.

`ApplicationMenu` is one, for any window: one the program draws itself, as the Terminal does, or
one a `WindowHost` draws. The program gives it the window's `Commands`, which it follows as they
change, and passes its window's events through `accept` before handling them; `accept` takes the `menu` requests, so the program need
not know them. A request from a press on the icon that closed the menu (`dismissedPopup`) leaves it
closed, so the icon closes the menu as well as opening it. The menu opens its fonts and pictures the
first time it is shown, draws in the HUD palette of the appearance the program passes it
(`restyle` after a change), and grows and shrinks with its rows through `Window::setSize`, which
the compositor grants only as far as the room below or above the icon goes, as it does any popup's.
Its history is kept in `/User/State/<program>/Menu.json`.

The Super+, request for an application's settings, `settings`, is not the menu's: it is the
chord of the application's **Settings** command ([commands.md](commands.md#keys)), which its menu
lists with the rest.

The suite's `useApplicationMenu` opens, closes and chooses from one over a real window, built from
commands, one of them disabled, one a toggle after a separator, and a submenu too tall for the
screen, which scrolls, and whose back button goes up to the top.

## Limitations

- A row's selection is not reported to accessibility (`Semantics` has no selected state).
- The Shell's launcher shows the compositor's keys as text it writes beside its rows; nothing
  checks that text against the compositor's bindings. An application's menu shows the keys its
  commands are bound to.
- The suite cannot press the caption icon or the keys that ask for an application menu; those are
  tested on the build machine, in the compositor's frame, seat and shortcuts tests.
- An item has no picture of its own, only what the owner's `look` hook gives its row, or the box or
  radio button of a toggle.
- The scroll bar has no arrows, and a press beside its thumb brings the thumb to the pointer rather
  than paging; the keys move the selection instead.
