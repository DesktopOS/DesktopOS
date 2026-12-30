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

# The bus a HID device is reached over.
enum HidBus {
  unknown @0;
  usb @1;
  i2c @2;
  bluetooth @3;
  spi @4;
}

# What a USB HID interface says it is to firmware that reads no report descriptors, by its boot
# subclass and protocol (HID 1.11, 4.2 and 4.3). `unknown` on a bus with no such declaration, which is
# every other one.
enum HidBoot {
  unknown @0;
  none @1;
  keyboard @2;
  mouse @3;
}

# One function of a HID device, as a HID transport provides it to a class driver and to programs.
#
# HID describes itself: the report descriptor says what every report holds, independent of the bus
# that carries it. So a transport (HID over I2C, USB, Bluetooth) publishes each function of the
# device it reaches with this interface, under identifiers naming the function's application
# collections, and the class driver for one of those collections reads the descriptor and the
# function's reports. See drivers/i2c.md#hid-devices.
#
# A program reaches a function through its `hid` name in the device registry ("hid/0"), which needs
# the scope `devices:hid`. Its connection has a FIFO of its own, beside the class driver's, and
# reaches only the function's own reports: input reports of the function's collections, and the
# output and feature reports whose fields are in them. The input and output reports of a keyboard,
# pointer, digitizer or system control are withheld from programs, which may still read and write
# their feature reports. A report outside what a connection reaches fails with kAccessDenied. See
# drivers/i2c.md#programs.
interface HidDevice {
  # The device's identity and its whole report descriptor, every function's collections included.
  # `name` is what the device calls itself, for people to see it by: a USB device's manufacturer and
  # product strings, or a Bluetooth peer's name. Empty where the bus gives none, as HID over I2C
  # does not. `serial` is a USB device's serial number string, empty where it has none.
  #
  # `device` is the transport's name for the whole device, the same for each of its functions,
  # which a program groups them by. `collections` are this function's application collections, as
  # indexes among the descriptor's top-level application collections in the order the descriptor
  # declares them. `withheld` says this connection is kept from the function's input and output
  # reports, which a class driver's never is. `boot` is the boot protocol of the USB interface the
  # function is on, which each of the interface's functions shares.
  describe @0 () -> (vendor :UInt16, product :UInt16, version :UInt16, reportDescriptor :Data,
                     name :Text, serial :Text, bus :HidBus, device :Text,
                     collections :List(UInt16), withheld :Bool, boot :HidBoot);

  # Up to `count` of the function's input reports in arrival order. Reads consume the connection's
  # FIFO and stay pending while it is empty, as Pointer.read does. A report the reader is too slow
  # for is dropped, oldest first. kAccessDenied on a connection the function's input is withheld
  # from. Once the device is gone, reads fail, and a program's connection ends.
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
