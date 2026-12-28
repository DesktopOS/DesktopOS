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
  #
  # `guest` is empty for the guest every command shares, whose answer is `environment` as it was
  # given. Otherwise it names an isolated guest (services/vms.md#isolated-guests), which is made if
  # it is not there, with `environment`, or with Debian 13 if that is empty, and reaches `hosts`
  # (<network/hosts.h>) of the internet besides what it did, where the person allows it. The
  # answer's `environment` is the one it was made with, which Start names. With `prepare` set, there
  # is no session, as that environment must first be installed: the caller has `prepare` do so, and
  # once Linux exits with 0 there, asks again with `prepared` set. `status` is then also kInvalid
  # for a name no guest, environment or host may have, kExists when the guest was made with another
  # environment, kBusy when a command keeps it from being given a host it was not started with, and
  # kAccessDenied when its files could not be made.
  #
  # A `guest` beginning with / is the program of a Linux tool (services/vms.md#linux-tools), an
  # installed bundle, whose guest is made so too with the image its manifest names, and reaches what
  # the person approved of the manifest, which is asked first where they have not answered all of it
  # (Policy.review). `environment` and `hosts` are then empty, and the answer's `command` is the
  # tool's, which the caller's arguments follow. `status` is also kInvalid for another path,
  # kCanceled when the person chose not to open it, and kExists when the manifest named another
  # image as the guest was made.
  #
  # With `desktop`, the caller runs the commands of the host's that programs in Linux ask for with
  # `desktop` on the command's behalf, which come on `commands`, a channel that speaks HostCommands,
  # until the caller closes it. Start names them by `allowed`, which is not 0. The caller does so
  # for a Linux tool too, whatever `desktop` says, where the manifest asks for it and the person
  # allowed it, under the sandbox profile the answer's `profile` names. See
  # services/vms.md#desktop-commands-in-linux.
  run @0 (directory :Text, guest :Text, environment :Text, hosts :List(Text), prepared :Bool,
          desktop :Bool)
      -> (status :Int64, session :UInt32 $Rpc.handle(channel), directory :Text,
          environment :Text, prepare :Bool, command :List(Text),
          commands :UInt32 $Rpc.handle(channel) $Rpc.speaks("HostCommands"), allowed :UInt32,
          profile :Text);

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
  # using and not `behind`, as Open.application's. Where the program belongs to a remote session,
  # which `remote` says, a folder the person has not allowed is not shared
  # (library/loader.md#remote-sessions). Answered once it runs.
  #
  # `status` is as for `run`, kNotFound too when Linux has no such application, kCanceled when a
  # file's folder is not to be shared, and kAccessDenied for another caller.
  open @4 (application :Text, url :Text, files :List(Text), asker :UInt64, behind :Bool,
           remote :Bool) -> (status :Int64);

  # A session with a guest that has the internet and nothing of the host's, on whose disk
  # `environment` is to be installed, which Start asks for with kStartPrepare. Isolated guests' disks
  # are copies of that disk. `status` is as for `run`.
  prepare @5 (environment :Text) -> (status :Int64, session :UInt32 $Rpc.handle(channel));

  # The Open service's (`vms:open`): brings back a window of Linux's that is asleep
  # (services/restore.md), whose restore id is `window`, starting its guest if it is not running.
  # `guest` is as for `run`. Where the guest did not resume with the window open, `application`, the
  # id its entry is kept with, is opened afresh, and its first window takes that one's place; it is
  # empty for a window without an entry. Answered once the window is on its way. `status` is as for
  # `open`.
  restore @8 (guest :Text, window :Text, application :Text) -> (status :Int64);

  # For `linux --serve`, which the Open service starts as this service asks (Open.linux): it runs the
  # commands of the host's that the applications of `guest`, as Open.linux names it, ask for with
  # `desktop`, which come on `commands` as `run`'s do, until this service closes it. `profile` is the
  # sandbox profile they run under. kNotFound for a guest whose applications wait for none. See
  # services/vms.md#desktop-commands-of-applications.
  serve @9 (guest :Text)
      -> (status :Int64, commands :UInt32 $Rpc.handle(channel) $Rpc.speaks("HostCommands"),
          profile :Text);

  # Each isolated guest and Linux tool's guest there is, running or not, in order of name.
  isolated @6 () -> (guests :List(IsolatedGuest));

  # Deletes an isolated guest: its disk, what is saved of it, and the person's answers about it. Or
  # a Linux tool's, by its program, whose answers are kept for the bundle. `status` is kNotFound if
  # there is none of that name and kBusy while a command runs in it.
  remove @7 (guest :Text) -> (status :Int64);
}

