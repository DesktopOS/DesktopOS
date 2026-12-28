@0xc1d5f3a86e2b9470;

using Rpc = import "/base/rpc/desktop.capnp";

# The SSH server, which lets other computers log in to this one while Remote Login is on, as the
# system's own services reach it. Who may log in, and who is, is the Policy service's to say
# (services/policy/policy.capnp). See services/ssh.md.
interface Ssh {
  # Answered at once by a server that is running, which starts one that was not. One ends again when
  # Remote Login is off.
  started @0 () -> ();
}
