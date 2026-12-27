@0xce7fb731104ff377;

# The words the desktop describes controls in: what each is, what it holds and the state it is in,
# and what can be asked of it. Automation carries a window's controls in them
# (library/automation/automation.capnp), and a command describes its output in them for the Terminal
# to draw. <description/node.h> has the same words as plain values, and <description/wire.h> reads
# and writes them. See library/description/README.md.
struct Description {
  # What kind of control a node is.
  enum Role {
    row @0;
    column @1;
    grid @2;
    scroll @3;
    list @4;
    table @5;
    label @6;
    textField @7;
    button @8;
    checkbox @9;
    radioButton @10;
    icon @11;
    comboBox @12;
    colorPicker @13;
    slider @14;
    spinBox @15;
    menu @16;
    menuItem @17;
    separator @18;
    statusBar @19;
    tabs @20;
    graph @21;
    meter @22;
    splitter @23;
  }

  # What can be asked of a node: to take keyboard focus, to be activated as a press, Space or Enter
  # would, to move a slider, spin box, table or scroll region a step either way, or to open or close
  # a combo box's list, a color picker's panel, or in an outline, the rows beneath a table's selected
  # row.
  enum Action {
    focus @0;
    activate @1;
    increment @2;
    decrement @3;
    expand @4;
    collapse @5;
  }

  # A check box's state, whether a radio button is the one selected, or whether a menu item has its
  # mark; `none` for anything else.
  enum Checked {
    none @0;
    off @1;
    on @2;
    mixed @3;
  }

  # Whether the rows beneath a row of an outline are hidden or shown; `none` for one with none.
  enum Disclosure {
    none @0;
    closed @1;
    open @2;
  }

  # What the picture before a row's first cell is of.
  enum Picture {
    none @0;
    folder @1;
    file @2;
  }

  # A rectangle in the window's logical units, from its content's top left corner.
  struct Area {
    x @0 :Float32;
    y @1 :Float32;
    width @2 :Float32;
    height @3 :Float32;
  }

  # One control and those inside it.
  struct Node {
    # The keys from the window's root to it, joined with slashes.
    path @0 :Text;
    role @1 :Role;

    # What it is called: its text, or the description an icon or slider gives instead of drawing one.
    name @2 :Text;

    # More about it: its tooltip.
    description @3 :Text;

    # What it holds, as text: a field's text (an asterisk for each character when secret), a combo
    # box's choice, a slider's or spin box's number, a color picker's color as #RRGGBB, a table's
    # selected row's first cell, or a battery's reading. At most description::kMaximumValue bytes
    # (user-include/description/node.h), cut at a character's end with `valueCut` set.
    value @4 :Text;
    valueCut @5 :Bool;

    # A combo box's choices, any of which it takes as its value.
    options @6 :List(Text);

    # A slider's or spin box's range and value, a table's rows and the selected one, or how far a
    # scroll region can scroll and has.
    minimum @7 :Float32;
    maximum @8 :Float32;
    current @9 :Float32;

    checked @10 :Checked;

    enabled @11 :Bool;     # It takes input.
    focusable @12 :Bool;   # Tab or a press can focus it.
    focused @13 :Bool;     # It has keyboard focus, which the window may not.
    pressed @14 :Bool;     # A press or Space is holding it.
    expanded @15 :Bool;    # Its list or panel is open.
    secret @16 :Bool;      # Its value is masked.
    isDefault @17 :Bool;   # Enter presses it when focus is on something Enter does not press.

    # Whether it can be given a value, and what else can be asked of it.
    settable @18 :Bool;
    actions @19 :List(Action);

    # Where it is, and the part of that in view: inside every scroll region and container around it,
    # and empty when none of it shows.
    bounds @20 :Area;
    shown @21 :Area;

    # The nodes inside it, in declaration order. `childCount` is how many it has, which is more than
    # `children` holds where a read left some out.
    children @22 :List(Node);
    childCount @23 :UInt32;

    # A table's columns, order and number of rows, and its rows where they are given with it. Null
    # for anything else.
    table @24 :Table;

    # A label that names what follows it.
    heading @25 :Bool;

    # How many lines a control for text of many lines has, such as an editor, and the lines where
    # they are given with it. Null for anything else.
    lines @26 :Lines;

    # The picture it shows, whose pixels Automation.image gives. Null for anything else.
    image @27 :Image;
  }

  # Text of many lines: how many it has, and `lines` of them from `first` on, without their line
  # breaks, each at most description::kMaximumValue bytes.
  struct Lines {
    count @0 :UInt64;
    first @1 :UInt64;
    lines @2 :List(Text);
  }

  # A picture: its size in pixels, and a number that stays the same while the picture does.
  struct Image {
    identity @0 :UInt64;
    width @1 :UInt32;
    height @2 :UInt32;
  }

  # A table: its columns, which of them it is sorted by, how many rows it has, and `rows` of them from
  # `first` on. `sorts` is whether it can be sorted by another of its columns.
  struct Table {
    columns @0 :List(Column);
    order @1 :Order;
    count @2 :UInt64;
    first @3 :UInt64;
    rows @4 :List(Row);
    commands @5 :List(Command);
    sorts @6 :Bool;
  }

  # A column's title, and how its cells are shown. `key` names it among the table's. `numeric` cells
  # are numbers or dates, which sort largest or latest first to begin with, and `meter` cells are
  # shares of a whole, from 0 to 1 in Row.values, to be drawn as meters.
  struct Column {
    key @0 :Text;
    title @1 :Text;
    alignEnd @2 :Bool;
    numeric @3 :Bool;
    meter @4 :Bool;
  }

  # Which column a table is sorted by, empty for none, and which way.
  struct Order {
    column @0 :Text;
    descending @1 :Bool;
  }

  # A row's cells, one for each column. `values` is what they come to where they are numbers, for
  # sorting and for meters: empty, or one for each column, not a number for a cell that is only its
  # text. `identity` is what the row is, such as a file's path or a process's ID, which a command
  # takes. In an outline, `depth` is how many rows it is beneath.
  struct Row {
    cells @0 :List(Text);
    values @1 :List(Float64);
    identity @2 :Text;
    picture @3 :Picture;
    depth @4 :UInt32;
    disclosure @5 :Disclosure;
    selected @6 :Bool;
  }

  # What a command writes for the Terminal to draw: a table, all of whose rows it has; the text that
  # says the same; and the directory it was written in, which its rows' paths are taken from.
  struct Output {
    table @0 :Table;
    text @1 :Text;
    directory @2 :Text;
  }

  # Something to do with a row of a command's output: `title` on a button, which types `command` and
  # the row's identity at the prompt. `path` is that the identity is a file's path, which is taken
  # from the directory the output was written in.
  struct Command {
    title @0 :Text;
    command @1 :Text;
    path @2 :Bool;
  }
}