# The commands of the host's that programs in a guest ask for with `desktop`, for the program that
# allowed them. See services/vms.md#desktop-commands-in-linux.
interface HostCommands {
  # The next, answered when there is one. On `session`, a stream of bytes, the program in Linux sends
  # Start, then the command's input, and is sent its output and how it exited, as the agent is by a
  # caller of `run` (services/vms/agent.md). The rest is what the guest has now, which bounds what
  # the command may do: its name, the folders shared with it, and whether it reaches the local
  # network and the internet, or only `hosts` of the internet.
  next @0 () -> (session :UInt32 $Rpc.handle(channel), guest :Text, folders :List(SharedFolder),
                 local :Bool, internet :Bool, hosts :List(Text));
}

# Virtual machines for programs that are monitors themselves, such as QEMU, which have no right to
# create one: the service `vms.guests`. See services/vms.md#other-monitors.
interface Guests {
  # A guest that `payer` pays for, the caller or a process of its, and the guest's memory, as
  # guestCreate gives them with these `options` (<base/system/guest.h>). `status` is its answer, and
  # the handles are there only if it succeeded.
  create @0 (payer :UInt32 $Rpc.handle(process), options :UInt32)
      -> (status :Int64, guest :UInt32 $Rpc.handle(any), memory :UInt32 $Rpc.handle(vmar));
}

# A guest of its own, as `linux --isolated` made it, or a Linux tool's, whose name is its program's
# path.
struct IsolatedGuest {
  name @0 :Text;
  environment @1 :Text;

  # Whether it has a worker, though it may be paused.
  running @2 :Bool;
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

  # What it is called: Linux for the guest every command shares, an isolated guest's name, a
  # Linux tool's bundle's, or the environment one is installing.
  name @11 :Text;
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
  # or only `hosts` of the internet, and where the user's home directory in Linux is on the host,
  # empty where it is not. `component` names the kernel's and the system image's files as they are
  # now, and what the worker's holds: another value means that Linux was installed again or the worker
  # is another (services/vms.md#saved-guests). `state` is the folder the guest's disk and saved state
  # are in, which the worker may write. `isolated` is whether it is not the guest every command
  # shares, so that its applications are kept off the launcher. Asked once. `status` is guestCreate's
  # answer or why the files could not be read, and the handles are there only if it is kSuccess.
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
          home       :Text,
          hosts      :List(Text),
          state      :Text,
          isolated   :Bool);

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
  # one, and the window and terminal text's fonts, which Linux's programs follow; the name of the
  # time zone, which Linux has too; and whether windows come back after the computer restarts
  # (services/restore.md). Answered at once if `known` is not the `generation` they have, and
  # otherwise when they next change.
  rules @3 (known :UInt64)
      -> (generation :UInt64, pause :UInt64, save :UInt64, dark :Bool, zone :Text,
          fonts :AppearanceFonts, restore :Bool);

  # Lets a window of Linux's take the focus as it opens, or come forward, where a person is using a
  # program that runs a command in Linux (services/vms/bridge.md#focus), and says whether it may.
  forward @4 () -> (allowed :Bool);

  # Linux was saved as it first starts in the guest's `state`, from where the service takes it for
  # every guest to resume (services/vms.md#saved-guests), or with `saved` false, what is there could
  # not be resumed and is removed. Ignored once the worker has been given a session, after which
  # what runs in Linux might have a say in it.
  image @5 (saved :Bool) -> ();

  # Whether a window of Linux's is open, said as that changes. While one is, the person is asked
  # whether Linux may use the computer's game controllers, where there is one and they have not
  # answered (services/vms.md#game-controllers).
  showing @6 (open :Bool) -> ();

  # A program in Linux asks for a command of the host's. On `session`, a stream of bytes from the
  # agent, it first sends Desktop, which the service answers with DesktopAnswer; the rest is the
  # program's that runs the command (HostCommands). See services/vms/agent.md#connections.
  desktop @7 (session :UInt32 $Rpc.handle(channel)) -> ();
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

# The fonts `system.appearance` gives window text and terminal text, each a family and a size in
# logical units: services/vms/bridge.md#appearance.
struct AppearanceFonts {
  ui @0 :Text;
  uiSize @1 :UInt32;
  monospace @2 :Text;
  monospaceSize @3 :UInt32;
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

  # Ends the guest, saving it if `keep` says so and otherwise only writing back what Linux has not
  # written to its disk. With `stopping`, as the computer is about to stop, it does whatever runs in
  # it; otherwise `ending` is false, and the guest goes on, if a command or anything else keeps it in
  # use. Answered at once.
  save @3 (stopping :Bool, keep :Bool) -> (ending :Bool);

  # Gives Linux a game controller, which speaks HidDevice (drivers/hid.capnp), until it is
  # unplugged. See services/vms.md#game-controllers.
  controller @4 (device :UInt32 $Rpc.handle(channel)) -> ();

  # Whether Linux has the window open whose restore id is `window`, as it does once a guest saved
  # with it open has resumed. Answered once the window bridge has said which it has, or has had time
  # to. If not, the next window of the launch entry `application` takes its place.
  returns @5 (window :Text, application :Text) -> (open :Bool);
}
