@0xf8c2a930c5c9763f;

using Rpc = import "/base/rpc/desktop.capnp";

# What every process is created holding, and so the whole of what it may reach. A process given no
# channel can ask for nothing; a process given this can ask for what its manifests declared.
interface ServiceRegistry {
  # A channel to the service under this name, starting the program that provides it if none is
  # running yet. kNotFound is a name nothing declares.
  #
  # A channel of its own for every caller, rather than a share of one the service already has. A
  # channel end is one endpoint: two callers holding it would share a queue and read each other's
  # replies. It is also what makes a service able to tell its callers apart at all -- the kernel
  # attests which channel a message arrived on and nothing else about who sent it, so the channel is
  # the identity, and one per caller is what having identities means here.
  open @0 (name :Text) -> (service :UInt32 $Rpc.handle(channel));
}

# What the Loader says to a service when somebody opened one of its names.
#
# This is the accept() of this system. A service does not listen -- there is nothing to listen on,
# since a channel is point to point and has no third party -- so instead it is told, and what it is
# told carries the new caller's end. The service builds one server on it and goes on reading this
# for the next one.
interface Provider {
  connect @0 (client :UInt32 $Rpc.handle(channel)) -> ();
}
