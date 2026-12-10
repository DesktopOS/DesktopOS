@0xa6f3298a01ec10e6;

using Touchpad = import "/touchpad.capnp";

# One touchscreen: a surface over a display that knows where each finger is.
#
# Drivers report contacts in the device's units, as touchpads' do. Which display the surface covers,
# and what touches do, are the compositor's; see services/windows.md#touchscreens.

# Everything on the surface at one instant, as Touchpad.TouchpadFrame without a button. A contact's
# y increases downward.
struct TouchscreenFrame {
  # When the device sampled this frame, in microseconds on a clock of the driver's own that only
  # increases. Differences are meaningful; the value is not related to any other clock.
  time @0 :UInt64;

  contacts @1 :List(Touchpad.Contact);

  # When the frame's last report reached the machine, in microseconds on the monotonic clock, as
  # TouchpadFrame's `arrived`.
  arrived @2 :UInt64;
}

interface Touchscreen {
  # The surface. `width` and `height` are its range in device units, which span the display it
  # covers, and the micrometer sizes its physical extent, so a touch's movement can be measured in
  # distance; zero where the device gives none. `contacts` is the most the device reports at once.
  describe @0 () -> (width :UInt32, height :UInt32, widthMicrometers :UInt32,
                     heightMicrometers :UInt32, contacts :UInt8);

  # Up to `count` frames in order. Pending while none is waiting, as Touchpad.read is.
  read @1 (count :UInt32) -> (frames :List(TouchscreenFrame));
}
