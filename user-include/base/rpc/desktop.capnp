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

# Each kind is one the receiver checks an arriving handle against, and one with an owning wrapper in
# user-include/base for the generated field to hold it in. `any` is checked against nothing and held
# as a base::OwnedHandle, for a field that carries handles on to someone else without using them,
# such as the handles Loader.launch gives a new process.
enum HandleType {
  addressSpace @0;
  channel @1;
  pageset @2;
  port @3;
  process @4;
  thread @5;
  timer @6;
  vmar @7;
  system @8;
  interrupt @9;
  event @10;
  suspend @11;
  device @12;
  any @13;
  exception @14;
}

annotation handle @0xa90665240d42bad6 (field, param) :HandleType;
# Marks a UInt32 field or method parameter as a transferred handle of the given kind, or a
# List(UInt32) as a list of them, each element a marker of its own. A list's handles follow the
# fields declared before it in the channel's handle array, in the list's order, and a message
# carries at most base::rpc::kMaxMessageHandles in all.
# The generator sees both declarations as fields, including implicit parameter structs.

annotation speaks @0x8ae7c05520564dd5 (field, param) :Text;
# Names the interface spoken over a handle of kind channel, or over each in a list of them: the one
# its far end serves, by the interface's name in its own schema, which need not be imported here.
#   root @0 () -> (root :UInt32 $Rpc.handle(channel) $Rpc.speaks("Directory"));
# Nothing checks it on arrival. It is for whatever has to know a channel's interface without being
# told otherwise, as the service fuzzer does to call what a result returns and to pass a parameter a
# channel of its kind (fuzzing.md#service-interfaces).

annotation oneWay @0x8ac7a994bcf57158 (method) :Void;
# Marks a method one-way: send() reports channel-write status without awaiting a reply.
#   write @0 (message :Text) -> () $oneWay;
# The method must have no results. Generated handler contexts have no reply/fail target.
# A full channel keeps the message up to the outbox's limits (see Outbox in message.h) and
# returns a send failure past them; callers such as logging may choose to drop it.

annotation secret @0xd3e1f0c6a8b25e47 (method, interface) :Void;
# Marks a method, or every method of an interface, as carrying something secret in its parameters
# or results, such as a password or a key. Generated code marks its calls and replies with
# MessageFlags::kSecret, and a traced message so marked is recorded without its payload. See
# library/trace.md#messages.
#   password @4 (host :Text) -> (password :Text) $secret;
