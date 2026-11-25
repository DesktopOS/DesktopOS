@0xe58c2b0f9a7d4c31;

# One input report, as a transport received it.
struct HidReport {
  # The report, starting with its report ID when the descriptor declares IDs.
  data @0 :Data;

  # When it reached the machine, in microseconds on the monotonic clock, or zero if the transport
  # cannot say: for USB, when the interrupt reporting the transfer complete arrived, and for I2C,
  # when the read of the input register finished.
  time @1 :UInt64;
}

# One function of a HID device, as a HID transport provides it to a class driver.
#
# HID describes itself: the report descriptor says what every report holds, independent of the bus
# that carries it. So a transport (HID over I2C, USB, Bluetooth) publishes each function of the
# device it reaches with this interface, under identifiers naming the function's application
# collections, and the class driver for one of those collections reads the descriptor and the
# function's reports. See drivers/i2c.md#hid-devices.
interface HidDevice {
  # The device's identity and its whole report descriptor, every function's collections included.
  # `name` is what the device calls itself, for people to see it by: a USB device's manufacturer and
  # product strings, or a Bluetooth peer's name. Empty where the bus gives none, as HID over I2C
  # does not.
  describe @0 () -> (vendor :UInt16, product :UInt16, version :UInt16, reportDescriptor :Data,
                     name :Text);

  # Up to `count` of the function's input reports in arrival order. Reads consume one FIFO and stay pending while it
  # is empty, as Pointer.read does. A report the reader is too slow for is dropped, oldest first.
  # kCanceled once the device is gone.
  read @1 (count :UInt32) -> (reports :List(HidReport));

  # A feature report's body, after its ID. kUnexpected if the device does not answer: some features
  # can be written and not read.
  getFeature @2 (reportId :UInt8) -> (report :Data);

  # Writes a feature report. `report` is the body, after its ID, as long as the descriptor says.
  setFeature @3 (reportId :UInt8, report :Data) -> ();

  # Sends an output report, such as a keyboard's lights. `report` is the body, after its ID, as long
  # as the descriptor says. A transport whose device is away for a while, as a Bluetooth peer is
  # between connections, keeps the last report of each ID and sends it again when the device is
  # back. kUnexpected if the device refuses it.
  setOutput @4 (reportId :UInt8, report :Data) -> ();
}
