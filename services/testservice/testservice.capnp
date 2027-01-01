@0xad58abdd7bdb05a7;
# The schema for the exercises in apps/testsuite. The struct reaches every part of
# the encoding a message crossing a channel will touch -- a fixed field, a
# pointer field, a list, an enum and a union -- and the interface below is what
# tools/capnpc-desktop.py describes.

using Rpc = import "/base/rpc/desktop.capnp";

struct Sample {
  count @0 :UInt32;
  name @1 :Text;
  values @2 :List(UInt64);
  kind @3 :Kind;

  enum Kind {
    quiet @0;
    loud @1;
  }

  payload :union {
    none @4 :Void;
    text @5 :Text;
  }
}

interface TestService {
  # Three shapes the generator has to describe: a method with no handles either
  # way, one whose results carry a handle beside the payload, and one that
  # returns nothing at all. attach's `size` is that payload, whatever a test
  # chooses, and not the pageset's size.

  describe @0 (detail :Text) -> (sample :Sample);
  attach @1 (name :Text) -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64);
  forget @2 () -> ();

  # Exercises manifest authority without accessing physical devices. interruptInvalid uses
  # undefined flags: kInvalid proves the rights check passed. ioPorts grants permission without
  # issuing port I/O; ioPortsInvalid requests a range past the end of the I/O space.
  #
  # The device results describe a device decoding the same ports as ioPorts (`device`), allocate
  # two pages for it and check their addresses (`deviceMemory`, kUnexpected for a bad address),
  # unmap them twice (`deviceUnmap`, then kNotFound for `deviceUnmapAgain`), have a second device
  # reach the first's pages (`deviceMap`: kUnexpected unless the device sees them where they are, has
  # them once, keeps them when the first device and every handle let go, and is refused memory no
  # device was allocated), ask for an invalidation its MMU does not listen to (`deviceInvalidate`,
  # kNoCall), and take its ports and one port past them (`devicePorts`, then kAccessDenied for
  # `devicePortsOutside`).
  authority @3 () -> (rights :UInt64, physical :Int64, duplicate :Int64,
                      interruptInvalid :Int64, ioPorts :Int64, ioPortsInvalid :Int64,
                      device :Int64, deviceMemory :Int64, deviceUnmap :Int64,
                      deviceUnmapAgain :Int64, devicePorts :Int64, devicePortsOutside :Int64,
                      deviceInvalidate :Int64, deviceMap :Int64);

  # Exercises systemIdleStates on firmware processor 0: a table whose first state is a port read
  # (refused), a processor that does not exist, then a real table whose deep state reads port 0x80,
  # which ends at once, so the idle loop enters it without stopping anything. `entered` is how often
  # it did over 100 ms; `restored` is the result of returning the processor to halting. Skipped
  # (`installed` kCanceled) when the processor already has deep states, as on hardware with _CST.
  idleStates @4 () -> (invalid :Int64, unknown :Int64, installed :Int64, entered :UInt64,
                       restored :Int64);

  # Exercises systemPerformanceStates without changing any frequency: states naming a register the
  # kernel will not write (the time stamp counter), then a processor that does not exist. QEMU has
  # no _PSS, so nothing is ever installed here. Then systemPerformancePreference with a preference
  # that does not exist, which changes nothing either.
  performanceStates @5 () -> (invalidRegister :Int64, unknown :Int64, unknownPreference :Int64);

  # Moves the real-time clock by `seconds` with clockSet, for checking that the network service
  # sets it back from a time server.
  shiftClock @6 (seconds :Int64) -> (status :Int64);

  # A handle in a request, for the send-ownership checks in apps/testsuite/rpc.cpp, which never
  # send it to this service: they answer it themselves or not at all.
  keep @7 (pages :UInt32 $Rpc.handle(pageset)) -> ();

  # The RPC round-trip benchmark in apps/testsuite: echo returns its argument, and systemCalls how
  # many system calls the serving thread has made, read before and after a run of echoes.
  echo @8 (data :Data) -> (data :Data);
  systemCalls @9 () -> (count :UInt64);

  # Handles of any kind in a list, both ways, for the checks in apps/testsuite/rpc.cpp: `returned`
  # is `given` in the same order, and `types` the ObjectType of each, zero for an absent one.
  carry @10 (given :List(UInt32) $Rpc.handle(any))
      -> (types :List(UInt32), returned :List(UInt32) $Rpc.handle(any));

  # Ends the service with exit `code`, for checking what the Loader does when a service ends (see
  # library/loader.md#when-a-service-ends). Never answered.
  fail @11 (code :Int64) -> ();

  # Memory allocated for a device there is not, which another device can be given (see
  # apps/testsuite/presenting.cpp).
  allocateForDevice @12 (size :UInt64) -> (pages :UInt32 $Rpc.handle(pageset));
}
