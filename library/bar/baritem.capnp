@0x87167f894c7971d0;

using Rpc = import "/base/rpc/desktop.capnp";
using Statuses = import "/status.capnp";

# An item on the desktop bar: an icon with a tooltip, and what pressing it shows. The service that
# owns what an item shows serves it under a service name starting `bar.`, and the Shell opens each
# such name the system's manifests declare and draws what it reports. The Shell is the client: it
# follows `state` and calls the rest as the person uses the item. See library/bar/README.md.
interface BarItem {
  # The pictures the bar draws itself, in its own colors; see ui::Icon.
  enum Picture {
    none @0;
    battery @1;
    brightness @2;
    volume @3;
    volumeMuted @4;
    wireless @5;
    wirelessOff @6;
    wirelessJoining @7;
    power @8;
    bluetooth @9;
    bluetoothOff @10;
    # A processor chip, a memory module and a graphics card, for meters of what the machine is
    # doing, which draw a graph beside them (`graphed`).
    processor @11;
    memory @12;
    gpu @13;
    camera @14;
    microphone @15;
    microphoneMuted @16;
  }

  # What a battery shows in its middle: the percentage `value` stands for, a charging bolt or a
  # mains plug.
  enum Supply {
    battery @0;
    charging @1;
    mains @2;
  }

  enum Mark {
    none @0;
    check @1;
    radio @2;
  }

  struct Icon {
    picture @0 :Picture;

    # A picture of a compiled icon set in /Desktop/Icons in place of `picture`: the set's file name,
    # such as "Apps.icons", and the picture's name in it.
    set @1 :Text;
    name @2 :Text;

    # A battery's charge from 0 to 1, or negative for no reading; with `wireless` or `bluetooth`,
    # positive while connected, and otherwise drawn gray.
    value @3 :Float32;
    supply @4 :Supply;

    # A graph beside the picture, as a meter on the bar draws what the machine has been doing: the
    # latest readings, oldest first, each from 0 to 1, of which the bar draws the last 24. `value`
    # is then unused. With `graphed` set and no readings yet, the graph's room is kept empty, so
    # the icon keeps its width as they arrive.
    graphed @5 :Bool;
    history @6 :List(Float32);

    # An application's own picture, drawn in place of `picture` and one of a set, for a program that
    # draws its icon as it runs: `side` pixels square, at most bar::kMaximumPicture, each as
    # argb8888 has it and premultiplied. One of any other size is no picture. Ignored for a
    # service's item.
    side @7 :UInt32;
    pixels @8 :Data;
  }

  # A row of a menu.
  struct Entry {
    # What activate names, unique among the item's entries.
    identifier @0 :Text;
    label @1 :Text;

    # Text at the right of the row, where a menu shows a shortcut.
    detail @2 :Text;
    enabled @3 :Bool = true;
    mark @4 :Mark;

    # The menu stays open after the entry is activated, to show what it started.
    stays @5 :Bool;

    union {
      # Calls activate.
      action @6 :Void;
      separator @7 :Void;
      # Shows the item's menu with this identifier in place of this one.
      menu @8 :Text;
      # The Shell puts this text on the clipboard and closes the popup, without calling activate,
      # so an item needs no window of its own to offer an address to copy.
      copy @9 :Text;
      # The Shell opens this URL as Open.url does and closes the popup, without calling activate.
      link @10 :Text;
    }
  }

  # A popup's size is fixed as it opens, so a menu that grows while open, as Wi-Fi's does when a
  # scan's networks arrive, asks for room: at least `width` logical units and `rows` rows. Zero
  # fits its entries as they are.
  struct Menu {
    identifier @0 :Text;
    entries @1 :List(Entry);
    width @2 :UInt16;
    rows @3 :UInt16;
  }

  # A check box below a level's slider.
  struct Toggle {
    identifier @0 :Text;
    label @1 :Text;
    on @2 :Bool;
    enabled @3 :Bool = true;
  }

  # One of a level's choices: a radio button below its toggles.
  struct Choice {
    identifier @0 :Text;
    label @1 :Text;
    enabled @2 :Bool = true;
  }

  # A value the item's popup sets with a vertical slider, written above it with `unit` after it.
  # The slider moves in `step`s from `minimum`, and Page Up and Down move it a `page`. Below its
  # toggles, a level can offer `choices`, radio buttons headed `choicesName` of which `chosen`
  # names the one selected, as the volume offers the outputs sound plays through.
  struct Level {
    # What it sets, which names the slider rather than being drawn.
    name @0 :Text;
    value @1 :Float64;
    minimum @2 :Float64;
    maximum @3 :Float64 = 100;
    step @4 :Float64 = 1;
    page @5 :Float64 = 10;
    unit @6 :Text;
    toggles @7 :List(Toggle);
    choicesName @8 :Text;
    choices @9 :List(Choice);
    chosen @10 :Text;
  }

