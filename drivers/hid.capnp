@0xe58c2b0f9a7d4c31;

# One HID device, as a HID transport provides it to a class driver.
#
# HID describes itself: the report descriptor says what every report holds, independent of the bus
# that carries it. So a transport (HID over I2C here, USB later) publishes the device it reaches with
# this interface, under identifiers naming its application collections, and the class driver for
# one of those collections reads the descriptor and the reports. See drivers/i2c.md.
interface HidDevice {
  # The device's identity and report descriptor.
  describe @0 () -> (vendor :UInt16, product :UInt16, version :UInt16, reportDescriptor :Data);

  # Up to `count` input reports in arrival order, each starting with its report ID when the
  # descriptor declares IDs. Reads consume one FIFO and stay pending while it is empty, as
  # Pointer.read does. A report the reader is too slow for is dropped, oldest first.
  read @1 (count :UInt32) -> (reports :List(Data));

  # A feature report's body, after its ID. kUnexpected if the device does not answer: some features
  # can be written and not read.
  getFeature @2 (reportId :UInt8) -> (report :Data);

  # Writes a feature report. `report` is the body, after its ID, as long as the descriptor says.
  setFeature @3 (reportId :UInt8, report :Data) -> ();
}
