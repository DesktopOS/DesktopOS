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

annotation oneWay @0x8ac7a994bcf57158 (method) :Void;
# Marks a method as fire and forget: the caller sends and does not wait, and the service answers
# nothing.
#
#     write @0 (level :Level, tag :Text, message :Text) -> () $oneWay;
#
# The encoding for this already exists -- MessageKind::kOneWay carries no transaction, and a server
# loop already hands one to a handler -- and what was missing was a way to say so in a schema. So
# this annotation changes what the generator emits and nothing below it: `send()` returns the status
# of the write rather than something to await, and the service's context has no reply(), no fail()
# and no reply target, because there is nowhere for any of them to go.
#
# A method marked this way may not declare results. One that did would be describing an answer that
# cannot be sent, and it is refused when the schema is compiled rather than discovered by a caller
# waiting for something that never arrives.
#
# What it costs is that a caller learns nothing except whether the message was written. A full
# channel means the message was dropped, and for a log line that is the right trade -- a caller
# whose speed is set by the logger's is worse than a line that went missing. It is the wrong trade
# for almost everything else, which is why this is per method rather than a property of a channel.
