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
  # returns nothing at all.

  describe @0 (detail :Text) -> (sample :Sample);
  attach @1 (name :Text) -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64);
  forget @2 () -> ();

  # Reports the System handle this manifest granted and exercises both its allowed operations and
  # the two things deliberately stripped from it.
  #
  # ioPorts is a granted range and ioPortsInvalid one past the end of the I/O space; ioPortEcho is
  # what came back out of a port inside the granted range after a byte was written to it, or -1 on
  # an architecture with no I/O space, where the grant answers kNoCall and nothing is attempted.
  authority @3 () -> (rights :UInt64, contiguous :Int64, physical :Int64, duplicate :Int64,
                      interrupt :Int64, acknowledge :Int64,
                      ioPorts :Int64, ioPortsInvalid :Int64, ioPortEcho :Int32);
}
