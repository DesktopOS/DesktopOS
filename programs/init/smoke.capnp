@0xad58abdd7bdb05a7;
# A schema for the exercise in init.cpp that shows the vendored Cap'n Proto
# runtime encoding and decoding. It is not an interface: the RPC layer above
# this has its own, and this only has to reach every part of the encoding that
# a message crossing a channel will touch -- a fixed field, a pointer field, a
# list, an enum and a union.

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
