@0x84f4eab90496b302;

# One device on one of the 8042's two ports, as the controller driver gives it to a class driver.
#
# A byte stream and a way to send a command, which is the whole of what a PS/2 port is. What is on
# one is not something the controller can know: the ports are not typed -- a mouse plugs into
# either, and a laptop's touchpad is on the second only by convention -- and a device says what it
# is only when asked. So the controller publishes both and each class driver asks, then declines
# what the other is for, as the two USB HID drivers and the two virtio input drivers do.
interface Ps2Port {
  # Sends one byte to the device and returns what it answered with, at most `responses` bytes.
  #
  # One byte rather than a sequence, because a device acknowledges each byte of a command before
  # the next may be sent, and which bytes make a command is the class driver's to know.
  #
  # The controller waits a second for the bytes asked for and answers with what arrived, which is
  # long enough for a reset: a device runs its own self test before replying to one, and a
  # keyboard's takes most of half a second. Asking for more than a command answers therefore costs
  # that second, so a driver asks for the number its own command sends -- which is why the one
  # command whose reply has no fixed length, Identify, is what each driver uses to tell whether the
  # device is the kind it drives. No bytes at all is kTimedOut.
  #
  # A byte the device sends while this is waiting and that is not part of the answer cannot be
  # told apart from one that is. A driver therefore configures its device before telling it to
  # report, which is the order every command sequence here is written in; the controller does
  # separate the two ports, so a command to one never swallows the other's reports.
  command @0 (byte :UInt8, responses :UInt32) -> (response :Data);

  # Up to `count` bytes the device sent on its own. Reads consume one FIFO in arrival order and
  # remain pending while it is empty, exactly as Keyboard.read and Pointer.read do.
  read @1 (count :UInt32) -> (bytes :Data);
}
