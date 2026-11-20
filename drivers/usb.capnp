@0xc53b94334c318e7c;

using Rpc = import "/base/rpc/desktop.capnp";

enum UsbSpeed {
  unknown   @0;
  low       @1;
  full      @2;
  high      @3;
  super     @4;
  superPlus @5;
}

struct UsbEndpoint {
  address        @0 :UInt8;
  attributes     @1 :UInt8;
  maxPacketSize  @2 :UInt16;
  interval       @3 :UInt8;
  maxBurst       @4 :UInt8;
  mult           @5 :UInt8;
  bytesPerInterval @6 :UInt16;
}

# One configured USB interface. Device-wide identity is repeated because an interface is the unit
# published to a class driver and may be reached without any sibling interface being bound.
struct UsbInterface {
  deviceVendor       @0 :UInt16;
  deviceProduct      @1 :UInt16;
  deviceRelease      @2 :UInt16;
  deviceClass        @3 :UInt8;
  deviceSubclass     @4 :UInt8;
  deviceProtocol     @5 :UInt8;
  speed              @6 :UsbSpeed;
  address            @7 :UInt8;
  configuration      @8 :UInt8;
  interfaceNumber    @9 :UInt8;
  alternateSetting   @10 :UInt8;
  interfaceClass     @11 :UInt8;
  interfaceSubclass  @12 :UInt8;
  interfaceProtocol  @13 :UInt8;
  endpoints          @14 :List(UsbEndpoint);
}

# The transport xHCI gives to one interface driver. Buffers are copied through controller-owned
# DMA memory; a class driver never supplies a physical address to the controller.
interface UsbDevice {
  info @0 () -> (interface :UsbInterface);

  # A request the device stalls fails with kNotReady, and one it does not answer with kTimedOut
  # after five seconds; either way the next request goes ahead.
  control @1 (requestType :UInt8,
              request     :UInt8,
              value       :UInt16,
              index       :UInt16,
              buffer      :UInt32 $Rpc.handle(pageset),
              offset      :UInt64,
              length      :UInt32)
          -> (transferred :UInt32);

  # `time` is when the interrupt reporting the transfer complete arrived, in microseconds on the
  # monotonic clock, or zero if the controller cannot say: for an interrupt endpoint, when the
  # device's report reached the machine.
  #
  # A control or bulk transfer fails with kTimedOut after five seconds. An interrupt transfer has no
  # deadline, and neither does a bulk IN transfer that is `patient`, for a device that sends when it
  # has something, as a Bluetooth controller sends ACL data: it waits until the device sends, and
  # removing the device ends it with kCanceled. A patient transfer copies through a page of the
  # endpoint's own, so it moves at most a page, and from then on so does every transfer on that
  # endpoint; it holds up no other endpoint. `patient` means nothing for other endpoints.
  #
  # A stall fails with kNotReady and leaves the endpoint halted until `clearHalt`. Another error,
  # such as a transaction error, fails with kUnexpected, and the next transfer on the endpoint runs.
  transfer @2 (endpoint :UInt8,
               buffer   :UInt32 $Rpc.handle(pageset),
               offset   :UInt64,
               length   :UInt32,
               patient  :Bool)
           -> (transferred :UInt32, time :UInt64);

  # After a transfer fails with kNotReady, which a stall on the endpoint answers: clears the halt in
  # the device and the controller, so that transfers on the endpoint run again.
  clearHalt @3 (endpoint :UInt8) -> ();

  # Lets the controller suspend the device (USB 2.0, 9.1.1.6) once nothing has moved on it for two
  # seconds, if every interface a driver has used allows it; until then, and with `allowed` false,
  # it keeps running. An interface no driver has called anything but `info` on allows it. While the
  # device is suspended an interrupt transfer, or a patient one, stays pending, and the device may
  # signal a remote wakeup when it has something for it; any other transfer or request resumes the
  # device first, which takes about 50 ms, and longer behind a hub that suspended too. A device that
  # cannot signal a remote wakeup is not suspended while such a transfer is pending, and only USB 2
  # devices are suspended. `allowed` false resumes a device suspended meanwhile, and replies once it
  # runs; kCanceled if it is gone.
  allowSuspend @4 (allowed :Bool) -> ();
}
