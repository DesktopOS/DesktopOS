# Commands

A command is something a window can be asked to do, such as Save or Show Hidden Files. A window
declares each of its commands once, in one place, and everything that offers them reads that
declaration: its [menu](launcher.md#application-menus) has a row for each, its keys run them, the
Shell's launcher finds them while it is the current window, and holding Super shows the keys that
run them. Nothing else says what a command is called or which keys run it, so the keys a menu row
shows are the keys that run it.

## Declaring

A [`Command`](../../user-include/ui/commands.h) has:

| Field | |
|---|---|
| `id` | Stable across runs and unique in the window: lower-case letters, digits and hyphens, as `save-as`. What remembers or runs a command from outside the window, such as the menu's history, knows it by |
| `title` | As a menu shows it: `Save As…` |
| `menu` | The submenu of the window's menu it is in, as `View`, or empty for the menu itself; see [Menus](#menus) |
| `separated` | Whether a separator comes before it in its menu |
| `keywords` | Other words a search finds it by, as `reload` for Revert |
| `chord` | The keys that run it, or none; see [Chords](#chords) |
| `enabled` | Whether it can run now. A disabled command is shown, grayed, but neither its keys nor its row run it |
| `checked` | For a command that turns something on and off, whether it is on, which its row shows with a box, checked while it is on; empty for any other |
| `radio` | With `checked`, it is one of a set of which one is on, as the Editor's keys are, and its row shows a radio button instead of a box |
| `destructive` | Found by a launcher's search, it asks for a second Enter ([launcher.md](launcher.md#destructive-actions)) |
| `repeats` | A held chord runs it again with each repeat, as Back does; otherwise a repeat does nothing |
| `run` | What it does |

A window's [`Commands`](../../user-include/ui/commands.h) are built from their declaration, a
function returning them as the program's state has them now, the way a
[window host](README.md#window-host) builds its view from `view`. `refresh` builds them again,
and a [`WindowHost`](../../user-include/ui/host.h) given them (`Options::commands`) refreshes them
with every rebuild of its view. So a command's state is plain data in the declaration, read from the
program's state each time, as a control's is: Files declares Copy enabled while its table has focus
and something is selected, and Show Hidden Files checked while hidden files show. A program that
draws itself refreshes its commands after anything they depend on changes.

A command runs when its keys are pressed, its menu row is chosen, or anything else asks by its id
(`Commands::run`); a disabled one does not run, however it is asked. Watchers hear the commands
change and a command run (`Commands::watch`): the window host rebuilds after a command runs,
wherever it was asked from, and the menu follows the commands as they change.

## Menus

A window's [menu](launcher.md#application-menus) lists its commands in the order they are
declared. One whose `menu` names a submenu is listed in that submenu instead, and the submenu has a
row of its own, opening it, where the first command declared in it would be; every command in it
is still found by the menu's search, which shows the submenu's name beside it. Submenus are one
level deep. A `separated` command has a separator before it in its menu, and the first command of
a submenu puts it before the submenu's row as well; a menu never shows one at its top or bottom, or
two together, so a command that is only sometimes declared, such as the Editor's recent documents,
cannot leave a stray one behind.

A large menu groups what belongs together, as the [Viewer's](../../apps/viewer/README.md#commands)
does with Go, Playback and Volume, and keeps at its top level what is used most and the toggles
whose state is worth seeing at a glance. The order of declaration is also the order of the
[guide to the keys](../../apps/shell/README.md#the-guide-to-the-keys), and which of two commands
declaring one chord keeps it.

## Keys

A window host offers each key to its controls first, and a key none of them took to its commands
([`Input::unclaimed`](../../user-include/ui/input.h)): a key press or repeat for which the tree
reported no change, or a key pressed with Super, which the compositor sends as a standard request
for Super+C, X, V, A, comma and Super+Shift+O and as a `chord` for any other it has no use for
([services/windows.md](../../services/windows.md#input)), where the focused control had no use for
it. So a text field keeps Control+Z and Super+Z, and Super+C while it has a selection, the editor
keeps every key its keymap uses and Super+F, and Super+S that nothing in the window uses runs
Save. A control that has no use for
a key must leave everything as it was for the key to reach the commands, which is why the editor
clears its status line only for keys its keymap takes. A chord that is a command's is taken whether
or not the command runs: a disabled command's, and a repeat of one that does not repeat, go
nowhere.

A character typed without Control or Alt goes to the control with the focus as text first, and
reaches the commands only where nothing took it: no control has the focus, or the one that has it
types nothing, or a table's typing found no row to select. So a window with nothing to type into,
such as the [Viewer](../../apps/viewer/README.md#commands), can run commands from plain keys like
`,` and `.`, which a text field with the focus types instead.

Super+, is the request for the application's settings, so an application's Settings command
declares it. Super+W is for closing a tab or document, or the window where an application has
neither: a window host closes the window on it when no command has it
([window host](README.md#window-host)), so a Close command declares it to be listed with its keys. The menu's own request, Super+M, and the compositor's
[other keys](../../services/windows.md#layout-and-decorations) never reach a window's commands.

A program that draws itself, as the [Terminal](../../services/terminal.md#menu) does, has no tree
to offer keys to first. A [`ChordReader`](../../user-include/ui/input.h) follows its window's
events to give the chord each key press and request makes, and the program decides where its
commands' keys come in: the Terminal's come before the program it runs, since the keys a command
takes are the Terminal's own, while a key pressed with Super goes to its find bar first while that
has a use for it.

### Standard ids

Some input asks for a command by its id rather than by keys, and runs it if the window has an
enabled command with that id ([`Input::unclaimedCommand`](../../user-include/ui/input.h)):

| Id | Asked for by |
|---|---|
| `back` | The pointer's back button, a mouse's rear side button, as it comes up; a touchpad's fingers lifting from a swipe toward what is on the left; Alt+Left, where no control takes it and it is no command's |
| `forward` | The forward button as it comes up; a swipe the other way; Alt+Right, likewise |

A swipe is a two-finger scroll, from its `began` to its `ended`
([services/windows.md](../../services/windows.md#scrolling)), that went at least three detents
across, about 9 mm of finger travel, and at least twice as far across as down. The direction is
the scrolling's, so natural scrolling turns it around with everything else that scrolls: with it,
fingers moving right go back, as content following them shows what was to the left. Nothing in a
tree scrolls across, so no control takes a swipe first; one that comes to scroll across will have
to claim the scrolling it uses. Coasting after the fingers lift adds nothing. Files' Back and
Forward have these ids, as does anything else with history to go through. A
[launcher](launcher.md#behavior), whose panel takes its input before a tree does, recognizes them
itself with the same `BackForward` and goes up a level on `back`.

### Chords

A [`Chord`](../../user-include/ui/commands.h) is one key with the modifiers held: a key that does not
type by its name, or the character one that does types, a letter in lower case. Shift is a
modifier of its own for a letter or a named key, and part of the character for anything else, so
Control and the key that types `?` is `Ctrl+?`, never `Ctrl+Shift+/`.

Written, as a menu shows a chord and settings name one, it is the modifiers, `Super`, `Ctrl`, `Alt`
and `Shift` in that order, then the key, joined by `+`: `Ctrl+Shift+S`, `Alt+Left`, `F5`, `Delete`,
`Super+,`, `Ctrl++`. Reading one ignores case and spaces around the parts, takes `Control` for
`Ctrl`, and knows a few other names of keys, such as `PgUp`, `Esc` and `Del`. It refuses:

- no key, or two, and a modifier named twice or after the key;
- Shift with a character other than a letter;
- Super with a named key, with `Ctrl` or `Alt`, or with a character the compositor keeps: Q, M,
  J, L, `.`, 1 to 9 and what those digits type with Shift, and `Super+Shift+V`.

A chord runs one command at most. When two commands declare the same chord, the first declared
keeps it and the other has none.

## Rebinding

An application's [settings domain](../settings.md#application-domains) gives its commands other
keys with `shortcuts`, a map from command id to a chord written as above, or an empty string for
none:

```json
{ "shortcuts": { "save": "Ctrl+Alt+S", "close": "" } }
```

`Commands::rebind` takes them, and `ui::rebind` reads them from the domain's store, which the
program calls as it starts and each time the domain changes, so a change reaches open windows at
once. A chord given this way is taken from any command that declares it, so a chord still runs one
command, and when two ids are given one chord the first declared keeps it. A value that is
not a chord is logged and its command keeps its own keys; an id no command has is kept, unused, for
a command a later version declares. Each application's documentation lists its commands' ids:
[Editor](../../apps/editor/README.md#commands), [Files](../../apps/files/README.md#commands) and
[Terminal](../../services/terminal.md#menu).

Each such domain declares the map in its schema with the same shape, strings of at most 64 bytes,
so the [settings form](../../apps/settings/README.md#maps) shows it as a map of a text field per
command, and the `Settings` command sets one as any other key. The schema cannot check that a value
is a chord; the program does when it reads it.

## Outside the window

A window tells the compositor what its commands are (`Window.setCommands`) as they change, with
the keys each has now, and the Shell's launcher searches the
[current window's](../../services/windows.md#window-commands) and runs the one chosen, which reaches
the window as a `command` event naming its id
([launcher.md](../../apps/shell/launcher.md#the-current-windows-commands)). The
[guide to the keys](../../apps/shell/README.md#the-guide-to-the-keys), shown while Super is held,
lists those that have keys beside the compositor's own. A
[`CommandExport`](../../user-include/ui/input.h) does the window's half: it says what the commands are
whenever they differ from what the compositor was last told, at most `window::kMaximumCommands` of
them, and runs the command a `command` event names, if the window has it and it is enabled. A window
host given commands keeps one; the Terminal keeps its own.

## Testing

The chords, their text, matching key presses, running, refreshing, watching, the order of claims
and rebinding from text are tested on the build machine (`commands`), and the launcher model's
disabled and checked rows too (`launcher model`). The suite's `useApplicationMenu` shows a menu built from commands, with a
disabled row that cannot be chosen, and `useCurrentWindow` gives the compositor commands, reads
them back and runs one.

## Limitations

- A swipe shows nothing as it goes, and acts only as the fingers lift; it cannot be watched coming
  or taken back.
- A command has one chord. Files' Backspace, which goes up outside a text field as Up does, is a
  key of the browser's own (`ui::files::Shortcuts`) rather than a second chord of Up.
- A context menu's rows are its own, built by the control that opens it, though they may show a
  command's keys, as Files' do.
- Find, Replace and Go To are the editor control's own keys, not the Editor's commands.
- The settings form edits `shortcuts` as text by id, offering neither the ids nor the keys each
  command has, and nothing warns of a chord the form is given that cannot be read until the program
  logs it.
- The launcher reads the current window's commands as it opens; a change while it is open, such as
  a command becoming disabled, is not shown, though running it is refused.
- Only programs built on these commands give the launcher and the guide anything; a port such as
  Chromium, with menus and keys of its own, gives none.
