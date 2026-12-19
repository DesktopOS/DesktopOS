@0x8068a99d1c8d0157;

using Rpc = import "/base/rpc/desktop.capnp";

# Linux in a virtual machine. See services/vms.md.
interface VmManager {
  # A command in the Linux guest, which is started if it is not running. `session` is a stream of
  # bytes to the agent's command port, on which the caller sends Start first
  # (services/vms/agent.md). `status` is kNotFound when the Linux component is not installed,
  # kNoCall when this computer cannot run virtual machines, and otherwise why the guest could not
  # start; `session` is there only on success.
  #
  # `directory`, where the caller runs, if it is a folder a file view may hold, is shared with Linux
  # first, at the same path, where the person allows it: the root of the git work tree it is in, or
  # itself. The answer's `directory` is where the command is to start, which Start names: the
  # caller's, resolved, when it is shared, or beginning with ~ where it is in Linux's own home
  # directory, and otherwise empty, for that home directory. See services/vms.md#shared-folders.
  run @0 (directory :Text)
      -> (status :Int64, session :UInt32 $Rpc.handle(channel), directory :Text);

  # Each guest running, and what it holds. With `processes`, what runs in each too, which wakes a
  # guest that is not paused: services/vms.md#what-runs-in-a-guest.
  guests @1 (processes :Bool) -> (guests :List(GuestInfo));

  # Power's (`vms:power`), as the computer is about to sleep: each guest pauses, and the answer
  # comes once each has. With `sleeping` false, as it has woken, each that ran goes on. See
  # services/vms.md#host-sleep.
  sleeping @2 (sleeping :Bool) -> ();

  # Power's (`vms:power`), as the computer is about to stop or restart: each guest is saved and
  # its worker ends, and the answer comes once each has, or after a minute. Until it is told
  # `stopping` false, as when the stop is refused, no guest starts and no session is given. See
  # services/vms.md#as-the-computer-stops.
  stopping @3 (stopping :Bool) -> ();

  # The Open service's (`vms:open`): opens an application of Linux's, by the id its entry is kept
  # with (services/vms/bridge.md#applications), for the program whose session is `asker`, starting
  # the guest if it is not running. `url` and `files`, absolute paths, are what it is to open, if
  # anything: the folder of each file is shared with Linux first, as a command's is, where the
  # person allows it. Its first window may take the focus, if `asker` is a program a person is
  # using. Answered once it runs.
  #
  # `status` is as for `run`, kNotFound too when Linux has no such application, kCanceled when a
  # file's folder is not to be shared, and kAccessDenied for another caller.
  open @4 (application :Text, url :Text, files :List(Text), asker :UInt64) -> (status :Int64);
}

# A guest, and its memory: see services/vms.md#memory.
struct GuestInfo {
  # Its worker's process identity, as the process list names it.
  process @0 :UInt64;

  # Whether its processors are stopped, as they are once it has run no command for a while.
  paused @1 :Bool;

  processors @2 :UInt32;

  # Its memory, what it started with and what it has plugged in since, and how much of it the
  # balloon has taken back, in bytes.
  bytes @3 :UInt64;
  ballooned @4 :UInt64;

  # What Linux last said of its memory, in bytes: zero until it has.
  total @5 :UInt64;
  free @6 :UInt64;
  available @7 :UInt64;
  caches @8 :UInt64;

  # Only when asked for: Linux's processes but its kernel's threads, as its agent last listed them,
  # and while the guest is paused, those it had as it paused.
  processes @9 :List(GuestProcess);

  # The most memory it may grow to, in bytes.
  most @10 :UInt64;
}

# A process in a guest, by Linux's own figures.
struct GuestProcess {
  id @0 :UInt32;
  parent @1 :UInt32;
  name @2 :Text;

  # Its processor time, user and system, counted in Linux's 10 ms ticks.
  processorMicroseconds @3 :UInt64;

  # The bytes of memory it has resident.
  resident @4 :UInt64;
}

