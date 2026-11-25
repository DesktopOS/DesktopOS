@0xa0c62e2a6d15e9d0;

# Buttons are named independently of any bus protocol, like keys. The virtio driver translates evdev
# codes into these, the HID pointer driver the button page's usages and the PS/2 driver its packets'
# bits.
#
# `none` is a report that changed no button, as most do. Buttons not named here are dropped by the
# driver rather than reported as `none`, so callers never see an unattributable press.
#
# `back` and `forward` are the side buttons under a thumb: the fourth and fifth buttons of HID's
# button page and of a five-button PS/2 mouse, and evdev's BTN_SIDE and BTN_EXTRA (BTN_BACK and
# BTN_FORWARD too). Windows hear them as presses like any other; library/ui/commands.md#standard-ids
# says what the toolkit does with them.
enum Button {
  none    @0;
  left    @1;
  right   @2;
  middle  @3;
  back    @4;
  forward @5;
}

enum ButtonAction {
  release @0;
  press   @1;
}

# How a report describes movement.
#
# Both kinds exist and neither is the general case: tablets and touchscreens know their position,
# while a mouse only knows it moved. A driver reports what its device reports without conversion,
# since turning motion into a position requires the screen size, which drivers do not know. The
# compositor does, so the cursor lives there.
enum Motion {
  # No movement: only a button or the wheel changed.
  none     @0;

  # The pointer's position, in the range `describe` reports, as tablets and touchscreens report.
  absolute @1;

  # How far it moved, in the device's units, as mice report.
  relative @2;
}

# One report: an atomic change in the pointer's state.
#
# A report rather than an event, matching the unit evdev's EV_SYN delimits and devices produce. A
# movement and a button press in one report happened together, and splitting them would invent an
# order.
#
# A report changing two buttons becomes two of these, with motion only in the first.
struct PointerEvent {
  motion @0 :Motion;

  # Meaningless when `motion` is none. Signed for relative motion; absolute positions are never
  # negative but share the fields, so callers read one form of coordinate.
  x @1 :Int32;
  y @2 :Int32;

  button @3 :Button;
  action @4 :ButtonAction;

  # Wheel detents, positive away from the user and to the right. Zero if the report had none.
  scrollVertical @5 :Int32;
  scrollHorizontal @6 :Int32;

  # When the interrupt that brought it arrived, as KeyEvent's.
  time @7 :UInt64;
}

# What a pointer is, which decides what its reports are worth.
enum PointerKind {
  # Reports how far it moved, in counts, as mice and trackballs do.
  mouse @0;
  # The stick between a laptop's keys. It reports counts as a mouse does, but how hard it is pushed
  # sets how many, so the compositor gives it its own curve and settings.
  pointingStick @1;
  # Reports a position in the range `describe` gives, as tablets, touchscreens and a virtual
  # machine's pointer do.
  tablet @2;
}

# One pointer.
interface Pointer {
  # What the device is.
  #
  # `identity` is the same for every device of one model, whichever port it is on, since the
  # compositor keeps a device's settings by it (system.mouse.devices): `hid:<vendor>:<product>` in
  # four hex digits apiece, as the HID identifiers are, then `/` and the name the HID transport
  # gives where it gives one, since devices of different kinds can share a vendor and product;
  # `ps2:mouse` or `ps2:pointingStick`; and `virtio:mouse` or `virtio:tablet`. `name` is what a
  # person sees it called, such as the product name a USB device gives.
  #
  # `width` and `height` are one past the largest coordinate a tablet produces: its axis range, not
  # pixels, since a tablet uses its own units and the compositor scales them to its screen. Both are
  # zero for the other kinds.
  #
  # `countsPerInch` is a mouse's resolution where its driver knows it, as the PS/2 driver does from
  # the resolution it sets, and zero where it does not, as for most: HID mice do not say theirs.
  # `wheel` says whether the device has a wheel.
  describe @0 () -> (kind :PointerKind, identity :Text, name :Text, width :UInt32, height :UInt32,
                     countsPerInch :UInt32, wheel :Bool);

  # Reads up to count reports. Reads consume one shared FIFO in report order and remain pending
  # while it is empty, exactly as Keyboard.read does.
  read @1 (count :UInt32) -> (events :List(PointerEvent));
}
