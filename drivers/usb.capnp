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

# What turns a USB host controller on and off: the transport of a controller identified as
# `xhci:switched`, which is there only while something is plugged in. Its registers are not touched
# except while it runs.
interface UsbHostSwitch {
  # Waits until the controller is to do other than it does, which `running` says: false promises that
  # nothing touches it any longer, and it may then lose its power and everything in it. Once it is to
  # run it is started as if for the first time. One call waits at a time, and a newer one ends the
  # older with kCanceled.
  next @0 (running :Bool) -> (run :Bool);
}

# One interface of the configuration Xhci selected, in its current alternate setting. Device-wide
# identity is repeated because an interface is the unit published to a class driver and may be
# reached without any sibling interface being bound. Of a device's configurations, Xhci selects the
# first whose first interface is not vendor-specific, passing over a first that is only RNDIS, as
# Linux does without a driver of the device's own: so a Realtek adapter runs CDC Ethernet.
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

  # The current setting's endpoints.
  endpoints          @14 :List(UsbEndpoint);

  # Every descriptor that follows the current setting's interface descriptor in the configuration,
  # up to the next interface descriptor, in order, but for its endpoint descriptors and their
  # SuperSpeed companions, which `endpoints` gives, and interface association descriptors: the
  # class- and vendor-specific ones, such as CDC's functional descriptors and HID's class
  # descriptor.
  descriptors        @15 :Data;

  # The interface's alternate settings, in the order the configuration lists them.
  alternateSettings  @16 :List(UsbAlternateSetting);
}

# One of an interface's alternate settings, from which a class driver chooses: the endpoints it has,
# whose bandwidth a stream needs (USB 2.0, 5.6.3), and its class- and vendor-specific descriptors, as
# UsbInterface.descriptors has the current setting's, such as those that say what format an audio
# interface streams in it.
struct UsbAlternateSetting {
  number      @0 :UInt8;
  endpoints   @1 :List(UsbEndpoint);
  descriptors @2 :Data;
}

# What one service interval of a stream brought; see UsbDevice.startStream.
struct UsbPacket {
  length @0 :UInt32;

  # The controller missed the interval, or the packet had an error, which isochronous transfers do
  # not repeat. What did arrive of it is left out, so `length` is 0.
  lost   @1 :Bool;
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
  # A control, bulk or interrupt OUT transfer fails with kTimedOut after five seconds. An interrupt IN
  # transfer has no deadline, and neither does a bulk IN transfer that is `patient`, for a device
  # that sends when it has something, as a Bluetooth controller sends ACL data or a network adapter
  # frames: it waits until the device sends, and removing the device ends it with kCanceled. A patient
  # transfer copies through a buffer of the endpoint's own, which the first patient transfer sizes, a
  # page or its length if longer, up to 64 KB; from then on every transfer on that endpoint moves at
  # most that much. It holds up no other endpoint. `patient` means nothing for other endpoints. An
  # interrupt transfer, either way, moves at most a page.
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
  # device is suspended an interrupt IN transfer, or a patient one, stays pending, and the device may
  # signal a remote wakeup when it has something for it; any other transfer or request resumes the
  # device first, which takes about 50 ms, and longer behind a hub that suspended too. A device that
  # cannot signal a remote wakeup is not suspended while such a transfer is pending, and only USB 2
  # devices are suspended. `allowed` false resumes a device suspended meanwhile, and replies once it
  # runs; kCanceled if it is gone.
  allowSuspend @4 (allowed :Bool) -> ();

  # Selects one of the interface's alternate settings (USB 2.0, 9.4.10), and answers with the
  # interface as it now is, whose endpoints are the new setting's. Every interface starts in setting
  # 0, and a CDC data interface, for one, has its endpoints only in setting 1. A transfer pending on
  # an endpoint of the setting being replaced ends with kCanceled, as one waiting to start on it
  # does, and the device's data toggles start again. Selecting the current setting again does the
  # same. kInvalid for a setting the interface does not have, kNotReady if the device stalled the
  # request, and the interface then stays in its old setting.
  selectAlternate @5 (setting :UInt8) -> (interface :UsbInterface);

  # Opens another interface of the same device, for a driver whose function spans interfaces: a CDC
  # network function's data interface, which its communication interface's Union descriptor names.
  # The channel speaks UsbDevice for that interface, which is published on its own as well. kNotReady
  # while a driver holds the interface, having called it for more than `info`; kNotFound if the
  # configuration has no such interface.
  openInterface @6 (number :UInt8) -> (device :UInt32 $Rpc.handle(channel));

  # Begins a stream, which moves what a device sends or takes at its own pace. This describes one on
  # an IN endpoint; sendBlock describes the other kind, on an isochronous OUT endpoint.
  #
  # Keeps an isochronous or bulk IN endpoint reading, with transfers always queued ahead, so that
  # nothing a device sends at its own pace, as a camera does, is missed between one transfer and the
  # next. `buffer` is `blocks` blocks of `blockSize` bytes, 2 to 64 of them, which nextBlock hands
  # over in turn. A block holds what one transfer brought. On an isochronous endpoint that is
  # `packets` service intervals, as many as fit at the most the endpoint sends in one; on a bulk
  # endpoint it is one packet of up to `blockSize`, which is then at most 64 KB and a multiple of the
  # endpoint's packet size. The device stays awake while a stream runs.
  #
  # kInvalid for any other endpoint, or sizes that do not fit it; kNotReady while the endpoint has a
  # stream or a transfer; kNoMemory if the controller's memory is full. `transfer` answers
  # kNotReady on the endpoint meanwhile.
  startStream @7 (endpoint  :UInt8,
                  buffer    :UInt32 $Rpc.handle(pageset),
                  blockSize :UInt32,
                  blocks    :UInt32)
              -> (packets :UInt32);

  # Waits for the stream's next block, and gives back the one the previous call answered. The block's
  # packets lie one after another from its start. `time` is when the controller reported the last of
  # them, in microseconds on the monotonic clock, and never before the previous block's.
  # `dropped` is not zero when something is missing between the previous block and this one: it counts
  # the blocks thrown away because every block of the buffer was full, and the times the controller
  # ran out of transfers. One call waits at a time; another answers kNotReady.
  #
  # A stream ends by itself, and this fails, with kCanceled when the device goes, the machine
  # suspends or the interface's setting changes; and, on a bulk endpoint, with kNotReady for a stall,
  # which clearHalt clears, and kUnexpected for another error. kInvalid with no stream, or one that
  # sends.
  nextBlock @8 (endpoint :UInt8)
            -> (block :UInt32, packets :List(UsbPacket), time :UInt64, dropped :UInt32);

  # Ends the endpoint's stream, if it has one. A nextBlock or sendBlock waiting fails with kCanceled,
  # and nothing more is written to the buffer once this answers.
  stopStream @9 (endpoint :UInt8) -> ();

  # Sends packets on an isochronous OUT endpoint that startStream was called on, for a device that
  # plays what it is sent, as a Bluetooth controller does a voice. They lie one after another from the
  # start of `block`, are each `lengths` long, up to the most the endpoint takes in an interval, and
  # number as many as startStream answered, at most. Each takes a service interval of its own, after
  # those of the blocks sent before; an interval with none carries nothing. Answers once the last
  # was sent, or the controller missed its interval, and the block may be filled again.
  #
  # Fails as nextBlock does when the stream ends. kNotReady for a block still being sent, and kInvalid
  # with no such stream, or for a block or lengths out of range.
  sendBlock @10 (endpoint :UInt8, block :UInt32, lengths :List(UInt16)) -> ();
}