# What a worker asks VmManager, on the channel it was started with.
interface VmHost {
  # The guest, which `payer` pays for, and what to start in it: the kernel's and the system image's
  # pages and sizes, how many processors and bytes of memory to give it and the most it may grow to
  # (services/vms.md#memory), the name of the user commands run as, the computer's
  # (services/storage.md#the-user-name), the folders shared with Linux, which the worker's view
  # holds, whether Linux may reach the local network and the internet, which the worker was given,
  # and where the user's home directory in Linux is on the host, empty where it is not. `component` names the kernel's, the system image's and the worker's files as they are
  # now: another value means one was installed again (services/vms.md#saved-guests). Asked
  # once. `status` is guestCreate's answer or why the files could not be read, and the handles are
  # there only if it is kSuccess.
  start @0 (payer :UInt32 $Rpc.handle(process))
      -> (status     :Int64,
          guest      :UInt32 $Rpc.handle(any),
          memory     :UInt32 $Rpc.handle(vmar),
          kernel     :UInt32 $Rpc.handle(pageset),
          kernelSize :UInt64,
          image      :UInt32 $Rpc.handle(pageset),
          imageSize  :UInt64,
          processors :UInt32,
          bytes      :UInt64,
          most       :UInt64,
          user       :Text,
          folders    :List(SharedFolder),
          local      :Bool,
          internet   :Bool,
          component  :UInt64,
          home       :Text);

  # The next session, answered when someone runs a command, the service reads Linux's files, a
  # program connects to Docker or the service takes a connection for a saved guest's server. `kind`
  # says which, and so which of the agent's ports it is for. For a server's connection, `port` is
  # the port it was made to, over IPv6 if `ipv6`.
  next @1 () -> (session :UInt32 $Rpc.handle(channel), kind :SessionKind, port :UInt32,
                 ipv6 :Bool);

  # Asks to end the guest, which has had no session for a while or is saved as the computer stops,
  # having taken `received` sessions from `next`. `granted` is false when more were given, unless
  # the computer stops; once it is true, no more are. `ports` are those Linux's servers listen on,
  # where the service listens once the worker has ended, if the guest was saved
  # (services/vms.md#servers-in-linux).
  stop @2 (received :UInt64, ports :List(UInt32)) -> (granted :Bool);

  # How long the guest goes unused before it is paused and before it is saved, in milliseconds, 0
  # for never: `system.linux` (services/vms.md#idle-guests); whether the color scheme is a dark
  # one, which Linux's windows follow; and the name of the time zone, which Linux has too.
  # Answered at once if `known` is not the `generation` they have, and otherwise when they next
  # change.
  rules @3 (known :UInt64)
      -> (generation :UInt64, pause :UInt64, save :UInt64, dark :Bool, zone :Text);

  # Lets a window of Linux's take the focus as it opens, or come forward, where a person is using a
  # program that runs a command in Linux (services/vms/bridge.md#focus), and says whether it may.
  forward @4 () -> (allowed :Bool);
}

# What a session's far end is, which the worker connects to the agent's port for it.
enum SessionKind {
  # A caller of VmManager.run, which speaks the agent's protocol (services/vms/agent.md).
  command @0;

  # The service's volume of Linux's files (services/vms.md#linux-files-on-the-host).
  files @1;

  # A program connected to Docker's socket, through the service, whose bytes are the engine's
  # (services/vms.md#docker). An empty message ends a direction, as a stream socket's
  # shutdown does (services/local-sockets.md#connections), both ways.
  docker @2;

  # A connection to a server in Linux, which the service took while the guest was saved, whose bytes
  # are the connection's. An empty message ends a direction, as for Docker.
  server @3;
}

# A folder of the host's that Linux sees at the same path: services/vms.md#shared-folders.
struct SharedFolder {
  path @0 :Text;

  # Whether Linux may change what is in it.
  write @1 :Bool;
}

# What VmManager asks a worker, on the second channel it was started with.
interface VmGuest {
  # What the guest is doing and holds, but for `process`, which the service fills in; and with
  # `processes`, what runs in it.
  status @0 (processes :Bool) -> (guest :GuestInfo);

  # Shares `folders` with Linux in place of those shared before. The worker's view holds them.
  share @1 (folders :List(SharedFolder)) -> ();

  # Pauses the guest as the computer is about to sleep, answering once it has; with `sleeping`
  # false, resumes it if it ran before.
  sleep @2 (sleeping :Bool) -> ();

  # Saves the guest and ends, as the computer is about to stop. Answered at once.
  save @3 () -> ();
}
