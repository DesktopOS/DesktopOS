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
  # Any kind. For a field that carries whatever it was given, which a receiver then has nothing to
  # check the arriving kind against.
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
}

annotation handle @0xa90665240d42bad6 (field, param) :HandleType;
# Marks a UInt32 field as carrying a handle of the given kind.
#
# Both targets, because the two places one can be written are different kinds of declaration to
# capnp even though they reach the generator the same way. A named struct has fields:
#
#     struct Mount { root @0 :UInt32 $handle(channel); }
#
# while what a method takes and returns is written as parameters:
#
#     open @1 (key :Text) -> (channel :UInt32 $handle(channel));
#
# capnp turns the second into an implicit struct whose fields carry the annotation through, so the
# generator walks fields either way and does not have to know which spelling produced them.
