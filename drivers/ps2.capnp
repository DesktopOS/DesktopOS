@0x84f4eab90496b302;

# One device on one of the 8042's two ports, as the controller driver provides it to a class driver.
#
# A byte stream and a way to send commands, which is all a PS/2 port is. The controller cannot know
# what is attached: ports are untyped (a mouse works in either, and a laptop touchpad is on the
# second only by convention), and devices identify themselves only when asked. So the controller
# publishes both and each class driver asks, declining what belongs to the other, as the two USB HID
# drivers and the two virtio input drivers do.
interface Ps2Port {
  # Sends one byte to the device and returns its reply, at most `responses` bytes.
  #
  # One byte rather than a sequence, since the device acknowledges each byte before the next may be
  # sent, and which bytes form a command is the class driver's knowledge.
  #
  # The controller waits up to `wait` milliseconds for the requested bytes, or a second if it is
  # zero, and at most five, and returns what arrived. A reset is given longer, since the device runs
  # its self test before replying: Port::reset waits four seconds, as Linux's libps2 does. Asking
  # for more bytes than a command returns therefore costs the whole wait, so drivers ask for exactly
  # what their command sends; this is why Identify, whose reply length varies, is what each driver
  # uses to test whether the device is its kind. No bytes at all returns kTimedOut.
  #
  # A byte the device sends unprompted while this waits cannot be distinguished from the reply.
  # Drivers therefore configure their device before enabling reporting, as every command sequence
  # here does; the controller does separate the two ports, so a command to one never consumes the
  # other's reports.
  command @0 (byte :UInt8, responses :UInt32, wait :UInt32) -> (response :Data);

  # Up to `count` bytes the device sent unprompted. Reads consume one FIFO in arrival order and stay
  # pending while it is empty, like Keyboard.read and Pointer.read.
  # `times` holds, for each byte, when the interrupt that brought it arrived, in microseconds on
  # the monotonic clock, or zero if the controller cannot say.
  read @1 (count :UInt32) -> (bytes :Data, times :List(UInt64));
}
