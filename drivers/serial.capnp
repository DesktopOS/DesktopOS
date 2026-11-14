@0x8bc11e03e6c4b2f9;

# A byte stream to something outside the machine: one port of a virtio console, and later a UART.
#
# A bus driver publishes each port with this transport under identifiers naming what is on it, and
# the class driver for that binds the port. Bytes have no framing here; the protocol above, such as
# Bluetooth's H4, delimits them. See drivers/virtioconsole/virtioconsole.cpp.
interface SerialPort {
  # Up to `maximum` bytes, in order, as soon as any have arrived; pending while none have. Bytes
  # that arrive while no read is waiting are held, up to a limit beyond which the oldest are
  # dropped and logged. kCanceled once the port is gone.
  read @0 (maximum :UInt32) -> (data :Data);

  # Sends `data`, replying once the device has taken all of it. Writes are sent in the order they
  # arrive. kCanceled once the port is gone.
  write @1 (data :Data) -> ();
}
