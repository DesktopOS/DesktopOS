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
  transfer @2 (endpoint :UInt8,
               buffer   :UInt32 $Rpc.handle(pageset),
               offset   :UInt64,
               length   :UInt32)
           -> (transferred :UInt32, time :UInt64);

  clearHalt @3 (endpoint :UInt8) -> ();
}
