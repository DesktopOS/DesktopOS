# Descriptions

One vocabulary says what a control is, what it holds, the state it is in and what can be asked of it,
wherever that is said:

- The toolkit's controls describe themselves in it
  ([`ui::Semantics`](../ui/README.md#accessibility) is `description::Control`).
- [Automation](../automation/README.md) carries a window's controls in it to programs outside the
  window.
- Commands [write tables](#commands-output) in it, which the Terminal draws.

A description is data. Whoever reads one runs none of the sender's code, and draws or acts on it as
it decides to.

## The vocabulary

[`description.capnp`](description.capnp) defines it for messages, and
[`<description/node.h>`](../../user-include/description/node.h) as plain values:

| Structure | Says |
|---|---|
| `Control` | A role, a name and description, a value as text, a range, options, states, and the actions it takes |
| `Node` | A `Control` in a window: its path, its bounds and the part of them in view, and the nodes inside it |
| `Table` | Columns, the order the rows are in and whether that can be changed, how many there are, and those given, from `first` on |
| `Column` | A key and title, and whether its cells line up at their end, are numbers or dates, or are shares of a whole to draw as meters |
| `Lines` | How many lines a text has, and those given, from `first` on |
| `Image` | A picture's size, and a number that stays the same while it does |
| `Row` | A cell of text for each column, what the cells come to where they are numbers, what the row is (`identity`), a folder's or file's picture, its place in an outline, and whether it is selected |
| `Command` | A button's title and the command it types with the chosen row's identity |

Cells are text, already formatted as a person reads it, so a reader that knows nothing else can show
a table. `Row::values` carries the numbers behind them for sorting and meters.

[`<description/description.h>`](../../user-include/description/description.h) has what can be done by
looking at one: the names of roles, actions and states, finding a node by its path, the order of a
table's rows by one of its columns, a table as lines of text, and whether a table is sound, which a
reader checks before using one another program sent. These build and are tested on the build machine
(`description_test.cpp`).

[`<description/wire.h>`](../../user-include/description/wire.h) reads and writes the schema's
structures as the plain values, and estimates what each takes in a message. A control's value and
each cell are cut to `description::kMaximumValue` bytes as they are written.

## Commands' output

A command that lists things writes a table where a Terminal will draw one, and text anywhere else
([`<description/terminal.h>`](../../user-include/description/terminal.h)). It builds an `Output`, the
table and the text that says the same, and calls `description::describe`:

```cpp
if (!description::describe(STDOUT_FILENO, output)) {
  fputs(output.text.c_str(), stdout);
}
```

A Terminal asks for tables with a flag on the pseudoterminal it gives its programs
(`base::terminalDescribes`), so a pipe, a file, a program that runs others on a pseudoterminal of its
own, and `ssh` from another computer all get the text, byte for byte what it would be otherwise. What
the table is for beyond its rows:

- `Row::identity` is what the row is, such as a process's ID, and `Table::commands` what can be done
  with it: each a button's title and the start of a command line, to which the identity is added,
  quoted. The Terminal [types it](../../services/terminal.md#tables) and never runs it. With
  `Command::path`, the identity is a file's path, from the directory the command ran in, which
  `describe` adds, naming one in the home folder by way of `HOME` as a shell does.
- `Table::order` is the order the rows are in, which the header shows.

The table goes to the Terminal as control strings, `ESC _ describe ; writer ; more ; base64 ESC \`,
each at most 4,096 bytes, the last with `last` in place of `more`. Their base64 joined is a
`Description.Output` message: the table, the text and the directory. `writer` is the command's
process ID, which tells the pieces of two commands writing at once apart. A terminal that does not
know the sequence ignores it.

A table is written with at most 1,000 rows, 32 columns and 4 commands, in 1 MB; `describe` answers
false for a larger one, and the command writes its text. The Terminal reads one by the same limits.

`libdescription.so` has all of this and the schema's code.
