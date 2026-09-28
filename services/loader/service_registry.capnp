@0xf8c2a930c5c9763f;

using Rpc = import "/base/rpc/desktop.capnp";

# What every process is created holding, and so the whole of what it may reach. A process given no
# channel can ask for nothing; a process given this can ask for what its manifests declared.
interface ServiceRegistry {
  # Each caller gets its own channel rather than sharing one the service has: a channel end is one
  # endpoint, and two callers sharing it would read each other's replies. It also lets a service
  # tell callers apart: the kernel attests only which channel a message arrived on, so the channel
  # is the caller's identity.
  open @0 (name :Text) -> (service :UInt32 $Rpc.handle(channel));
}

# Called by the Loader when someone opens one of a service's names.
#
# This system's accept(). Channels are point to point with no third party, so a service does not
# listen; it is told, and the call carries the new caller's end. The service creates a server on it
# and keeps reading this channel for the next. `session` identifies the requesting program in the
# Loader, or zero for the Loader's own opens. The Loader supplies it on this private channel; a
# caller cannot choose another session's identity.
interface Provider {
  connect @0 (client :UInt32 $Rpc.handle(channel), session :UInt64) -> ();
}
