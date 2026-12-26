@0xf043c51d576dbe70;

using import "/description.capnp".Description;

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
  # The node at `path`, or the window's root for an empty path, with `depth` levels of the nodes
  # inside it: 0 for the node alone. Its own children are given from the one numbered `first` on.
  # Nodes past what fits in one answer are left out, as Node.childCount says, but at least one child
  # is given while there is one, so asking again from the first one missing always gets further. A
  # table comes without its rows, which `rows` gives.
  get @0 (path :Text, depth :UInt32, first :UInt32)
      -> (node :Description.Node, generation :UInt64);

  # Gives a node a value, as a person could by typing or choosing it: a field's text, a combo box's
  # choice from its options, a number for a slider or spin box, "on" or "off" for a check box, "on"
  # for a radio button to select it, #RRGGBB for a color picker, or a row's first cell for a table to
  # select that row. A value it cannot take fails with kInvalid, as text past a field's length limit,
  # a number outside a slider's or spin box's range, or a choice a combo box does not offer.
  set @1 (path :Text, value :Text) -> (generation :UInt64);

  # Asks a node for one of its actions. An activation runs what the control does when pressed, and
  # the answer comes once the window has rebuilt its controls after it; work the action started that
  # continues after, such as saving, is waited for with settle.
  execute @2 (path :Text, action :Description.Action) -> (generation :UInt64);

  # The generation, at once when it differs from `since`, and otherwise once the controls change.
  changed @3 (since :UInt64) -> (generation :UInt64);

  # Answers once no work an action started is under way and the controls have been rebuilt after
  # it, with the generation then. Work that waits for a person, as a file dialog does, keeps it
  # waiting.
  settle @4 () -> (generation :UInt64);

  # A table's rows from `first` on, at most `count` of them and no more than fit in one answer, with
  # its columns, its order and how many rows it has. An answer without rows is past the last.
  rows @5 (path :Text, first :UInt64, count :UInt32)
      -> (table :Description.Table, generation :UInt64);
}
