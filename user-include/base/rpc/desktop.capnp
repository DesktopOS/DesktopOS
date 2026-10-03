@0xd9b6acdb4e687b46;
# What an interface schema imports to say that one of its fields is a handle.
#
# The encoding never learns what a handle is. A field marked here is a UInt32 in the payload holding
# nothing but a present or absent marker, and the handle itself travels in the channel's handle
# array beside the message -- see user-include/base/rpc/envelope.h. This annotation is how the
# generator knows which fields those are, and what kind each is meant to name.
#
# The value is an enumerant rather than text, so a handle type nobody defined is a schema error out
# of capnp compile rather than something the generator discovers.

enum HandleType {
  # Any kind, for a field that passes through whatever it was given; the receiver has no expected
  # kind to check against.
  any @0;

  addressSpace @1;
  channel @2;
  pageset @3;
  port @4;
  process @5;
  thread @6;
  timer @7;
  vmar @8;
  system @9;
  interrupt @10;
  event @11;
}

annotation handle @0xa90665240d42bad6 (field, param) :HandleType;
# Marks a UInt32 field or method parameter as a transferred handle of the given kind.
# The generator sees both declarations as fields, including implicit parameter structs.

annotation oneWay @0x8ac7a994bcf57158 (method) :Void;
# Marks a method one-way: send() reports channel-write status without awaiting a reply.
#   write @0 (message :Text) -> () $oneWay;
# The method must have no results. Generated handler contexts have no reply/fail target.
# A full channel returns a send failure; callers such as logging may choose to drop it.