  # What the bar shows, for a moment, each time `announced` changes: the item's icon, a meter filled
  # to `meter`, from 0 to 1, and `text` after it.
  struct Notice {
    meter @0 :Float32;
    text @1 :Text;
  }

  struct State {
    # Whether the item is on the bar at all, as a battery is only on a machine with one.
    shown @0 :Bool;

    # What the icon stands for, which names it rather than being drawn.
    name @1 :Text;
    icon @2 :Icon;
    tooltip @3 :Text;

    # What pressing the icon does.
    popup :union {
      # Nothing: the icon is a reading.
      none @4 :Void;
      # Calls activate with an empty entry.
      action @5 :Void;
      # Opens the first menu below the icon.
      menus @6 :List(Menu);
      # Opens a slider for the level below the icon.
      level @7 :Level;
    }

    notice @8 :Notice;
    announced @9 :UInt32;

    # What the item's program is doing, which the bar marks its icon with. Looking at an item is
    # opening its menu or its slider (`opened`), after which it says nothing that only waited to be
    # seen. The buttons of a time-critical one call activate with their ids. See
    # services/status.md.
    status @10 :Statuses.StatusRecord;
  }

  # A text field. A submission needs between `minimum` and `maximum` bytes in it, unless it is
  # disabled.
  struct TextField {
    value @0 :Text;
    # Drawn as asterisks, and never copied or cut.
    secret @1 :Bool;
    minimum @2 :UInt32;
    maximum @3 :UInt32 = 256;
  }

  struct Field {
    identifier @0 :Text;
    label @1 :Text;

    # The identifier of a check box that disables this field while it is on.
    unless @2 :Text;

    union {
      # The label, as a line of text.
      note @3 :Void;
      text @4 :TextField;
      # A check box, on or off to begin with.
      check @5 :Bool;
    }
  }

  # A dialog the Shell shows for an item: its fields above the submitting button, labelled
  # `submit`, and Cancel; or with no `submit`, a message whose only button, Close, submits nothing.
  # An empty identifier is no dialog.
  struct Form {
    identifier @0 :Text;
    title @1 :Text;
    fields @2 :List(Field);
    submit @3 :Text;

    # What the dialog says while a submission is being answered, and why the last one failed.
    busy @4 :Text;
    message @5 :Text;
  }

  # A field's value as submitted. A disabled text field's is empty.
  struct Value {
    identifier @0 :Text;
    union {
      text @1 :Text;
      check @2 :Bool;
    }
  }

  # What the item shows. Answers at once when `since` differs from the current generation, and
  # otherwise waits for a change, so passing back the generation answered last follows the item.
  # Generations start at 1, so 0 reads the current state. One call waits at a time on a connection;
  # another fails with kNotReady.
  state @0 (since :UInt64) -> (state :State, generation :UInt64);

  # The Shell has shown one of the item's menus, which `menu` names: its first as its popup opens,
  # or another an entry opened in its place. Empty for a level's slider opening. For an item that
  # refreshes what a menu shows when it is shown, as Wi-Fi scans for networks, and Bluetooth for
  # devices to pair with.
  opened @1 (menu :Text) -> ();

  # An entry was chosen, from a menu, or a button of a time-critical status, or with an empty entry,
  # the icon pressed. Answers once the item has acted, with a form for the Shell to show, or an
  # empty one. kNotFound for an entry the item does not have, or has disabled.
  activate @2 (entry :Text) -> (form :Form);

  # The level's slider moved. The Shell sends one change at a time, and the latest value once the
  # last is answered.
  setLevel @3 (value :Float64) -> ();

  # A toggle was checked or cleared. kNotFound for one the item does not have, or has disabled.
  setToggle @4 (toggle :Text, on :Bool) -> ();

  # One of the level's choices was selected. kNotFound for one the level does not have, or has
  # disabled.
  choose @6 (choice :Text) -> ();

  # A form was submitted. Answers once the item has acted, with an empty form to close the dialog
  # or a form to show in its place, as one saying why the submission failed. Secret, since a form
  # can take a passphrase.
  submit @5 (form :Text, values :List(Value)) -> (form :Form) $Rpc.secret;

  # A person dismissed the item's time-critical status, `line` being what it said, which the item
  # then no longer shows. kNotFound if it says something else now.
  dismissed @7 (line :Text) -> ();
}
