@0xbf2e7a41c9d3065a;

# One touchpad: a surface that knows where each finger is.
#
# Drivers report contacts, not motion. Turning contacts into a cursor, scrolling, clicks and other
# gestures is the compositor's, where it can follow settings and the screen; see drivers/i2c.md.

# One finger, or something the device took for one, in one frame.
struct Contact {
  # Stable while the contact stays on the surface; reused afterwards.
  identifier @0 :UInt32;

  # In the device's units, from zero to one less than the width and height `describe` reports, with
  # y increasing toward the user.
  x @1 :Int32;
  y @2 :Int32;

  # False in the frame where the contact lifts, which is reported once with its last position.
  touching @3 :Bool;

  # False when the device judges the contact to be a palm or other unintended touch. Its position
  # is still reported, so it can be followed.
  finger @4 :Bool;
}

# Everything on the surface at one instant.
struct TouchpadFrame {
  # When the device sampled this frame, in microseconds on a clock of the driver's own that only
  # increases. Differences are meaningful; the value is not related to any other clock.
  time @0 :UInt64;

  contacts @1 :List(Contact);

  # Whether the button is down: the whole surface, on a clickpad.
  button @2 :Bool;

  # When the frame's last report reached the machine, in microseconds on the monotonic clock, as
  # its transport timed it (HidReport.time in drivers/hid.capnp): for HID over I2C, when the read
  # of the input register finished. Stands for KeyEvent's time; see
  # library/trace.md#input-to-photon.
  arrived @3 :UInt64;
}

interface Touchpad {
  # The surface. `width` and `height` are its range in device units, and the micrometer sizes its
  # physical extent, so motion can be measured in distance. `contacts` is the most the device
  # reports at once. `clickpad` means the surface itself is the button, so which button a press
  # means is for the compositor to decide.
  describe @0 () -> (width :UInt32, height :UInt32, widthMicrometers :UInt32,
                     heightMicrometers :UInt32, contacts :UInt8, clickpad :Bool);

  # Up to `count` frames in order. Pending while none is waiting, as Pointer.read is.
  read @1 (count :UInt32) -> (frames :List(TouchpadFrame));
}
