# The agent's protocol

The agent is the first process of the [Linux guest](../vms.md#the-guest). It and the host speak
this protocol over vsock stream connections. [agent.h](agent.h) is the host's side, used by the
worker and `linux`; the agent, in Go, is in DesktopOS-Ports (`linux/agent`).

## Connections

The guest's address is 3 and the host's 2.

- **Control.** Once Linux has started, the agent connects to the host's port 1024 and sends Hello.
  The worker answers with Random when the guest was [resumed](../vms.md#saved-guests), Time, Zone,
  Prepare, Network when Linux may reach any of it, and User, and from then on connects sessions. As
  a guest first boots, it sends Save instead, and the rest once the agent has answered Saving and
  the guest is saved. It sends Time again when the guest resumes from a pause, Zone when the
  [time zone](../vms.md#the-time-zone) changes, Save when it would
  save the guest, Reclaim when it wants memory back, which the
  agent answers with Reclaimed, and Processes when it is asked what runs in the guest, which the
  agent answers with ProcessList. The agent sends Resolve and ResolveAddress for the names Linux
  looks up, which the worker answers with Resolved and ResolvedAddress, in any order, Listening
  when the ports Linux's servers listen on change, Containers when whether a container runs does,
  and Pressure when Linux's processes wait for memory. The worker sends Changes with changes on
  the host for the agent to make in Linux, which the agent answers with Replayed once it has. The
  agent sends Home once the user is made, Application and Applications for the
  [applications](#applications) Linux has, as it connects and when they change, and OpenLink for
  what a program has the host open, which the worker answers with LinkOpened. When the connection
  ends, as it does when the guest is resumed, the agent connects again and sends
  Hello.
- **Commands.** For each session, the worker connects to the guest's port 1024 and from then on
  moves bytes between the session's channel and the connection unchanged, so a caller of
  `VmManager.run` speaks to the agent directly. The caller sends Start first; the agent answers
  with Output and, once the command has ended, Exit, and closes the connection. If the connection
  ends first, the agent sends the command's process group `SIGHUP`, unless the command [keeps its
  terminal](#commands-that-keep-their-terminals).
- **Relays.** Once told Network, for each connection a program in Linux makes elsewhere, and each
  exchange of UDP datagrams between two endpoints, the agent connects to the host's port 1025 and
  sends Connect. The worker makes it with a socket of its own and answers Connected, until when the
  agent holds the program's TCP connection ([the network](../vms.md#the-network)). A TCP
  connection then carries the bytes each way unchanged, and ends as a stream does: the host's end
  of the stream is a shutdown for sending, and the agent's a shutdown or close. A UDP exchange
  carries Datagram messages each way and ends when the agent closes it. A connection the host could
  not make is shut by the worker after Connected.
- **Servers.** For each connection the host takes at a port Listening named, the worker connects to
  the guest's port 1025 and sends Forward. The agent connects to the server and carries the bytes as
  a relayed TCP connection does, or closes the connection if it cannot.
- **Files.** For each files session VmManager takes, the worker connects to the guest's
  port 1026 and from then on moves bytes as it does a command's. The service sends the requests of
  [files](#files), and the agent answers each with Answer.
- **Docker.** For each Docker session VmManager takes, the worker connects to the
  guest's port 1027. The agent starts Docker's engine if it is not running and relays the connection
  to the engine's socket, `/run/docker.sock`, or closes it if it cannot. It stops the engine 30 s
  after the last connection ends with no container running. Bytes pass each way
  unchanged, and each end's shutdown for sending is passed on as the other's; on the session, an
  empty channel message is the end of sending ([Docker](../vms.md#docker)).
- **Game controllers.** For each [game controller](../vms.md#game-controllers) Linux is given, the
  worker connects to the guest's port 1028 and sends Controller. The agent makes a device of it,
  which is there until the connection ends ([below](#controllers)).
- **The host's commands.** For each command a program in Linux runs with
  [`desktop`](../vms.md#desktop-commands-in-linux), the agent connects to the host's port 1026 and sends
  Desktop, which VmManager answers with DesktopAnswer. Where that is 0, the connection is then a
  command's the other way around: `desktop` sends Start, Input, InputEnd and Resize, and the `linux`
  that runs the command answers with Output and Exit. No arguments in Start ask for the guide
  `desktop --help` prints. The host reads only a terminal's variables, `TERM` and `COLORTERM`, of
  Start's, and ignores its image, Terminal and `allowed`. Either end closing the connection ends the command.
  The host closes it after Exit: what it sent first still reaches `desktop`, and input the command did
  not read is dropped.

## Messages

Each message is an 8-byte header, its type and the length of its payload as two 32-bit numbers,
then the payload. A payload is at most 65528 bytes, so that a whole message fits in one channel
message (64 KB). Numbers are little-endian. A text is a 32-bit length and that many bytes of UTF-8;
a list of texts is a 32-bit count and the texts.

| Type | Name | From | Payload |
|---|---|---|---|
| 1 | Hello | agent | `u32` version, 19, `u32` the ID in Linux of the thread that makes Changes |
| 2 | Time | worker | `i64` the time, in nanoseconds since 1970 UTC |
| 3 | Start | caller | `u32` flags, `u16` rows, `u16` columns, texts arguments, texts environment, text directory, text image, text the Terminal's ID, `u32` allowed |
| 4 | Input | caller | the bytes |
| 5 | InputEnd | caller | none |
| 6 | Resize | caller | `u16` rows, `u16` columns |
| 7 | Output | agent | `u32` stream (1 output, 2 errors), the bytes |
| 8 | Exit | agent | `u32` kind (0 an exit code, 1 a signal), `u32` the code or signal |
| 9 | Reclaim | worker | `u64` the most bytes to reclaim, 0 for as many as can be |
| 10 | Reclaimed | agent | `u64` the bytes free memory grew by |
| 11 | Processes | worker | nothing |
| 12 | ProcessList | agent | `u32` count, then for each process `u32` ID, `u32` parent's ID, `u64` processor time in nanoseconds, `u64` resident bytes, text name |
| 13 | User | worker | text the user's name |
| 14 | Network | worker | `u32` flags: 1 the local network, 2 the internet |
| 15 | Resolve | agent | `u32` ID, text name |
| 16 | Resolved | worker | `u32` ID, `u32` status, text canonical name, `u32` count, then for each address `u32` family (4 or 6) and 16 bytes |
| 17 | ResolveAddress | agent | `u32` ID, `u32` family (4 or 6), 16 bytes |
| 18 | ResolvedAddress | worker | `u32` ID, `u32` status, text name |
| 19 | Connect | agent | `u32` protocol (6 TCP, 17 UDP), `u32` family (4 or 6), 16 bytes address, `u32` port |
| 20 | Connected | worker | `u32` 0, or the `errno` value it failed with |
| 21 | Datagram | either | the datagram |
| 22 | Listening | agent | `u32` count, then each port as a `u32` |
| 23 | Forward | worker | `u32` family (4 or 6), `u32` port |
| 24 | Changes | worker | `u32` batch, `u32` count, then for each `u32` kind (1 added, 2 removed, 3 changed), `u32` type, `u64` length, `i64` modification time in seconds since 1970, text path |
| 25 | Replayed | agent | `u32` batch |
| 26 | List | service | `u32` ID, text path |
| 27 | Open | service | `u32` ID, `u32` flags (1 to write), text path |
| 28 | Read | service | `u32` ID, `u32` handle, `u64` offset, `u32` length |
| 29 | Write | service | `u32` ID, `u32` handle, `u64` offset, the bytes |
| 30 | Close | service | `u32` ID, `u32` handle |
| 31 | Sync | service | `u32` ID, `u32` handle |
| 32 | Make | service | `u32` ID, `u32` type, `u32` mode, text path, text a link's target |
| 33 | Remove | service | `u32` ID, `u32` flags (1 a directory, 2 keep a handle), text path |
| 34 | Rename | service | `u32` ID, `u32` flags (1 replace), text from, text to |
| 35 | Change | service | `u32` ID, `u32` what (1 length, 2 time, 4 mode), `u64` length, `i64` modification time in seconds since 1970, `u32` mode, `u32` handle, text path |
| 36 | Space | service | `u32` ID |
| 37 | ReadLink | service | `u32` ID, text path |
| 38 | Watch | service | `u32` ID, text path |
| 39 | Unwatch | service | `u32` ID, text path |
| 40 | Answer | agent | `u32` ID, `u32` the `errno` value it failed with or 0, `u32` flags (1 more answers follow), the answer |
| 41 | Containers | agent | `u32` 1 when a container runs, 0 when none does |
| 42 | Pressure | agent | nothing |
| 43 | Prepare | worker | nothing |
| 44 | Save | worker | `u32` flags: 1 [commands keep their terminals](#commands-that-keep-their-terminals) |
| 45 | Saving | agent | nothing |
| 46 | Random | worker | the bytes |
| 47 | Application | agent | text ID, text name, texts keywords, texts windows, texts types, texts schemes, `u32` count, then for each picture `u32` side and `side` × `side` × 4 bytes of pixels |
| 48 | Applications | agent | nothing |
| 49 | Home | agent | text the user's home directory |
| 50 | OpenLink | agent | `u32` ID, text an address or an absolute path |
| 51 | LinkOpened | worker | `u32` ID, `u32` 1 where the host opened it or asked the person, else 0 |
| 52 | Zone | worker | text the time zone's name, text its rules, a TZif file, or nothing for UTC |
| 53 | Controller | worker | `u32` bus, as Linux numbers them, `u32` vendor, `u32` product, `u32` version, text name, text serial number, the report descriptor |
| 54 | ControllerInput | worker | an input report, after its ID where the descriptor declares IDs |
| 55 | ControllerUse | agent | `u32` 1 while input reports are wanted, else 0 |
| 56 | GetReport | agent | `u32` ID, `u32` the feature report's ID |
| 57 | SetReport | agent | `u32` ID, or 0 for no answer, `u32` kind (1 output, 2 feature), `u32` the report's ID, its body |
| 58 | Report | worker | `u32` ID, `u32` the `errno` value it failed with or 0, the body of the report GetReport asked for |
| 59 | Desktop | agent | `u32` allowed, 0 for none, or 0xffffffff for an application's programs |
| 60 | DesktopAnswer | host | `u32` 0 the command may be sent, 1 nothing allows one, 2 too many run |

- **Prepare** has the agent mount the disk and the shared folders, those not mounted, and let
  commands start. A command waits until then.
- **Save** has the agent ready Linux to be saved: what Linux has not written is written to the
  disk, and Linux's caches are dropped and its free memory compacted. Saving says it has.
- **Random** gives the bytes to Linux's random number generator as entropy and reseeds it.
- **User.** The agent makes the user from the first it is sent: user and group ID 1000, a home
  directory `/home/<name>` and the shell `/bin/sh`, added to copies of `/etc/passwd` and
  `/etc/group` mounted over them. A name the image has already, or one with `:`, `/` or a line
  break, is `user` instead. An environment is given the same user as a command first runs in it. A
  command waits until the user is made.
- **Start.** The command runs as the user, in the [environment](../vms.md#environments) `image`
  names: Debian 13 when it is empty, the image's own userland when it is `system`. Flag 1 asks for a
  terminal of `rows` by `columns`: the command's input, output and errors are its, and its output is
  stream 1. Otherwise they are pipes, and rows and columns are ignored. No arguments starts a login
  shell, `SHELL` named with a leading `-`; otherwise the first is a path, or a name looked up in
  `PATH`, both in the environment. The environment variables are added to the agent's. A directory
  that begins with `~` is in the user's home, and one that is not there, or is not absolute, is the
  user's home. Flag 4 starts an [application](#applications) instead. `allowed` is what
  `VmManager.run` named the caller by where it runs [the host's
  commands](../vms.md#desktop-commands-in-linux), or 0. The agent gives the command a number of its own
  in `DESKTOP_COMMAND`, which stays as it is when a command that [kept its
  terminal](#commands-that-keep-their-terminals) is started again by another caller, and sends that
  caller's `allowed` in Desktop. An [application's](#applications) programs have a `DESKTOP_COMMAND`
  for which it sends 0xffffffff.
- **An environment that is not installed** is installed without asking with flag 2, and after asking
  on the terminal with flag 1, in Output on stream 2 and the Input that answers. Without either, the
  agent says it is not installed. Input sent while it installs is kept for the command, but for
  Control-C on a terminal, which stops the install, and Resize changes the size the command starts
  with. With flag 2 or 8 and no arguments, the agent exits with 0 once the environment is
  installed. Flag 8 is for that alone, and asks as a command does.
- **A command that does not run** for want of its environment gets a line on stream 2 saying why
  and Exit 1, or Exit 130, with nothing said, when Control-C or the connection's end stopped the
  install.
- **A command that cannot start** gets a line on stream 2 saying why and Exit 127, as a shell's
  does.
- **InputEnd** closes the command's input, when it is a pipe, and does nothing on a terminal, where
  the end of input is the terminal's end-of-file character, sent as Input.
- **Output** is all sent that a command wrote before its process ended, however long that takes the
  caller. It is waited for up to 200 ms more, for what processes it left behind write, and Exit
  follows.
- **Reclaim** first has Linux write back what it has not written to the disk (`sync`). It then asks
  Linux, through the root control group's `memory.reclaim`, for 32 MB at a time of the memory it
  can drop, such as its caches (`swappiness=0`), until a step cannot be had in full, the bytes asked
  for are reached, or the step made other processes wait more than 10 ms for memory or freed less
  than 4 MB. Linux counts its record of the pages of files it maps directly as reclaimed, without
  freeing it, so a step can succeed and free nothing. Then it asks for programs' memory
  (`swappiness=max`), which Linux [compresses](../vms.md#compressing-linuxs-memory) into zram, until
  the same, but stopping at the eighth step in a row to free less than 4 MB: a step of pages that do
  not compress frees nothing, and moves them out of the way of the next. It then compacts free
  memory into the blocks the [balloon](../vms.md#memory) reports, and answers with how much free
  memory grew. Reclaims are answered in the order asked, while Time is still taken.
- **Pressure** is sent when Linux's processes have waited 10 ms for memory within half a second,
  at most once in that time, by a pressure trigger on `/proc/pressure/memory`, but not while Reclaim
  runs. The worker answers by asking Linux to [grow](../vms.md#memory).
- **ProcessList** has every process in `/proc` but the kernel's threads (kthreadd and its children),
  in the order Linux lists them, as many as fit in one message. The processor time is user and system
  time, counted in Linux's 10 ms ticks.
- **Addresses** are 16 bytes, of which an IPv4 address takes the first 4.
- **Network** has the agent steer Linux's connections to itself
  ([the network](../vms.md#the-network)). Without it, the agent relays nothing.
- **Resolve** asks for both families of address, and **Resolved** gives them in the order the host
  would try them, with the name they belong to after any aliases. A status is 0 found, 1 no such
  name, 2 refused, as when Linux may not reach the internet, and 3 failed. A name with addresses of
  one family only is found, with no addresses of the other. **ResolvedAddress** gives the name an
  address's reverse record gives.
- **Listening** names every port of a TCP socket listening in Linux on loopback or on every address,
  but for the agent's own, each once. The agent looks every second while a command, a Docker
  connection or a container runs, and for 5 seconds after the last ends, and sends the list when it
  differs from the last it sent. The worker stops listening at the ports it no longer names
  ([servers in Linux](../vms.md#servers-in-linux)).
- **Containers** is sent whenever Docker's control group, `/sys/fs/cgroup/docker`, comes to hold a
  process or no longer does. The worker counts a running container as a command for
  [idle guests](../vms.md#idle-guests), until the agent says none runs or the control
  connection ends.
- **Forward** names the family of the address the host's connection came to and its port. The agent
  connects to that port at `127.0.0.1` or `::1`, that family's first.
- **Changes** are made by one thread, which the agent starts before Hello and never lets go of, so
  its ID stays the thread's ([changes on the host](#changes-on-the-host)).

The agent closes a command connection whose first message is not a well-formed Start, and the
worker closes the control connection when the agent sends what it cannot read; each logs it. The
worker also resets a relay whose first message is not a well-formed Connect, and one of datagrams
that carries a message too long to be one. Each closes a game controller's connection on a message
it cannot read. A version the worker does not speak is logged as an
error.

## Commands that keep their terminals

A command on a terminal whose Start names the Terminal it runs in keeps its terminal where its
connection ends as the guest is saved: when the last Save, with flag 1, came since the command was
connected, or comes within two seconds. Nothing reads the terminal meanwhile. The next Start that names
the same Terminal, image and arguments is that command again: the agent first sends the private modes
(DECSET) the program had set, the alternate screen among them, and what was read and not sent, then has
the terminal be another size and its own again, at which a program draws its screen again. Where the
command ended meanwhile, what it last wrote and its Exit follow.

## Applications

Application describes a graphical application of an environment's
([applications](bridge.md#applications)), and Applications says that those sent since it was last
sent, or since the connection began, are all there are.

- **ID**: the environment's name as a person writes it, `/`, and the name of the desktop entry's
  file without `.desktop`, as `debian:13/org.gnome.Maps`.
- **Windows**: the names its windows may give themselves, the likeliest first.
- **Types** and **schemes**: the MIME types of the files it opens and the schemes of the addresses,
  as its entry has them.
- **Pictures**: its icon, each a different size and at most 64 pixels a side, as premultiplied BGRA.

Start with flag 4 starts one: its first argument is the ID and the rest the files and addresses to
open, and the rest of Start is ignored. A file's path may begin with `~` for the user's home. The
agent sends Exit 0 once the application runs, which it does until it ends of itself, or a line on
stream 2 saying why it cannot and Exit 127.

## Controllers

The agent makes each controller with `/dev/uhid`, as a HID device with the bus, numbers, name and
report descriptor Controller gives, so the driver Linux has for it, or for any HID device, makes the
devices programs open. The descriptor is of the controller's game controller collections alone.

- **ControllerUse** says whether input reports are wanted, and the worker sends none until then.
  They are while Linux has the device open and either a program holds a controller's
  `/dev/input/event*`, `/dev/input/js*` or `/dev/hidraw*`, or it was opened within the last 10
  seconds. Some drivers have a device open for good, and read its reports as they start.
- **GetReport** and **SetReport** are what Linux's drivers and programs ask of the device and send
  it, and **Report** the answer, with the same ID. SetReport with ID 0 has none. The worker does
  them one after another.
- **What udev does.** The agent is told by Linux of each `input` and `hidraw` device that comes and
  goes, whether it or a program made it. It opens the device to every user, writes what it is to
  `/run/udev/data` as udev does, and then tells libudev's listeners, so programs that use libudev
  find controllers and learn of those plugged in later. Every environment has `/run/udev` and
  `/dev/input`, and `/dev/uinput` is open to every user: Steam makes controllers of its own with it.
- **When the control connection ends**, the agent removes the devices and waits until they have
  gone before it connects again. A resumed guest is given its controllers again, and Linux's
  PlayStation driver refuses one with the address of another it has.

## Changes on the host

Each change in Changes is to a name in a shared folder, at `path` on the host, and the agent makes
it at the same path under `/run/desktop/host`. `type` is the file's type as the mode's `S_IFMT`
bits give it, and `length` the length the host has for it.

- **Added**: a directory is made with `mkdir`, a link with `symlink`, and a regular file is created
  with `O_CREAT | O_EXCL`, truncated to `length` and closed. Any other type is made with `mknod`.
- **Removed**: a directory with `rmdir`, anything else with `unlink`.
- **Changed**: a regular file is opened to write, truncated to `length` and closed.

The worker answers what the thread asks of FUSE for a path it sent as done, changing nothing on the
host: a lookup finds what Linux was told is there, for a removal, and nothing, for an addition. A
change the thread cannot make, as where Linux already has the name, is passed over. Replayed follows
once every change in the batch has been made or passed over, and the worker sends the next batch
only then.

## Files

The files port serves the user's home directory to VmManager
([Linux files on the host](../vms.md#linux-files-on-the-host)), and waits for the user to be
made first. Each request starts with an ID, which its Answer names; requests are worked on a few at
a time, and answered as each ends. A path is relative to the home directory, which is the empty
path, and is found through no link and not out of it. A handle names a file Open or Make opened,
or Remove or Rename kept, until Close or the connection's end. The agent works as the user: on
threads with the user's file-system user and group IDs and the user's group.

An entry, in an answer, is `u64` inode, `u32` mode, as `st_mode`, `u64` length and `i64`
modification time in seconds since 1970. An inode on another file system than the home directory's
is its own mixed with its device's number, and has the top bit set.

- **List** is answered with `u32` count and that many entries, each followed by its text name,
  in as many answers as they take, all but the last with flag 1. It has every name but `.`, `..`,
  FIFOs, sockets and devices.
- **Open** opens a regular file to read, and with flag 1 to write as well, and is answered with
  `u32` handle and the file's entry.
- **Read** is answered with the bytes, at most 65516 of them: fewer at the file's end.
- **Write** writes all the bytes, and is answered with nothing.
- **Make** makes a regular file, a directory or a link, as `type`'s `S_IFMT` bits say, with mode
  `mode`, whatever the umask, and is answered with its entry and a `u32` handle, to write a
  regular file with, or 0.
- **Remove** removes a name: with flag 1 a directory's, which must be empty. With flag 2 the file is
  opened first, to write if the user may and otherwise to read, and the answer is its `u32` handle.
- **Rename** fails where `to` exists, unless flag 1 replaces it. A regular file replaced is opened
  first as Remove's flag 2 opens one, and the answer is its `u32` handle, or 0 for none.
- **Change** makes its changes through the handle, unless it is 0, or else at the path, which is not
  the home directory's own, and is answered with the entry. The time is set to the second, and
  the time of a link is the link's own.
- **Space** is answered with `u64` block size, `u64` blocks and `u64` blocks free to the user, of
  the home directory's file system.
- **ReadLink** is answered with the link's target as text.
- **Watch** is answered when a name in the directory is added, removed, renamed, written or has its
  attributes changed, or at once when one was since the last Watch of the directory was answered:
  the directory stays watched with inotify from the first Watch until Unwatch. **Unwatch** ends the
  watch, answers a Watch waiting on it with `ECANCELED`, and is answered with nothing.

A request that cannot be read is answered with `EINVAL`, and one of a type the agent does not know
with `ENOSYS`.
