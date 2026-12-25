# Descriptions

One vocabulary says what a control is, what it holds, the state it is in and what can be asked of it,
wherever that is said:

- The toolkit's controls describe themselves in it
  ([`ui::Semantics`](../ui/README.md#accessibility) is `description::Control`).
- [Automation](../automation/README.md) carries a window's controls in it to programs outside the
  window.

A description is data. Whoever reads one runs none of the sender's code, and draws or acts on it as
it decides to.

## The vocabulary

[`description.capnp`](description.capnp) defines it for messages, and
[`<description/node.h>`](../../user-include/description/node.h) as plain values:

| Structure | Says |
|---|---|
| `Control` | A role, a name and description, a value as text, a range, options, states, and the actions it takes |
| `Node` | A `Control` in a window: its path, its bounds and the part of them in view, and the nodes inside it |
| `Table` | Columns, the order the rows are in, how many there are, and those given, from `first` on |
| `Column` | A key and title, and whether its cells line up at their end, are numbers or dates, or are shares of a whole to draw as meters |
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

`libdescription.so` has all three and the schema's code.
