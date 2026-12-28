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
  # `facet` names which of the service's protocols the channel is to speak, for a service that
  # speaks more than one, such as the key agent's ssh-agent protocol beside its own interface. It is
  # the caller's choice and carries no authority: what the caller may do is decided by the name and
  # its scopes, as it is without one. Empty for a service's own interface.
  #
  # `optional` says the caller asks on its program's behalf without knowing whether the program
  # declares `name`, as the window library asks for `open` to join a program's single instance
  # (services/open.md#single-instances): a refusal is then the expected answer for most programs, and
  # the Loader does not log it as the program's mistake.
  #
  # Refused on the bootstrap channel with kAccessDenied.
  open @0 (name :Text, facet :Text, optional :Bool) -> (service :UInt32 $Rpc.handle(channel));

  # Serves this interface on `registry` too, for the same program. The caller keeps the other end
  # and reads its replies there; closing it ends the connection.
  connect @1 (registry :UInt32 $Rpc.handle(channel) $Rpc.speaks("ServiceRegistry"))
      -> () $Rpc.oneWay;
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
# the Loader's own opens among them. `kept` says whether the program is an application, whose own
# state services keep under `application`: a program in the system but a tool, or one in a bundle
# installed in /User/Apps (library/loader.md#installed-bundles), started by the Loader or opened as
# itself. For any other program, a name is only a path whatever is written there next would take,
# and for one another program started, the starter chose its arguments and environment and may
# hold its process, so nothing is kept for it: no recent documents, chosen folders or secrets.
#
# `payer` is the caller's process, by a handle carrying only kCharge, kDuplicate and kTransfer: the
# account the service charges the bulk memory it makes for this connection to (pagesetCharge), such
# as a window's buffers, a socket's rings or a file in /tmp, so the program that asked for the memory
# is what its page limit and the out-of-memory killer count it against. A service that hands the
# connection's work to another, as Vfs mounts /tmp for a caller, passes a duplicate on. Absent for
# the Loader's own opens, whose memory stays the service's. See
# kernel/memory/memory.md#charging-a-services-clients.
#
# `launchers` are the sessions of the programs that launched the caller, the one that launched it
# first, then the one that launched that, and so on, at most 16 of them, whether or
# not each still runs; empty for a program the Loader started itself and for the Loader's own
# opens. The compositor gives a new window the focus when the program with the focus launched its
# program (services/windows.md#input).
#
# `guest` names the Linux guest the caller acts on behalf of, as Loader.actFor said of it or of a
# program that launched it, so that a service asking a person about the caller can say whose doing it
# is: a command a program in Linux runs on the host (services/vms.md#desktop-commands-in-linux) is the
# guest's. Empty for any other program.
#
# `remote` is the remote session the caller belongs to, as Loader.launch's `remote` said of it or of
# a program that launched it, or zero for a program started at the computer. Nobody is at the computer
# to answer for it, so a service that would ask the person refuses with kRemote instead.
#
# The Loader supplies all of these on this private channel; a caller cannot choose another
# session's identity, another program's name, scopes it did not declare, another sandbox, an
# identity it has not got, another guest, a way out of its remote session or another process to pay.
# `facet` is what the caller asked ServiceRegistry.open for, which a service that speaks one protocol
# on every connection ignores.
interface Provider {
  connect @0 (client :UInt32 $Rpc.handle(channel), session :UInt64, application :Text,
              service :Text, scopes :List(Text), sandbox :Text, facet :Text, kept :Bool,
              payer :UInt32 $Rpc.handle(process), launchers :List(UInt64), guest :Text,
              remote :UInt64) -> ();
}
