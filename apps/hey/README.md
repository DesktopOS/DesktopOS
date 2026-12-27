# hey

`hey` lists the windows and reads, sets and activates a window's controls from the command line,
over [automation](../../library/automation/README.md). It declares `windows:automate`, which
[full access](../../library/loader.md#bounded-launches) leaves out, so a shell cannot start it with
that: the launcher's Run row opens it as itself, in a Terminal of its own.

```sh
hey                                     # the windows
hey Files                               # every control of Files' window
hey Files get status name               # one property of one control: "12 items"
hey Files rows files                    # the files listed, as a table
hey Files sort files Size descending    # largest first
hey Editor lines text                   # the text being edited
hey Files set files Documents           # select the row whose first cell is Documents
hey Files execute files                 # open it, as Enter does; activate is the default
hey Files execute up                    # press the Up button
hey Files wait status name "3 items"    # wait until a control reads so
hey Settings settle                     # wait for the work an action started, such as saving
```

**The window** is its number, as `hey` alone lists it, or its program's or its title, ignoring case.
Of several windows with that name, the current one, then the focused one, then one that offers its
controls is taken, a window before a dialog or popup.

**A control** is its path, the keys from the window's root to it joined with slashes, or any ending
of it after a slash; `hey <window>` prints each control's full path.

| Command | Does |
|---|---|
| `hey` | Lists the windows: number, kind, program, title, and whether each is current, focused, hidden or offers no controls |
| `hey <window> [get] [<path>]` | Prints the controls from `path` down, one a line: path, role, name, value, range, state and what it takes (`set` and the actions) |
| `hey <window> get <path> <property>` | Prints one property: `path`, `role`, `name`, `description`, `value`, `options`, `minimum`, `maximum`, `current`, `checked`, `enabled`, `focusable`, `focused`, `pressed`, `expanded`, `secret`, `default`, `settable`, `heading`, `actions`, `columns`, `order`, `lines`, `bounds`, `shown` or `children` |
| `hey <window> rows <path>` | Prints a table's rows under its columns' titles, in the order it shows them |
| `hey <window> lines <path>` | Prints an editor's lines, each cut to 4 KB |
| `hey <window> sort <path> <column> [descending]` | Sorts a table by a column, named by its title or its key |
| `hey <window> set <path> <value>` | Gives a control a value, as [the protocol](../../library/automation/README.md#the-protocol) says each takes |
| `hey <window> execute <path> [<action>]` | `focus`, `activate` (the default), `increment`, `decrement`, `expand` or `collapse` |
| `hey <window> dismiss` | Closes a menu or list open over the window, or a dialog or popup itself, choosing nothing |
| `hey <window> wait` | Waits for the controls to change |
| `hey <window> wait <path> <property> <value>` | Waits until the property reads as given, which may be at once |
| `hey <window> settle` | Waits until no work an action started is under way |

It exits 0 when the command did what it asked, 1 when the window refused it, saying why on standard
error (no such control, disabled, a value or action it does not take), and 2 for a command it does
not understand.
