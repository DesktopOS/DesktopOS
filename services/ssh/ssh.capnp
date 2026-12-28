@0xc1d5f3a86e2b9470;

using Rpc = import "/base/rpc/desktop.capnp";

# The SSH server, which lets other computers log in to this one while Remote Login is on, as the
# system's own services reach it. Who may log in, and who is, is the Policy service's to say
# (services/policy/policy.capnp). See services/ssh.md.
interface Ssh {
  # Answered at once by a server that is running, which starts one that was not. One ends again when
  # Remote Login is off.
  started @0 () -> ();

  # Opens a second terminal over the one last typed at in the remote session `session`, as
  # Provider.connect names one, for the Open service to start a program on: `pages` and `event` are
  # the end programs have, for Loader.launch's ring fields, and `type` and `color` are TERM and
  # COLORTERM as the client has them, which are its to choose. What the session's shell writes is
  # held back until every program has closed it. See services/ssh.md#a-second-terminal.
  #
  # kAccessDenied unless the caller was given `ssh:terminal`, which only the Open service declares;
  # kNotReady for a session that has ended or has no terminal; kBusy while there already is a second
  # one over it; kTimedOut when the terminal at the other end did not answer.
  terminal @1 (session :UInt64)
      -> (terminal :UInt32, pages :UInt32 $Rpc.handle(pageset), event :UInt32 $Rpc.handle(event),
          type :Text, color :Text);

  # Says which program `terminal` was opened for, once it has started: it is told of Ctrl-C, of the
  # terminal's size as that changes and of its going away. `process` needs kAttention and
  # kDuplicate. kAccessDenied as for `terminal`; a terminal that is gone is no error.
  program @2 (session :UInt64, terminal :UInt32, process :UInt32 $Rpc.handle(process)) -> ();
}
