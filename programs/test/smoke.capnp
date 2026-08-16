@0xad58abdd7bdb05a7;
# The schema for the exercises in init.cpp. The struct reaches every part of the
# encoding a message crossing a channel will touch -- a fixed field, a pointer
# field, a list, an enum and a union -- and the interface below is what
# tools/capnpc-desktop.py describes.

using Rpc = import "/base/rpc/desktop.capnp";

struct Smoke {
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

interface Smoker {
  # Three shapes the generator has to describe: a method with no handles either
  # way, one whose results carry a handle beside the payload, and one that
  # returns nothing at all.

  describe @0 (detail :Text) -> (smoke :Smoke);
  attach @1 (name :Text) -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64);
  forget @2 () -> ();
}
