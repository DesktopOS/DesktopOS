@0xa0c62e2a6d15e9d0;

# Buttons are named independently of any bus protocol, exactly as keys are. A virtio driver
# translates evdev codes into these; a future USB HID driver can translate usages into the same
# interface.
#
# `none` is a report that changed no button, which is most of them. A button this interface does
# not name is dropped by the driver rather than reported as `none`, so a caller never sees a press
# it cannot attribute.
enum Button {
  none   @0;
  left   @1;
  right  @2;
  middle @3;
}

enum ButtonAction {
  release @0;
  press   @1;
}

# How a report says the pointer moved.
#
# Both, because both kinds of device exist and neither is the general case. A tablet and a
# touchscreen know where they are; a mouse only knows that it moved. A driver reports what its
# device reports and converts nothing: turning motion into a position needs to know how large the
# screen is, and a driver has no business knowing that. The compositor does, so the compositor is
# where the cursor lives.
enum Motion {
  # This report moved nothing. A button or a wheel on its own.
  none     @0;

  # Where the pointer is, in the axis range `axes` reports. What a tablet or a touchscreen says.
  absolute @1;

  # How far it moved, in whatever units the device counts in. What a mouse says.
  relative @2;
}

# One report: an atomic change of what the pointer is doing.
#
# A report and not an event, which is the unit evdev's EV_SYN delimits and the unit a device
# actually produces. A movement and the button that went down during it happened together, and
# splitting them would be inventing an order the hardware did not have.
#
# A report that changes two buttons at once is two of these, and only the first carries the motion.
struct PointerEvent {
  motion @0 :Motion;

  # Meaningless when `motion` is none. Signed for the relative case; an absolute position is never
  # negative but shares the fields, because two spellings of a coordinate is one more than a caller
  # should have to read.
  x @1 :Int32;
  y @2 :Int32;

  button @3 :Button;
  action @4 :ButtonAction;

  # Wheel detents, positive away from the user and to the right. Zero in a report that had none.
  scrollVertical @5 :Int32;
  scrollHorizontal @6 :Int32;
}

# One pointer.
interface Pointer {
  # What this device reports in.
  #
  # `width` and `height` are one past the largest coordinate an absolute device produces, which is
  # the axis range and not a number of pixels: a tablet counts in its own units and the compositor
  # scales them onto whatever screen it has. Both are zero for a relative device, which has no range
  # to report.
  axes @0 () -> (absolute :Bool, width :UInt32, height :UInt32);

  # Reads up to count reports. Reads consume one shared FIFO in report order and remain pending
  # while it is empty, exactly as Keyboard.read does.
  read @1 (count :UInt32) -> (events :List(PointerEvent));
}
