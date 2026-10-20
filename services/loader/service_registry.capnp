@0xf8c2a930c5c9763f;

using Rpc = import "/base/rpc/desktop.capnp";

# What every process is created holding, and so the whole of what it may reach. A process given no
# channel can ask for nothing; a process given this can ask for what its manifests declared.
#
# The channel a process is created holding, its bootstrap channel, only accepts `connect`, which
# never replies, so nothing in the process reads it. Everything else is asked on a channel from
# `connect`. A channel end has one queue, and two readers in one process (a coroutine waiting on an
# open while a library opens the Logger on another executor, say) would each take the other's
# replies. `base::openService` and `base::connectRegistry` in <base/registry.h> do this.
interface ServiceRegistry {
  # Each caller gets its own channel rather than sharing one the service has, for the same reason as
  # above. It also lets a service tell callers apart: the kernel attests only which channel a
  # message arrived on, so the channel is the caller's identity.
  #
  # Refused on the bootstrap channel with kAccessDenied.
  open @0 (name :Text) -> (service :UInt32 $Rpc.handle(channel));

  # Serves this interface on `registry` too, for the same program. The caller keeps the other end
  # and reads its replies there; closing it ends the connection.
  connect @1 (registry :UInt32 $Rpc.handle(channel)) -> () $Rpc.oneWay;
}

# Called by the Loader when someone opens one of a service's names.
#
# This system's accept(). Channels are point to point with no third party, so a service does not
# listen; it is told, and the call carries the new caller's end. The service creates a server on it
# and keeps reading this channel for the next. `session` identifies the requesting program in the
# Loader, or zero for the Loader's own opens. `application` names the program: the name it was
# installed under in /Desktop/Apps or /Desktop/Services, the absolute path it was launched from
# anywhere else, and empty for the Loader's own opens. `service` is the name that was opened, which
# tells a program whose manifest declares several names which one the caller wants; it is empty for
# the Loader's own opens. `scopes` are what the caller's manifest declared for this name: `devices`
# for a manifest saying `devices:block` and `devices:keyboard` gets `block` and `keyboard`, and a
# service decides what each means (see library/loader.md#declared-use). The Loader's own opens carry
# the scopes the Loader needs. `sandbox` names the sandbox the program runs in, as its private /tmp
# is named (services/files.md#private-tmp), and is empty for a program that sees the shared /tmp,
# the Loader's own opens among them. The Loader supplies all five on this private channel; a caller
# cannot choose another session's identity, another program's name, scopes it did not declare or
# another sandbox.
interface Provider {
  connect @0 (client :UInt32 $Rpc.handle(channel), session :UInt64, application :Text,
              service :Text, scopes :List(Text), sandbox :Text) -> ();
}
