@0xf043c51d576dbe70;

# A window's controls as a program outside it sees them: what each is, what it holds and the state it
# is in, and what can be asked of it. A window serves Automation on a channel the compositor hands it
# for a program given `windows:automate` (Compositor.automate in services/compositor/window.capnp);
# the toolkit's window host serves it for every window it shows. See library/automation/README.md.
#
# Controls are named by their paths: the keys from the window's root to them, joined with slashes, as
# the toolkit names its nodes ("window/footer/apply"). A path that matches no node names the first
# node, in declaration order, whose path ends with it after a slash, so "apply" finds that button
# while no other node's key is "apply".

# Served by a window, on a channel each program that asked to automate it holds the other end of.
# Each call acts on the window's controls as they are when it arrives, and an answer's `generation`
# counts the changes to them, so a caller can tell whether what it read is current.
#
# A node it cannot find fails with kNotFound, a disabled one with kNotReady, and something a control
# does not do, such as setting a button or incrementing a field, with kNoCall.
interface Automation {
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

  # What can be asked of a node (execute): to take keyboard focus, to be activated as a
  # press, Space or Enter would, to move a slider, spin box, table or scroll region a step either way,
  # or to open or close a combo box's list or a color picker's panel.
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

  # A rectangle in the window's logical units, from its content's top left corner.
  struct Area {
    x @0 :Float32;
    y @1 :Float32;
    width @2 :Float32;
    height @3 :Float32;
  }

  # One control and those inside it.
  struct Node {
    path @0 :Text;
    role @1 :Role;

    # What it is called: its text, or the description an icon or slider gives instead of drawing one.
    name @2 :Text;

    # More about it: its tooltip.
    description @3 :Text;

    # What it holds, as text: a field's text (an asterisk for each character when secret), a combo
    # box's choice, a slider's or spin box's number, a color picker's color as #RRGGBB, a table's
    # selected row's first cell, or a battery's reading. At most automation::kMaximumValue bytes
    # (user-include/automation/automation.h), cut at a character's end with `valueCut` set.
    value @4 :Text;
    valueCut @5 :Bool;

    # A combo box's choices, any of which set gives it.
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

    # Whether set gives it a value, and what execute can ask of it.
    settable @18 :Bool;
    actions @19 :List(Action);

    # Where it is, and the part of that in view: inside every scroll region and container around it,
    # and empty when none of it shows.
    bounds @20 :Area;
    shown @21 :Area;

    # The nodes inside it, in declaration order. `childCount` is how many it has, which is more than
    # `children` holds where the read's depth or the size of its answer left them out; reading the
    # node's own path gives them.
    children @22 :List(Node);
    childCount @23 :UInt32;
  }

  # The node at `path`, or the window's root for an empty path, with `depth` levels of the nodes
  # inside it: 0 for the node alone. Nodes past what fits in one answer are left out, as
  # Node.childCount says.
  get @0 (path :Text, depth :UInt32) -> (node :Node, generation :UInt64);

  # Gives a node a value, as a person could by typing or choosing it: a field's text, a combo box's
  # choice from its options, a number for a slider or spin box, "on" or "off" for a check box, "on"
  # for a radio button to select it, #RRGGBB for a color picker, or a row's first cell for a table to
  # select that row. A value it cannot take fails with kInvalid, as text past a field's length limit,
  # a number outside a slider's or spin box's range, or a choice a combo box does not offer.
  set @1 (path :Text, value :Text) -> (generation :UInt64);

  # Asks a node for one of its actions. An activation runs what the control does when pressed, and
  # the answer comes once the window has rebuilt its controls after it; work the action started that
  # continues after, such as saving, is waited for with settle.
  execute @2 (path :Text, action :Action) -> (generation :UInt64);

  # The generation, at once when it differs from `since`, and otherwise once the controls change.
  changed @3 (since :UInt64) -> (generation :UInt64);

  # Answers once no work an action started is under way and the controls have been rebuilt after
  # it, with the generation then. Work that waits for a person, as a file dialog does, keeps it
  # waiting.
  settle @4 () -> (generation :UInt64);
}
