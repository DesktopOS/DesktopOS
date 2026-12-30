# Virtual machines

`VmManager` ([vmmanager.cpp](vms/vmmanager.cpp)) runs Linux in virtual machines, *guests*, for the
`linux` command. It serves `VmManager` ([vms.capnp](vms/vms.capnp)) as `vms`, which the full-access
programs a person runs declare ([manifest.h](loader/manifest.h)). Every command shares one guest,
but those run in an [isolated guest](#isolated-guests) by its name and those of [Linux
tools](#linux-tools), and a [worker](#the-worker) program runs each guest on the kernel's
[guests](../kernel/guests.md). The service also serves the shared guest's home directory as the
volume `/Volumes/Linux` ([Linux files on the host](#linux-files-on-the-host)). The windows of
Linux's graphical programs are [the host's](vms/bridge.md).

The guest is of the computer's own architecture: on x86_64 with AMD's SVM or Intel's VMX, and on
aarch64 at EL2.
Where the kernel runs no guests, `VmManager.run` is `kNoCall`.

## Running a command

```
linux [--isolated NAME [--host HOST] ...] [--environment NAME] [--desktop PROFILE] [--install]
      [command [argument ...]]
linux [--install] --tool PROGRAM [argument ...]
linux --list
linux --remove NAME
```

[linux.cpp](vms/linux.cpp) runs a command in Linux, or a login shell without one, and exits as
the command does: with its exit code, or 128 plus the number of the signal that ended it. It runs in
an [environment](#environments): Debian 13 unless `--environment` names an image, or `system`.
`--install` installs the environment without asking, and without a command only that. `--` ends the
options. `--isolated`, `--host`, `--list` and `--remove` are for
[isolated guests](#isolated-guests), `--tool` for [Linux tools](#linux-tools), and `--desktop` for
[the host's commands](#desktop-commands-in-linux).

- **On a terminal**, when its input and output both are one, the command gets a terminal of the same
  size in Linux, with `TERM` and `COLORTERM` passed on, and a change of size follows it. The host's
  terminal is raw while the command runs, so keys such as Control-C reach Linux's terminal, which
  signals the command there. `linux` puts the terminal back as it exits, and when it is ended.
- **Otherwise** its input, output and errors are pipes: what `linux` reads is the command's input,
  and the end of it closes the command's, and the command's output and errors are `linux`'s.
- **Ending `linux`** hangs up on the command: Linux sends its process group `SIGHUP`, two seconds
  later where the command is on a [Terminal](terminal.md), in case the computer is stopping, when it is
  [kept](#as-the-computer-stops).

Commands run as a user named for the computer's ([the user name](storage.md#the-user-name)), with
user and group ID 1000. A command starts in the folder `linux` runs in, which is first [shared with
Linux](#shared-folders) if the person allows it, and otherwise in the user's home directory,
`/home/<name>`, which is on [the disk](#the-disk). Their environment variables are `PATH` and
`LANG`, then those the environment's image names, then `HOME`, `USER`, `LOGNAME` and `SHELL`, with
the user's `~/.local/bin` first on `PATH`. A command that cannot be found or started exits with 127,
after a line saying why, as a shell's does.

`linux` says, and exits with 1, when Linux is not installed, when the computer cannot run virtual
machines, when the guest could not start or stopped while the command ran, and when the environment
is not installed and could not be. VmManager's, the worker's and the agent's log
lines say why.

## Isolated guests

An isolated guest is one of its own, for an unattended coding agent or a tool that is not trusted
with what the shared guest has. `linux --isolated NAME` runs a command in the guest `NAME`, making
it if there is none, and each later command with that name runs in the same guest, with the files it
left. For example, this runs a command that sees the project it is run in and reaches two hosts:

```
cd ~/Project
linux --isolated claude --host api.anthropic.com --host platform.claude.com claude
```

With `--desktop Inspect` as well, the agent can [see the host's settings and what it is
doing](#desktop-commands-in-linux).

- **A name** is up to 32 lower-case letters, digits, dots, hyphens and underscores, and starts with
  a letter or digit.
- **Folders.** It sees only the [folders](#shared-folders) allowed it by name, which are asked about
  as the shared guest's are: the git work tree a command runs in, or the folder itself. A command
  run in the home directory itself, or in the shared guest's files, starts in the guest's own home,
  and nothing is asked. A person can also give one a file or folder in a dialog, by a drop or by
  pasting, as they can give the shared guest one. It has the [fonts](#fonts) to read.
- **The network.** With `--host`, the person is asked about each host that nothing kept answers, and
  the guest reaches those of the internet alone ([hosts](network.md#hosts)). Up to 12 may be given
  at once, beside those allowed before. A guest never given hosts is asked about the internet and
  the local network as the shared one is. The network service holds the guest's worker to its hosts,
  so they bind a guest that has taken over its worker too. A guest running when it is given another
  host is saved and resumed with it, unless something in it is in use, when `linux` says so and
  exits with 1.
- **The host's programs.** The worker has a private `/tmp`, so the guest reaches no server on the
  host's loopback ([reach](network.md#reach)). Its own servers are reached at the host's `localhost`
  while it runs, as the [shared guest's](#servers-in-linux) are. Its windows are those of an
  application with its name. Its programs may have the host open an address only where the guest
  reaches it, and a file only where the guest has the whole internet, since what opens either may
  send it on ([links.h](vms/worker/links.h)).
- **The Privacy page** lists it by its name, with its answers, which are kept for
  `/User/Apps/Linux/Isolated/NAME` ([Policy](policy.md#linux)).
- **Not shared:** it has no [Docker](#docker) at `/dev/docker`, no volume under `/Volumes` and no
  entries in the launcher. Docker's engine does not start in it.
- **Idle**, it is [paused and saved](#idle-guests) as the shared one is. While it is saved, its
  servers are not listened for.

`linux --list` lists the isolated guests, each with its environment and whether it runs. `linux
--remove NAME` deletes one, with its disk, what is saved of it and what the Privacy page keeps for
it, and fails while anything in it is in use.

An isolated guest keeps its files in `/User/State/VmManager/Isolated/NAME`: its own
[disk](#the-disk), its saved state, and `Environment`, the name of the [environment](#environments)
it was made with. It keeps that environment: naming another is an error.

The environment is installed once for all of them, in a guest that has the internet and nothing of
the host's, so that what an isolated guest may reach does not bound where its environment comes
from. `VmManager.run` answers that it must be, and `linux` has `VmManager.prepare` start that guest
and asks there as it does for [any environment](#environments). Its disk is then kept as
`/User/State/VmManager/Bases/<environment>/Base.img`, and each isolated guest made with the
environment starts with a copy of it, which shares its blocks until either changes
([clones](files.md#clones)). Installing runs the image's own package manager, to install `sudo`,
with the whole internet. An environment named by `http://` may be on the local network, where Linux
may reach that.

Each guest holds its own copy of Linux in memory. On x86_64 under KVM on a Core i9-9980XE
(2026-12-19), in the suite's `linux`, an isolated guest resumed the 58 MB Linux
[as it first starts](#saved-guests) in 23 to 26 ms, and 3 s later had changed 5 to 7 MB of
it. Sharing that memory until it changes would save about 50 MB for each guest, until it is first
saved.

## Linux tools

A Linux tool is an [installed bundle](../library/loader.md#installed-bundles) whose manifest names
an image and a command in place of a native program. Its `linux` section, which `parseLinuxTool`
([manifest.h](loader/manifest.h)) reads, has an `image`, as `--environment` names one, a
`command`, and perhaps a `desktop`:

```
{
  "program": "Notebook",
  "uses": ["network:internet/pypi.org", "network:internet/files.pythonhosted.org"],
  "files": {"/Home/Notebooks": "write"},
  "linux": {"image": "python:3.14", "command": ["python3"], "desktop": "Inspect"}
}
```

Its program, `Notebook` beside the manifest, is an executable file of one
[line](../library/loader.md#interpreter-lines), which has `linux` run the tool when a shell starts
it by its path:

```
#!/Desktop/Tools/linux --tool
```

- **Opening it**, as from the launcher, has the Open service run `linux --tool` with its program in
  a Terminal, followed by the launch entry's arguments. Both ways, the arguments follow the
  manifest's `command`. A tool opens no files or URLs, as `opens` is refused in its manifest.
- **Its guest** is its own, an [isolated guest](#isolated-guests) in all but what follows. It has
  the bundle's name, and its windows are the bundle's. Its files are in
  `/User/State/VmManager/Tools/<bundle>` and stay when the bundle is deleted: `linux --list` lists
  it by its program's path, which `linux --remove` takes.
- **What it may use** is what its manifest declares, asked about on the same [review
  sheet](policy.md#the-review-sheet) as any bundle's, which VmManager asks for (`Policy.review`)
  each time the tool runs: its guest reaches the network and sees the `files` folders that were
  approved, those [chosen](open.md#chosen-folders) for it, and the folder a command runs in, if the
  person allows that when asked. A folder declared under `/Home` is seen there and in `/User/Home`,
  where it is; a link further along its path is not followed. Where what it uses has changed, its
  guest is saved and resumed with the change, or goes on as it is while something in it is in use.
- **What it may declare** is `windows`, `windows:interrupt`, `windows:bar`, `audio`, `open`,
  `power.hold`, `devices:gpu`, `network` and the internet, its hosts and the local network; a
  manifest with another use, or one with `jit`, `media`, `tunnel` or a single instance, is not
  accepted (`checkLinuxTool`). A guest whose tool does not declare the first six has none of them. It
  draws on the GPU whether or not the tool declares it.
- **The host's commands.** With `"desktop": "Inspect"`, the only profile a tool may name, the review
  sheet also asks whether it may see your settings and what the computer is doing. Where the person
  allows it, its programs run [desktop commands](#desktop-commands-in-linux) under that profile, as if
  `linux` had been given `--desktop Inspect`. Taken back on the Privacy page, it has none from the next
  time it is run. The answer is kept as `vms:inspect`, a use no manifest declares.
- **Its servers** are not reached from the host, since the host's loopback is not a bundle's to
  listen on: the worker's `/tmp` is the one the bundle would have if it were opened with a program
  of its own.
- **The image** is installed as an isolated guest's environment is, the person asked before it is
  downloaded, and tools and isolated guests with one image share it. A tool keeps the image its
  guest was made with: once its manifest names another, running it is an error until its guest is
  deleted. An image named by `http://` is refused.

## Desktop commands in Linux

A program in Linux runs a command on the host with `desktop`, where the `linux` command it runs
under was given a [sandbox profile](../library/loader.md#sandbox-profiles) for such commands:

```
linux --isolated claude --host api.anthropic.com --desktop Inspect claude
```

There, `desktop ps` lists the host's programs and `desktop Settings get system.mouse.speed` prints
the pointer's speed. `desktop` alone, or with `--help`, says what the profile allows
(`guideTo` in [programs.cpp](vms/programs.cpp)), for an agent to read. Without `--desktop` nothing
is allowed: `desktop` says so and exits with 127.

- **Which commands** is not listed anywhere: any program of the host's can be asked for, by its name
  or its path, and has only what the profile gives. `Inspect` and `Diagnose` come with the
  system for this. A profile with full access is refused.
- **Its words** are passed as they are written, with no shell on the host.
- **Its input, output and errors** are pipes, or a terminal of the same size where `desktop`'s input
  and output both are one. It exits with the command's status, 128 plus the number of the signal
  that ended it, or 127 where the command cannot be found or started.
- **Its folder** is the one `desktop` runs in where the command may see that path on the host, as in a
  [shared folder](#shared-folders), and `/` elsewhere.
- **Its variables** are `linux`'s own `PATH`, `HOME`, `USER`, `LOGNAME`, `LANG`, `SHELL`, `TZ` and
  `TMPDIR`, as others may hold what is not Linux's to have, such as keys, and `TERM` and `COLORTERM` from
  Linux.
- **It ends** with what ran it: ending `desktop`, `linux` or the guest sends it `SIGHUP`. Up to 32 run
  at once for each `linux`.
- **It asks as the guest.** `desktop Settings propose system.mouse.speed=0.7` has the person asked
  whether to change the setting, on a sheet that names the guest, once they are at the window `linux`
  runs in ([proposed settings](policy.md#proposed-settings)).

### What a command may do

A command has what all three of these allow, and what its own manifest declares of that:

1. **What `linux` has**, which is what the Terminal it was typed in has: `linux` itself starts the
   command, and an ordinary launch is [bounded](../library/loader.md#bounded-launches) by it.
2. **The profile.**
3. **What the guest was given** when the command starts, which `bounded` in
   [authority.h](vms/authority.h) narrows the profile to, so that a command reaches nothing for a guest
   that the guest could not:
   - The network it may reach: the internet, its [hosts](network.md#hosts) alone, the local network
     or none.
   - The folders shared with it, to read or to change as they are shared, beside the system's:
     `/Desktop`, `/dev`, `/etc`, and `Apps`, `Fonts` and `Settings` in `/User`.
   - Not `vms`, which runs other guests; `loader:delegate` or `loader:profile`, which pass on what
     `linux` has; `open` without the internet, nor `smb` without it and the local network.
   - A private `/tmp`, shared by the commands of one guest under one profile, so they reach no server on
     the host's loopback ([reach](network.md#reach)).

What a command prints is the guest's to send wherever the guest reaches: `Diagnose` gives the
system log to every host the guest was given. Every program in the guest may use what one `linux`
command allowed, since one user runs them all and nothing in Linux keeps them from each other. In the
shared guest that is each program of the person's there, so an agent is better given an isolated one.

### How a command reaches the host

`desktop` is the [agent](vms/agent.md), which every environment has at `/usr/local/bin/desktop`, unless
its image has one there. It connects to the guest's agent, which connects to the worker, which gives
the connection to VmManager (`VmHost.desktop`). VmManager starts nothing itself, having no
authority the command should: it passes the connection to the `linux` that allowed the command
(`HostCommands`, [commands.cpp](vms/commands.cpp)), and that `linux` runs the program and carries its
bytes.

The agent numbers each command it starts, in `DESKTOP_COMMAND` in its environment, and tells
VmManager which `linux` that is. A program started without the variable, as `sudo` starts one, is
taken for the last command that allowed any. The variable only finds the right one of a guest's own
`linux` commands: VmManager gives a connection to none that runs in another guest.

### Desktop commands of applications

An application of Linux's, opened from the launcher, runs under no `linux` command. The first time a
program in one runs `desktop`, as an agent in an editor's terminal does, the person is asked whether the
guest may see their settings and what the computer is doing ([Linux](policy.md#linux)). Allowed, its
commands run under `Inspect`, as the person's settings have that profile, narrowed to what the guest was
given as any others are. The answer is kept for the guest and is read again for each command, so taking
it back on the [Privacy page](policy.md#the-privacy-page) has the next one refused.

The agent marks an application's programs with a `DESKTOP_COMMAND` of its own. That says what to ask for and
keeps no program out: once the guest is allowed, any program in it can have what its applications do. A command
run by `linux` without `--desktop` is still told that nothing is allowed.

VmManager has the Open service start `linux --serve` (`Open.linux`) for the first command allowed, which is
opened as itself and so has the person's authority, and passes it that command and those after it
(`VmManager.serve`). It ends with the guest.

## Docker

Docker's engine runs in Linux, from the system image: `dockerd`, `containerd` and `runc` of Docker's
static release, as root. Programs on the host reach its API at `/dev/docker`, a
[service socket](local-sockets.md#service-sockets) VmManager serves as `vms.docker`.
Full-access programs have it, among them what Terminal runs, and an installed application that
declares it has it once a person approves it on its
[review sheet](../library/loader.md#what-a-bundle-may-use). The `docker` command is the
[docker port](https://github.com/desktopos/DesktopOS-Ports/blob/master/docker/README.md), which
talks to `/dev/docker` unless told otherwise.

Each connection is relayed to the engine's socket on a session of its own
([docker.cpp](vms/docker.cpp)). Its first request starts the guest if none runs, asking first
about [the network](#the-network) as a command does, and the agent starts the engine if it is not
running and waits up to a minute for it ([the protocol](vms/agent.md#connections)). When Linux
cannot start, each request is answered with status 500 and a message saying why, as `linux` says it;
when the engine cannot, the connection closes and the agent's log says why. What either end stops
sending ends the other's sending in turn, so `docker exec` and `docker attach` see the end of their
input and output.

- **Bound folders.** The service reads each request to create a container or a volume, up to 4 MB,
  for the host's folders it binds: the sources of its binds and bind mounts, and a local volume's
  device bound to a folder, under `/User`, `/Volumes` or `/Home`. Each is
  [shared with Linux](#shared-folders) as the folder a command runs in is, asking the person where it
  is not yet; one that is not shared answers the request with status 403 and a message naming it and
  how to share it. Since a shared folder is at the same path in Linux,
  `docker run -v "$PWD":/data` binds the host's folder as it would on Linux. Other paths are Linux's
  own. Past 4 MB, a request is passed on unread, and so is everything after a request that upgrades
  the connection.
- **What is kept.** Images, containers and volumes are on [the disk](#the-disk), in
  `/var/lib/desktop/docker`, and without one in memory.
- **The network.** Containers are on Docker's bridge, `172.17.0.0/16`, at `172.17.0.1` from Linux's
  side. The engine makes no firewall rules: what containers send elsewhere reaches Linux, whose
  agent [relays it](#the-network) as it does Linux's own, so containers reach what Linux may. They
  ask for names at `172.17.0.1`, where the agent answers as it does at `127.0.0.53`. Docker's proxy
  listens in Linux at each port a container publishes, where the host finds it as it finds any
  [server in Linux](#servers-in-linux): `docker run -p 8080:80` serves the host's
  `localhost:8080`.
- **In use.** The agent watches Docker's control group and tells the worker whether a container
  runs. A guest with a container running, or a connection to Docker open, is in use as one with a
  command running is: it is not [paused or saved](#idle-guests), and its servers are looked for.
  The agent stops the engine 30 s after the last connection to it ends with no container running.
  An idle engine uses more of a processor than an idle guest may, so the guest pauses only after
  that. The next connection starts it again.

## The service

`VmManager.run` is `kNotFound` without the Linux component, `/User/Apps/Linux/Kernel` and
`/User/Apps/Linux/System.img` ([below](#the-guest)). It first shares the folder the caller runs in
([shared folders](#shared-folders)). The first for a guest starts its worker, which asks the
service for the guest (`VmHost.start`). The service makes it with `guestCreate`, paid for by
the worker, and answers with the guest, the pages of the component's files, the user's name, the
[shared folders](#shared-folders), what of [the network](#the-network) Linux may reach, and the
guest's size:

- **Processors:** as many as the computer has, up to `kGuestMostVcpus`.
- **Memory:** half the computer's to start, up to 1 GB, and the most it may [grow](#memory) to: all
  the computer's but an eighth. Each is at least 512 MB, in 2 MB steps. A page costs nothing until
  Linux touches it, and what Linux frees [comes back](#memory).

Callers that arrive while the guest starts wait for it. Each gets a session: one end of a channel
whose other end the worker takes with `VmHost.next` and connects to Linux, and on which the
caller speaks the [agent's protocol](vms/agent.md). The service takes a files session for the
[volume of Linux's files](#linux-files-on-the-host) the same way, and a Docker session for each
connection to [Docker](#docker), on which it speaks Docker's API. `next` says which a session is.

An idle guest is [paused, and later saved](#idle-guests). Before it is saved, the worker asks
(`VmHost.stop`), naming how many sessions it has taken and the ports
[Linux's servers](#servers-in-linux) listen on, and the service agrees only if it has given no more,
so a session given as the worker asks is not lost: the worker goes on, and asks again later. As
the computer stops, the service [agrees regardless](#as-the-computer-stops). Once the service has
agreed, a new caller starts a new worker, which [resumes](#saved-guests) the guest. When a worker
ends, its sessions close.

`VmManager.open` opens an application of Linux's with files or an address, for the Open service,
which alone may ask ([applications](vms/bridge.md#applications)). It shares the files' folders as
`run` does the caller's, and starts the guest as `run` does.

`VmManager.guests` lists each guest: its name, its worker's process, whether it is paused, its size,
what Linux last said of its memory, and when asked, [what runs in it](#what-runs-in-a-guest). The
service asks each worker, which serves `VmGuest` on a second channel it is started with.

### Other monitors

A program that is a monitor itself, such as QEMU, has no right to create a guest. `vms.guests`
(`Guests` in [vms.capnp](vms/vms.capnp)) creates one for it, which the program pays for and then
runs with the calls in [guest.h](../common-include/base/system/guest.h) alone. The service keeps
nothing of it, and does not list, pause or save it. An application that declares `vms.guests` is
given it once the person approves it on the [review sheet](policy.md#the-review-sheet). A guest
gives the program no reach: it touches only the memory the program maps into it, and everything else
it does returns to the program.

## The worker

`VmWorker` ([worker/main.cpp](vms/worker/main.cpp)) is a tool the service launches for each
guest, restricted to the log, the channels it is started with, the folder of the guest's state,
`/User/State/Linux` for the shared one, which it may write and the service makes first, Linux
[as it first starts](#saved-guests), the [folders shared with Linux](#shared-folders),
[Linux's files on the host](#linux-files-on-the-host), which it names to the host's programs, the
[time zones](time.md#the-database), how full the host's volumes are, which `df` shows in Linux, and
what [Linux's windows](vms/bridge.md#identity) need. It is a
[background program](../library/loader.md#background-programs), so that it is asked to end as the
machine stops. It reaches [the network](#the-network) as far as Linux may. One thread runs each of
the guest's processors; another ([sockets.cpp](vms/worker/sockets.cpp)) moves bytes between
the sessions or the host's sockets and the guest, a third carries out the disk's requests, a
fourth the shared folders', and a fifth plays [Linux's sound](#sound). Up to eight more look up
names. Its main thread keeps [the windows of Linux's programs](vms/bridge.md).

The guest has nothing but its processors, its memory, an interrupt controller and Linux's own
virtio devices ([machine.cpp](vms/worker/machine.cpp) for what is common, and
[x86_64.cpp](vms/worker/x86_64.cpp) and [aarch64.cpp](vms/worker/aarch64.cpp) for each
architecture's part):

- **Memory** below 3 GB, and from 4 GB for the rest. The worker maps the same pages into itself
  to read and write what Linux shares with its devices ([memory.cpp](vms/worker/memory.cpp)).
- **The system image** at the first gigabyte boundary above the memory and 4 GB, mapped to read
  and run but not write.
- **The window** Linux [maps files](#mapped-files) into, at the next gigabyte boundary after the
  system image, as long as the memory up to 1 GB ([window.cpp](vms/worker/window.cpp)).
- **The region** Linux [grows](#memory) into, at the next gigabyte boundary after the window: the
  rest of the memory the guest may have, in whole 128 MB sections. Its pages are the memory's.
- **The aperture** Linux maps [the GPU](#the-gpu)'s buffers into, at the next gigabyte boundary
  after the region: 64 GB of addresses, with nothing at them until a buffer is mapped
  ([aperture.cpp](vms/worker/aperture.cpp)).
- **Devices:** virtio-mmio devices from `0xd0000000` ([virtio.cpp](vms/worker/virtio.cpp),
  [devices.cpp](vms/worker/devices.cpp)): a console, whose output goes to the log, vsock
  ([sockets.cpp](vms/worker/sockets.cpp)), the system image as persistent memory, entropy,
  a balloon ([balloon.cpp](vms/worker/balloon.cpp), [below](#memory)), the disk
  ([disk.cpp](vms/worker/disk.cpp), [below](#the-disk)), when there is one, the shared
  folders ([files.cpp](vms/worker/files.cpp), [below](#shared-folders)), and the region's
  memory device ([hotplug.cpp](vms/worker/hotplug.cpp), [below](#memory)), when there is
  one, [the GPU](#the-gpu) ([gpu.cpp](vms/worker/gpu.cpp)), when the computer has one Linux can
  use, and [the sound card](#sound) ([sound.cpp](vms/worker/sound.cpp)).

The guest stops when Linux turns it off, and when it restarts, as it does after a panic: the worker
ends, and logs a restart as an error.

### Idle guests

Every 10 s, the worker looks at how much processor time it has used, which includes the guest's.
A guest that has run no command or [container](#docker), had no [window](vms/bridge.md) open, no
[tray icon](vms/bridge.md#tray-icons) on the bar and no connection to [its servers](#servers-in-linux) or Docker, and been sent nothing on a [files
session](#linux-files-on-the-host) for a while, and has used less than 2% of a processor and not
[the GPU](#the-gpu) since the last look, and is not playing [sound](#sound), is paused, and after
longer [saved](#saved-guests)
([main.cpp](vms/worker/main.cpp)). How long is the `system.linux` settings domain's
([settings.json](vms/settings.json)): `pauseAfter`, 30 seconds by default, and `saveAfter`, 5
minutes, each 0 for never, on the Linux page of Settings. The service reads them and gives them to
each worker (`VmHost.rules`), which uses a change at its next look. A guest that is still working,
such as one running a program a command left behind, is neither paused nor saved.

To pause the guest:

1. The agent reclaims what Linux can free, and the worker waits up to 10 s for its answer.
2. It waits 3 s more, for Linux to report the free blocks that left ([below](#memory)).
3. If no command has come meanwhile, it stops each processor's thread from entering the guest.

The next command, connection to a server in Linux or to Docker, or request for Linux's files
resumes it. A paused guest's time stands still: each processor's count goes on from
where it stopped, so Linux's timers and monotonic clock leave the pause out, and the worker sends
the agent the time of day, which sets Linux's clock. A command that starts at once may see the old
time for a moment.

On an M4 Mac mini under HVF, a production aarch64 build with four processors and a 1 GB guest
(2026-12-12), measured as [kernel/time.md](../kernel/time.md#measured) does, with Linux installed in
a new data volume and `tools/drive.py run aarch64 --size 1280x800`: the processors woke 2.8 times a
second with no guest, 10.3 with the guest idle but for a `linux sleep` keeping it running, and 3.0
once it paused. The worker held 40 MB of pagesets while the guest ran and 42 MB paused. The guest
paused 36 s after the command was killed.

### Saved guests

A saved guest is a file that a worker resumes in place of booting Linux
([saving.cpp](vms/worker/saving.cpp), [state.h](vms/worker/state.h)). It holds each
device's state, the interrupt controller's, the guest's time, each processor's registers and
interrupt state ([kernel/guests.md](../kernel/guests.md#objects)), and the pages of the guest's
memory that hold anything but zeroes, which `pagesetPresence`
([memory.md](../kernel/memory/memory.md#volatile-memory-and-pressure)) finds without touching the
rest. It is written beside its name and renamed into place. A worker resumes a file only if the
same worker program saved it, byte for byte, from the same Linux component, with the same memory
and processors and [a GPU](#the-gpu) that describes itself the same, and on x86_64 only on a
computer whose processors have the same features; otherwise it boots Linux, and logs that it did. A
system update that leaves the worker as it was keeps the file. There are two:

- **`Image.state`**, in `/User/State/VmManager/Image`, is Linux as it first starts. A guest booted
  is saved as its agent first says it is ready, before it mounts the disk or the shared folders or
  makes the user, and then goes on. Each later start of any guest resumes it. No worker may write
  it: the one that saves it does so in its guest's folder and tells the service (`VmHost.image`),
  which moves it, and takes none from a worker that has been given a session.
- **`Guest.state`**, in the folder of the guest's state, is an idle guest, saved after `saveAfter`,
  or a guest saved [as the computer stops](#as-the-computer-stops). The next start resumes it, if
  Linux's disk is as it was saved (the same file, length and time of its last change), and removes
  it.

To save an idle guest, the worker resumes it and sends the agent Save. The agent writes back what
Linux has not written to the disk, drops Linux's caches and answers. The worker waits 3 s for Linux
to report what that freed, asks the service (`VmHost.stop`), pauses the guest, writes the file
and ends. A saved guest holds no memory. A guest is not saved, and is tried again `saveAfter` later,
while a program in it keeps a connection open, through Linux's [network](#the-network) or to
[its servers](#servers-in-linux), or has a context on [the GPU](#the-gpu), or when the agent does not
answer within 30 s; the guest pauses meanwhile.

Resuming, the worker reads the file into the guest's memory and starts each processor as it was.
The guest's time goes on from where it was saved, as after a pause. Linux's vsock connections are
gone, which the worker tells Linux's vsock driver, and the agent connects again. The worker
answers with 64 bytes from the host's random number generator, which Linux's is reseeded from, so
guests resumed from one file do not share its state, then the time of day, and then tells it to
mount the disk and the shared folders, those not mounted, and let commands start.

The shared folders stay mounted. A saved guest keeps what Linux holds in them: the paths it has
looked up, the files and directories it has open, what it was told of the names in each directory
that is [watched](#changes-on-the-host), the changes the agent was making, and which ranges of
which files it [maps](#mapped-files). As the guest resumes, the worker opens each of those files
again by its path, and watches those directories again, after which it looks at each name Linux
was told of and has the agent make what changed meanwhile. A file Linux has open that is no longer
there, or no longer shared, fails reads and writes with `EBADF`, and a page Linux maps of one is a
page of the worker's own.

While the shared guest is saved, after a restart too, the service listens at the ports its servers
listened on, which it keeps in `Guest.ports`, on the host's `127.0.0.1` and `::1`
([servers.cpp](vms/servers.cpp)). A connection to one starts a worker, which resumes the guest
and gives the connection to the server as a running guest's worker does. The service stops
listening as the worker starts.

On an M4 Mac mini under HVF, a production aarch64 build with four processors and a 1 GB guest
(2026-12-13), with `tools/drive.py run aarch64 --size 1280x800`, `saveAfter` at 15 seconds and
zsh's `time`, `linux --environment system true` took 1.99 s to boot Linux and save it as it first
started, and 0.19 s with the guest running. Resuming the idle guest's 66 MB file took 0.25 s, and
resuming the 57 MB `Image.state` 0.44 s, its disk left as a guest stopped mid-use leaves it. The
worker's part of each resume was under 45 ms. The first save came 75 s after the command that
booted Linux, and the next 19 s after the command that resumed it.

### As the computer stops

As the computer is about to stop or restart, once [Power](power.md#the-sequence) has asked the
windows to close and before it ends programs, it asks the service (`VmManager.stopping`, which needs
`vms:power`). The service has each worker save its guest (`VmGuest.save`) as an idle
guest is saved, but whatever it holds: Linux's connections end, its programs lose the GPU, the
service agrees to the worker's
`VmHost.stop` whatever it has given, and a guest whose agent does not answer within 30 s is
saved without it. A worker that has not started its guest ends at once. The service answers once
each worker has ended, or after 60 s. Until the computer stops, no guest starts and a command
waits, unless the stop is refused and Power says so (`stopping` false).

The next start, after a restart too, resumes the guest with what it had in memory and the programs
it ran, whose windows [come back](vms/bridge.md#windows-that-come-back) to their places. A command's
program in it has lost its connection to `linux`:

- **On a Terminal**, the command keeps its terminal in Linux. The Terminal [comes
  back](terminal.md#after-a-restart) with the `linux` command it was running typed at its prompt, and
  running it goes on with the same program, whose screen is drawn again, rather than starting another.
  The Terminal is known by its `TERM_SESSION_ID`, and the command by its arguments, its environment and
  its guest. A program that writes more than Linux's terminal holds waits until then. The agent keeps
  up to 16, past which it hangs up on the oldest.
- **Otherwise**, and with **Reopen windows** turned off, the agent hangs up on it as the guest resumes.

A system update that replaces the worker or the Linux component discards
the saved guest: the next start boots Linux from its disk, to which the agent wrote what Linux had
not as the guest was saved.

### Host sleep

As the computer is about to sleep, [Power](power.md#suspending) asks the service
(`VmManager.sleeping`, which needs `vms:power`), which has each worker pause its guest
(`VmGuest.sleep`) and answers once each has. As the computer wakes, each guest that ran goes
on, and Linux's clock is set as after any pause. Until then, a guest is neither paused nor saved
for idleness, and a command that comes waits.

### x86_64

The guest is a PC with nothing of a PC's but its processors:

- **Memory** leaves out the display's range below 1 MB.
- **Interrupts:** the kernel's x2APIC on each processor, and an I/O APIC with 24 pins, edge only
  ([ioapic.cpp](vms/worker/ioapic.cpp)). A multiprocessor table at `0xf0000` names the
  processors, the I/O APIC and its pins. There is no ACPI, PIC, PIT or PCI.
- **Devices** are on pins from 5, and the kernel's command line names them. Their registers are
  reached through instructions the worker decodes ([decode.cpp](vms/worker/decode.cpp)):
  moves to and from memory, and moves with zero extension.
- **Processor identity** ([identity.cpp](vms/worker/identity.cpp)): the host's features less those
  the kernel does not switch for a guest, with each of the guest's processors a core with one thread
  in one package. The caches are the host's, the last level shared by all of them. The host is asked
  once, as the guest starts. Linux also gets KVM's signature, which keeps it in x2APIC mode, and the
  time stamp counter's rate. Memory type ranges are on, all write-back.
- **KVM's interface**, in the part [the kernel has](../kernel/guests.md#the-paravirtual-interface):
  stolen time, dropping the translations of a processor that is not running without a wait for it,
  ending an interrupt by a byte in memory, and one call that interrupts several processors. Linux
  writes where it has each processor's records to KVM's registers, and the worker hands the kernel
  its own addresses of them.
- **Model-specific registers:** those the kernel keeps, and a few Linux sets that change nothing
  here. Any other raises a general protection fault, as on a processor without it.
- **Ports** read as zero, which tells Linux there is no PIC or PIT, except the first serial port's
  status. A write to the keyboard controller's or the reset control port's reset stops the guest.

Linux starts in 64-bit mode at its kernel's entry, with an identity map of the first 4 GB, its
boot parameters and a memory map, as a boot loader leaves it. The first processor's start-up
interrupts to the others start their threads in real mode. The guest stops when every processor
halts with its interrupts off, as Linux's `poweroff` leaves them, or when one resets, as a panic
does through `reboot=t`.

### aarch64

- **A devicetree** ([fdt.cpp](vms/worker/fdt.cpp)) describes the guest to Linux: its memory,
  processors, interrupt controller, timer and devices, PSCI, and the kernel's command line, with
  random bytes to seed Linux's.
- **Interrupts:** a GICv3. The kernel has each processor's CPU interface and redistributor, from
  `0xf0100000`, and the worker the distributor, at `0xf0000000`, with 64 shared interrupts, edges
  only ([distributor.cpp](vms/worker/distributor.cpp)). The devices are on shared interrupts
  from 32.
- **Time:** the generic timer's virtual timer, which the kernel gives the guest.
- **Device registers** are reached through loads and stores the processor describes. One it does
  not, such as a load of a pair, stops the guest with an error.
- **System registers** the kernel leaves to the worker: those the processor's maker defines, and
  the physical timer's, are undefined, as on a processor without them. The rest, such as the debug,
  performance monitor and error record registers, read as zero and ignore writes.
- **PSCI 1.0**, called with `hvc`: `CPU_ON` starts a processor's thread where Linux asks, and
  `CPU_OFF` ends it. `SYSTEM_OFF` and `SYSTEM_RESET` stop the guest.
- **The SMC Calling Convention 1.1**, for Arm's paravirtualized time alone: Linux asks each
  processor's [stolen time](../kernel/guests.md#the-paravirtual-interface) record's address, which
  is in a page below its kernel that the devicetree reserves. Other calls are not supported.

Linux starts at its image, loaded 2 MB into memory, with the devicetree after it and its address in
`x0`, at EL1 with its translation off, as the arm64 boot protocol asks.

### Debugging

With `--command-line log=info,VmWorker=debug` (`tools/run.py`), the worker leaves out `quiet` and
gives Linux a serial port for its first messages, so the whole of Linux's log reaches the console,
from its first line: `earlyprintk` on the first serial port on x86_64, and `earlycon` on a 16550's
transmit register at `0xe0000000` on aarch64. It also logs each model-specific register Linux
reaches for that the worker does not keep, and on aarch64 each undefined system register and
unsupported call.

## The guest

The Linux component is built in DesktopOS-Ports (its `linux` port) and installed in
`/User/Apps/Linux`: `Kernel`, a Linux kernel built for this guest, and `System.img`, an EROFS image of
an Alpine Linux userland with the agent and [Docker's engine](#docker). Linux reads the image in
place: it is persistent memory, which Linux maps rather than copies, so programs run from the host's
file pages. Nothing in Linux writes to it. What Linux keeps is on [the disk](#the-disk); `/tmp`,
`/run`, `/root` and the rest that change are memory: a [saved](#saved-guests) guest keeps them, and
they are lost when the guest stops.

The agent is Linux's first process. It mounts what the image needs, tells the worker it is ready,
and once the worker says so, mounts the disk and the shared folders, takes the time and the user's
name from the worker, makes the user, and runs the commands sessions ask for as the user, in
[environments](#environments) it installs on the disk. Its protocol is
[agent.md](vms/agent.md).

### The disk

Linux's disk is `/User/State/Linux/Disk.img`, a sparse file a terabyte long that the worker makes
when it first starts, and that takes space only for what Linux has written. An
[isolated guest](#isolated-guests) has its own. Without it, as without
a user volume, the guest starts with no disk, says so in the log, and keeps nothing.

The worker gives it to Linux as a virtio block device of 4 KB blocks
([disk.cpp](vms/worker/disk.cpp)). Requests are carried out on the device's own thread, so a
processor never waits on the host's files: reads and writes at the same offsets in the file, a flush
as `fsync`, and a discard, or a range Linux asks to be zeroes, as a hole punched in the file
([File.punchHole](files.md#holes)). Where the file system cannot punch holes, the disk offers no
discards and writes zeroes. After every 64 MB Linux writes, the device has the host write them to the
volume before it takes more, so Linux's writes do not fill the computer's memory.

The image holds the disk's file system as `mke2fs` made it, ext4 the disk's length, and the agent
writes it to a disk that has none. The agent mounts the disk at `/var/lib/desktop` with discards on,
so what ext4 frees goes back to the user volume, and set-user-ID programs allowed, for `sudo` in
[environments](#environments), and its `home` at `/home`. As the guest pauses, the
agent writes back what Linux has not yet written, so a guest stopped while paused loses nothing.

### Environments

Commands run in an environment: a distribution's userland, pulled from a registry as Docker pulls
an image, and unpacked on [the disk](#the-disk). `--environment` names it as Docker names an image,
`[registry/]repository[:tag][@digest]`, on Docker Hub unless a registry is named, under `library/`
when the repository has no `/`, and tagged `latest` unless a tag or digest is given. `http://` before
a name with a registry reaches it without TLS. Without `--environment`, commands run in Debian 13,
`debian:13`. `system` is the image's own Alpine userland, which needs no installing.

An environment that is not installed is installed as a command starts in it. On a terminal, `linux`
asks first, naming the download's size: `Download Debian 13 from Docker Hub (50 MB)? [Y/n]`. Return
or Y installs it, and N, Control-C or Control-D exits with 1. Without a terminal, `linux` exits with 1
and says to run it with `--install`, which installs without asking. A line on a terminal shows how
much has arrived and then that the environment is being set up, and is cleared once it is; without
one, a line names the download. Control-C stops it, exiting with 130. Input sent before the command
starts is kept for it.

`linux` says why an environment could not be installed: the registry has no such image or refused
it, Linux may not use the internet (see [the network](#the-network)), the registry cannot be
reached, or what failed.

The agent pulls the image ([registry.go](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux/agent/registry.go))
over HTTPS, through [the network](#the-network) as far as Linux may reach it, with the anonymous
token a registry such as Docker Hub asks for. It picks the image for Linux's architecture, `amd64`
or `arm64`, from an index, and checks the manifest a digest names and every blob against its digest
and size as it arrives. Layers are tar archives, gzipped or not, unpacked in order on the disk with
the whiteouts and opaque directories of the OCI format, every path resolved within the environment.
The agent then gives it:

- `/etc/hostname`, `/etc/hosts` and an `/etc/resolv.conf` naming the agent's DNS server, the
  directories that are mounted in it, and the `/Home` link.
- What the environment's `/etc/skel` holds that the user's home does not have yet.
- `sudo`, installed with the environment's `apt-get`, `dnf`, `apk`, `zypper` or `pacman` unless it has
  it. Where that fails, `linux` says it could not install `sudo`, and the environment is installed
  without it.

An environment is at `/var/lib/desktop/environments/<registry>/<repository>/<tag>` (`sha256-<hex>`
for a digest), as `root`, with `image.json` beside it: the image's name, the manifest's digest and
the environment variables its configuration names. `image.json` is written last, once the rest is
on the disk, so an environment without it is not installed. It is removed before it is installed
again, as is what an install that fails leaves. What is mounted in it is unmounted first, and
nothing on another file system is removed.

The first command in an environment after the guest starts mounts `/proc`, `/sys` and `/dev`, a
`/tmp` and `/run` of its own, `/home`, `/Desktop`, `/User` and `/Volumes`, and the sockets and the `xdg-open` of
[programs with windows](vms/bridge.md) in it, and makes the user in it: in its `passwd`, `group`,
`shadow` and `gshadow`, in place of any with the same name or ID 1000, with `bash` as its shell
where the environment has it, and in `/etc/sudoers.d/desktop`, which lets the user run anything with
`sudo` without a password. It also gives the environment the [time zone](#the-time-zone) and the
desktop's [fonts](#fonts), and its own
`pkexec` at `/usr/local/bin/pkexec` where the environment has nothing there. A distribution's
`pkexec` asks polkit over a system bus, which environments do not have. The agent's runs the program
with the environment's `sudo` instead, as `sudo`'s rules allow, in the directory it was run in, and
with `PKEXEC_UID` set to the user's ID. Commands
then run in a mount namespace of the environment's, with the environment as its root. They are not
chrooted, since Linux refuses a chrooted program a user namespace, which the sandboxes of Chromium,
Electron's programs and Bubblewrap are made of. Environments share the home and Linux itself: their
processes see each other, and no init system runs in them.

Programs have the limits a distribution gives them, which the agent sets as Linux starts
([limits.go](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux/agent/limits.go)): 1024
open files, 524288 for one that asks for more, and enough inotify watches for an editor that watches
a large tree. `/dev/shm`, `/tmp` and `/run` each hold up to half the memory Linux [may grow
to](#memory). Chromium keeps what it downloads in `/dev/shm`, over 1 GB for some pages.

### The time zone

Linux has the host's [time zone](time.md#the-systems-zone), from when it starts and as it changes. The
worker sends its name and its rules, the zone's file in the host's database, to the agent
([Zone](vms/agent.md#messages)). Where an environment has the zone installed, its `/etc/localtime`
is linked to it, so programs find the zone's name there too. Any other has the rules at that path,
as `system` does. `/etc/timezone` names the zone where an environment has that file. A program reads
the zone as it starts.

### Fonts

Linux's programs have the desktop's fonts. The service shares `/User/Fonts` and `/Desktop/Fonts`
with every guest but one installing an environment, to read, as every application may read them
([opened programs](../library/loader.md#opened-programs)). The agent gives each environment
`/etc/fonts/conf.d/52-desktop.conf`
([fonts.go](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux/agent/fonts.go)), written
again by the first command in it after the guest starts, from the folders' `Families.txt` files
([Text](../ports/skia/README.md#text)):

- fontconfig finds the fonts of both folders, the person's first.
- A name an `alias` line gives, such as Arial, is its families where no font is installed under
  that name. A generic family, such as `sans-serif`, `monospace` or `system-ui`, is its families
  and then the `fallback` families, ahead of the environment's own choices for it.
- A character the fonts asked for lack is drawn from the `fallback` families, after every other
  family. Among them, the family a `language` line gives the program's language comes first, so a
  Han character takes the forms of the program's region.

The file comes after a person's own fontconfig files and `/etc/fonts/local.conf`, which can change
any of this, and before the distribution's choices of families. A change made to it is lost. The
fonts Appearance gives window text and terminal text are GTK's, through the [settings
portal](vms/bridge.md#appearance).

### Shared folders

A folder of the host's that is shared with Linux is at the same path in Linux, and the image has
the host's `/Home` link to `/User/Home`. The person allows each folder once, on a sheet the
[Policy service](policy.md#linux) shows and keeps the answer to, or chooses it for Linux on the
[Privacy page](../apps/settings/README.md#privacy), to read or to change.

`VmManager.run` is given the folder `linux` runs in, which the service resolves. Unless the running
guest has it already, the service asks `Policy.shareFolder` for the root of the git work tree it is
in, the nearest folder above holding `.git`, or for the folder itself outside one. The search stops
below the home directory, so a repository of the person's settings there is not shared whole. A
folder a file view may not hold, such as `/User` or `/Volumes`, is not asked about. Once the folder
is shared, `run` answers with the folder `linux` runs in, which `linux` names in Start, and
otherwise with none, so the command starts in the user's home. For a command in a [remote
session](../library/loader.md#remote-sessions) nothing is asked, so what is not already allowed
fails with `kRemote`. A folder in
[`/Volumes/Linux`](#linux-files-on-the-host) is not shared, and is answered as Linux has it, with
`~` for its home directory.

Whatever reads a path a caller names does so on a thread of its own: the path may be in
`/Volumes/Linux`, which the service itself serves.

As it starts the worker, the service asks for what is approved (`Policy.guestAccess`) and keeps
the folders that are directories a file view may hold, and adds the [fonts](#fonts)' folders to
read. The worker's view holds each, writable as shared, and `VmHost.start` names them. A folder approved while the guest runs is given to the
worker with [Loader.share](../library/loader.md#sharing-files), and `VmGuest.share` gives it
every folder shared. A folder taken away on the Privacy page stays shared until the guest stops.
The worker also shares files and folders a person
[gives Linux one at a time](vms/bridge.md#links-and-files).

The worker gives them to Linux as a virtio file system, tagged `desktop`, and answers Linux's FUSE
requests from the host's files at the same paths on the device's own thread
([files.cpp](vms/worker/files.cpp)). The agent mounts it at `/run/desktop/host` and binds its
`/Desktop`, `/User` and `/Volumes` over the image's empty directories of those names. Above the
shared folders, from those three down, a directory holds only the names that lead to them and
cannot be changed, but to make again a file shared by itself to change; the three are there with
nothing shared.

- **Owner and mode.** Every file is the user's, with the mode the host keeps. In a folder shared to
  read, modes lose their write bits, and a change is refused with `EROFS`.
- **Times.** A file has the time it was last changed, in whole seconds, as its three times.
- **Caching.** In a directory the worker watches, Linux keeps names, including one it found
  missing, and a file's attributes for an hour, and a file's pages across opens, until a change on
  the host is [made again in it](#changes-on-the-host). Elsewhere, and for a directory's own
  attributes, it keeps them for a second, and a file's pages until its length or time changes. A
  file Linux [maps](#mapped-files) has no pages of its own in Linux.
- **Not kept:** hard links (`EPERM`), devices, pipes and sockets (`EPERM`), extended attributes
  (`EOPNOTSUPP`), exchanging two names (`EINVAL`), and preallocation but of a range to fill
  (`EOPNOTSUPP`). Locks are Linux's own, which programs on the host do not see.

The worker names a file by its path, which Linux builds one name at a time. What Linux removes or
renames through it changes the paths it holds below, and a file removed or replaced is missing from
then on, so a link made where a directory was is not looked through. The host follows links in the
directories above a file, but within the worker's view: the shared folders and Linux's own state.

#### Changes on the host

The worker watches each directory in a shared folder that Linux holds, up to 4,096 at once, with
`Directory.watch` ([watching directories](files.md#watching-directories),
[watcher.cpp](vms/worker/watcher.cpp)), and keeps what it last told Linux of each name in one:
whether it is there, and the file's type, number, length and time
([files.cpp](vms/worker/files.cpp)). When the host reports a change to a name, the worker
looks at the name again, and where it is not as Linux was told, sends the agent the change
([Changes](vms/agent.md#changes-on-the-host)). One thread of the agent's makes it again in
Linux, at the same path under `/run/desktop/host`: it creates what was added, removes what was
removed, and opens a file whose contents changed and truncates it to the length it has. FUSE
requests carry the ID of the thread that made them, and the worker answers that thread's requests
for a name it was sent as done, changing nothing on the host. Linux then drops what it cached of
the name, and inotify reports the change as it would one made in Linux: `IN_CREATE`, `IN_DELETE`,
or `IN_MODIFY` and then `IN_CLOSE_WRITE`.

Linux learns of a name added or removed as soon as the host reports it, and of a file's new
contents once its writer closes or flushes it, or once writeback collects its pages, about five
seconds after it was written. Linux's own changes are reported to the worker as well, and leave
the names as Linux was told, so nothing is made again. The host gives times to the second, so a
rewrite that leaves a file's length and time as Linux last saw them is made again only when Linux
last changed the file more than 10 seconds before.

A watch that missed changes, as one more than 32 changes behind does, has every name in its
directory looked at again. A directory beyond the first 4,096, and one whose watch ended, keeps the
second-long caching.

#### Mapped files

Linux maps a regular file of 1 MB or more on the user volume into a window of the guest's
physical addresses, rather than reading copies into its own cache: virtio-fs's DAX, which the agent
mounts with `dax=inode`, so the worker's attributes for each file say whether it is mapped. The
window is the virtio file system's shared memory region, and costs Linux 64 bytes of its memory for
each 4 KB page of it. Linux maps 2 MB of a file at a time (`FUSE_SETUPMAPPING`), and takes ranges
back as the window fills or it lets go of the file (`FUSE_REMOVEMAPPING`). The worker opens the
file itself and maps the file's pages, which are the host's cache of it, at the window's addresses
([window.cpp](vms/worker/window.cpp)). Linux reads, writes and runs the file there as memory,
so what either side stores the other reads at once.

- **Which files.** Linux decides as it first looks a file up, so one it holds from before it was
  1 MB is read through requests until Linux lets go of it. Files on other volumes are always read
  through requests.
- **Writing.** A write that lengthens a file goes through a request. A range Linux maps to write has
  the file's blocks in it allocated first, so a full volume fails the write with `ENOSPC` there.
- **A full volume.** A store that finds no room for its block, in a range mapped when there was,
  holds the processor that made it, which tries the store again each second until there is room.
  The worker logs a warning once a minute meanwhile.
- **Growing and shrinking.** As the file grows, the worker maps what Linux touches past what it
  mapped. Where the host shortened the file and Linux, not yet told, stores past the new end, or
  where a page cannot be read, the guest is given a page of the worker's own until Linux is next
  sent attributes or a batch of changes is made. A store to it is lost.
- **Changes.** Linux's stores make no request, so a change the host reports to a file mapped to
  write that keeps its length is taken for Linux's and not made again.

### Linux files on the host

The Linux user's home directory, `/home/<name>` on [the disk](#the-disk), is the host's volume
`Linux`, at `/Volumes/Linux`, where Files and every other program read and change it. The service
mounts it with `Vfs.attach` ([attached sources](files.md#attached-sources)) once Linux has a disk:
as the system starts, which starts the service, or else as a guest first starts. It serves the
volume through library/filesystem as a [format without a device](files.md#formats-without-a-device)
([volume.cpp](vms/volume.cpp)), and asks the agent for each listing, read, write and change on
a files session, a channel the worker connects to the agent's files port as it does a command's
([agent.md](vms/agent.md#files)).

- **The guest starts for it.** Using the volume while no guest runs starts one, as a command does,
  and waits for it. A files session counts as no command: what is sent on it resumes a paused guest
  and keeps it from [pausing or being saved](#idle-guests) for the usual while after, but a session
  left open does not. Mounting the volume, its space and watching its directories start none.
  Without a guest, its root lists empty until it is next used a second or more later, and its space
  is the room on the volume Linux's disk is on, as far as the disk's length.
- **As the user.** The agent does the host's requests on threads with the user's file-system user
  and group IDs, so the host may do in the home directory what the user may, and what it makes is
  the user's.
- **Paths** are found in the home directory through no link and not out of it (`openat2` with
  `RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS`). The host follows links itself, in its own namespace.
  FIFOs, sockets and devices are not shown.
- **Caching** is a share's ([formats without a device](files.md#formats-without-a-device)): a
  directory's listing serves for a second, and a file its new listing gives another length or time
  is read afresh. What the host writes reaches Linux as it is written back, within 5 seconds, or at
  once when it is synced. A directory the host watches is watched in Linux with inotify, so its
  watchers hear of Linux's changes as Linux makes them, and a watch waits through a guest's stop or
  save for the next to start.
- **A file removed or replaced** while the host has it open stays readable and writable through the
  handle the agent keeps, until the host closes it or the guest stops.

### The network

Nothing Linux sends leaves by a network interface. The worker makes its connections on the host,
with what the person allowed Linux to reach: the internet, the local network, both or neither. A
`linux` run while no guest runs asks, on the folder's sheet or on one of its own, until both are
answered ([Policy](policy.md#linux)), and the Privacy page lists the answers. As it starts the
worker, the service reads what is approved, launches it with `network:internet` and `network:local`
as approved and `network:guests` always ([reach](network.md#reach)), and names the first two in
`VmHost.start`. A change applies when the guest next starts. With neither, Linux has only loopback,
and [its servers](#servers-in-linux) can still be reached from the host.

In Linux, every address but [Docker's bridge](#docker) is routed to loopback, and a BPF program in
the socket lookup gives the agent each TCP connection and UDP datagram for an address that is
neither loopback's nor [its interface's](#linuxs-interface). For each connection, and each exchange
of datagrams between two endpoints, the agent connects to the host's port 1025 and says where it was
for ([the protocol](vms/agent.md#connections)). The worker makes it with a socket of its own and
relays the bytes or datagrams both ways, so Linux reaches what the host reaches, as the host's rules
allow it. An exchange of datagrams ends after 30 seconds with nothing passing either way.

A program's `connect` succeeds once the host's has, and otherwise fails as it did, so a program that
tries each of a name's addresses in turn, or IPv6 and IPv4 at once, goes on to one the host can
reach. An nftables rule queues the packet that opens each connection, a program's or a container's,
to the agent, which lets it go on once the worker answers that the connection is made. Otherwise it
has Linux reject the packet: with a reset, `ECONNREFUSED` to the program, or with an ICMP error for
no route (`ENETUNREACH`), an unreachable host (`EHOSTUNREACH`) or one Linux may not reach
(`EHOSTUNREACH` over IPv4 and `EACCES` over IPv6). Where the host's connection timed out, the packet
is dropped, and the program's times out in its turn.

Linux's `/etc/resolv.conf` names `127.0.0.53`, where the agent answers DNS questions over UDP and
TCP by asking the worker, which looks the names up as the host does
([name resolution](network.md#name-resolution)): addresses (A and AAAA) and the names of addresses
(PTR), with a CNAME where the name is an alias. Without the internet, the host may look up only
`localhost`, numeric names, those in a tunnel's domains and those ending in `.local`, and other
questions are refused.

#### Linux's interface

Where Linux may reach a network, it has an interface, `eth0`, which carries nothing
([interface.go](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux/agent/interface.go)).
Programs look for one to tell whether the computer has a network. Without it, Chromium and
Electron's programs, Discord among them, take themselves to be offline, GLib says there is no
network, and `getaddrinfo` finds nothing for a program that asks for the addresses the computer can
use (`AI_ADDRCONFIG`). Its addresses, `192.0.0.2` and `fd64:6573:6b74:6f70::2`, are Linux's own, so
programs in Linux reach each other at them. Its default routes come after the one to loopback, which
every packet takes.

#### Servers in Linux

While a command runs, and for 5 seconds after the last ends, the agent looks every second for TCP
sockets listening in Linux on loopback or on every address, and tells the worker which ports they
are on whenever that changes ([the protocol](vms/agent.md#connections)). The worker listens at
each port on the host's `127.0.0.1` and `::1`, and passes each connection it takes to the agent,
which connects to the same port on Linux's loopback and relays it. So a server a command runs, such
as `linux python3 -m http.server 8000`, is at `http://localhost:8000` on the host, as WSL 2 forwards
a distribution's ports to Windows' `localhost`. A port a program on the host already listens on
stays that program's, and the worker logs it.

The worker's listeners have `network:guests`, so Linux's servers are reached as a computer on the
local network is: by programs that see the shared `/tmp`, the person's among them, and by programs
in other sandboxes that have `network:local` ([reach](network.md#reach)). A connection to a server
counts as a command for [idle guests](#idle-guests): the guest does not pause while one is open, a
paused guest resumes for it, and a saved guest's servers are listened for by the service and
[resumed](#saved-guests) for it.

### The GPU

Programs in Linux draw and decode video on the computer's GPU with Mesa's and Intel's own drivers,
as programs on the host do. The worker gives Linux a virtio GPU with no outputs
([gpu.cpp](vms/worker/gpu.cpp)) whose contexts are virtio *native contexts*: each context a program
makes is one the host's driver makes for the worker, and the commands the program's driver writes go
to the host's driver as they are, which checks them as it checks any program's
([drivers/gpu.md](../drivers/gpu.md)). Linux has the device where the host's driver speaks such a
protocol, AMD's ([amdgpu](../drivers/amdgpu/README.md)) or Intel's xe
([intelgpu](../drivers/intelgpu/README.md)). Where it does not, as on aarch64 and in QEMU, Linux has
no GPU, and programs draw on the processor with their environment's Mesa.

The worker has `devices:gpu` and `devices:gpu-guest`, which tells the driver that its contexts are
the programs of a virtual machine: it may have more of them, each named and
[blamed](../drivers/gpu.md#virtual-machines) for itself.

- **Requests.** Linux's virtio-gpu driver sends what programs ask for in one queue. Each context has
  a thread in the worker that carries out its requests in order, so a program waiting for room on the
  GPU keeps no other from it. A request that signals a fence is answered once the host's driver has
  finished the work it names, which the worker reads from the context's
  [progress page](../user-include/gpu/progress.h).
- **Buffers** are the host's memory, charged to the worker, and are not part of the guest's. One a
  program maps is shown in the aperture at the address Linux chose, with the cache mode the host's
  driver gave it. A program's buffers reach another's as the host's do, by the driver's `share`, as
  when a compositor in Linux shows a window. The memory a context's answers arrive in goes as the
  program closes it, so a library can let the GPU go and open it again on the same file, which Linux
  gives one context.
- **Losing the GPU.** When the host's driver ends, or ends a context whose work hung, what the
  program asks of that context fails as it does after a GPU reset, and a program that handles one,
  by Vulkan's `VK_ERROR_DEVICE_LOST` or OpenGL's robustness, makes another. What it still has mapped
  of the context's buffers becomes memory of the worker's own.
- **Saving.** A guest whose programs have contexts pauses and is not
  [saved](#saved-guests) for idleness. One saved as the computer stops loses them: its programs find
  that the GPU was reset.

The drivers are part of the Linux component, in `/usr/lib/desktop/gpu`, built from the release of
Mesa and of Intel's media driver that the host's are
([linux-mesa](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux-mesa/README.md),
[linux-media-driver](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux-media-driver/README.md)).
An environment's own Mesa may lack the driver for a native context, and none has the one for Intel's,
whose protocol is DesktopOS's. The agent mounts them in each environment that has GNU's C library
for x86-64, and starts its commands with the variables that name them to the libraries that load
drivers. All but Intel's video driver are there for 32-bit programs too, and each variable names
those after the 64-bit ones, for each program's loader to take what it can:

| Library | Variable | AMD | Intel |
| --- | --- | --- | --- |
| Vulkan's loader | `VK_ADD_DRIVER_FILES` | RADV | ANV |
| libglvnd, for EGL | `__EGL_VENDOR_LIBRARY_FILENAMES` | radeonsi | Zink, over ANV |
| libgbm | `GBM_BACKENDS_PATH` | the same | the same |
| libva | `LIBVA_DRIVERS_PATH`, `LIBVA_DRIVER_NAME` | `radeonsi` | `iHD` |

The image's own `system` environment has musl, which cannot load them, and
[Docker's](#docker) containers are not given them. An environment installs the libraries that load
the drivers as it would for any: in Debian 13, `sudo apt install libvulkan1` for Vulkan,
`libegl1` for OpenGL, which on Intel's GPU needs `libvulkan1` too, and `libva2` for video. The
drivers load the window system's libraries (libxcb's, libxshmfence, libwayland-client) from the
environment. Those come with the packages apt recommends with `libvulkan1`: without one, the loader
leaves the driver out, and programs find no GPU or a software renderer. 32-bit programs need the
same of their own architecture, such as `libvulkan1:i386`.

An X11 program that draws with OpenGL through GLX uses its environment's own Mesa, not these
drivers, since the library is found by a name with no path. Where that Mesa does not speak the GPU's
native context, as Debian 13's does not, it draws with Zink over the Vulkan driver here, if it finds
the GPU that way, and otherwise on the processor.

### Sound

Linux has one sound card, virtio's, which plays one stream of 16-bit samples and records nothing
([sound.cpp](vms/worker/sound.cpp)). The worker plays what Linux gives it through the
[Audio service](audio.md), as any program plays its own, so it is mixed with the rest, has Linux's
volume and goes to the output the person chose. Programs reach the card through the sound server of
Linux's session, PipeWire, which takes the place of PulseAudio's and mixes them
([linux-windows](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux-windows/README.md)).
It is started when a program first connects to it, and closes the card after five seconds with
nothing to play.

- **Time.** A buffer goes back to Linux once the service has read it, which is what Linux counts as
  played, and the card reports how long it then takes to be heard
  ([Latency](audio.md#latency)) as its delay. A stream whose periods are shorter than 20 ms, as
  PipeWire's are, is an interactive one of the service's, and others are for playback.
- **Without an output**, or while the service is unavailable, buffers go back at the pace they would
  have been played at and nothing is heard, so a program that plays goes on. The worker tries the
  service again every two seconds.
- **Saving.** A guest that plays is neither paused nor saved for idleness. One saved as the
  computer stops has the buffers it queued given back as played, and goes on playing as it resumes.

### Game controllers

Linux has the computer's game controllers: each HID device with a gamepad or joystick
[collection](../drivers/i2c.md#programs), as the HID device it is, with its maker's numbers, name and
reports. So Linux's own drivers and programs find the controller they know, with its rumble, lights,
motion sensors and touchpad, and Steam and Proton treat it as they do on any Linux.

- **Asking.** The first time Linux has a window open while a controller is connected, the person is
  asked whether Linux may use game controllers ([Policy](policy.md#linux)). The answer is kept and
  holds for every controller, and an isolated guest is asked about by its name. [Linux
  tools](#linux-tools) have none.
- **From the host.** VmManager ([controllers.cpp](vms/controllers.cpp)) finds the controllers in the
  device registry, opens each as a program does, and gives the worker the connection, so the worker
  reaches no other device. A controller plugged in or paired while Linux runs is there at once.
- **In Linux**, the agent makes the device from what the worker tells it
  ([controllers.cpp](vms/worker/controllers.cpp), [the protocol](vms/agent.md#controllers)), and
  does what udev does for it, so programs find it as they would under systemd. The descriptor it
  is made from has the controller's game controller collections alone. A device whose input is
  [withheld](../drivers/i2c.md#programs) from programs, as one that is a keyboard in the same
  reports is, is not given to Linux.
- **What Linux sends it**, such as rumble and lights, goes to the controller, and so do the feature
  reports it reads and writes, whose collections are the controller's own.
- **While nothing uses one**, the worker does not read it. A controller that reports hundreds of
  times a second whether or not it is touched costs Linux nothing until a program opens it, and a
  connected one does not keep the guest from [pausing](#idle-guests).
- **The display stays on** for 30 seconds after a button, stick, trigger or hat was last moved,
  while Linux has a window open. A controller is not input to the host, so it does not wake a
  display that has gone dark.
- **Saving.** A resumed guest has its controllers unplugged and plugged in again.

Which controllers the host itself reaches is what decides: Xbox controllers over Bluetooth, and
Sony's, Nintendo's and other HID controllers over USB. Xbox controllers on USB, and those with
Microsoft's wireless adapter, speak a protocol that is not HID, and Sony's and Nintendo's use
Bluetooth Classic, whose HID profile the host [lacks](../drivers/bluetooth.md#later).

### Games

Steam, and Windows games through Proton, run in an [environment](#environments) on x86_64. In
Debian 13:

```sh
curl -fsSL https://repo.steampowered.com/steam/archive/stable/steam.gpg |
  sudo tee /usr/share/keyrings/steam.gpg > /dev/null
echo 'deb [arch=amd64,i386 signed-by=/usr/share/keyrings/steam.gpg]' \
  'https://repo.steampowered.com/steam/ stable steam' |
  sudo tee /etc/apt/sources.list.d/steam.list
sudo dpkg --add-architecture i386 && sudo apt update && sudo apt install steam-launcher
```

Steam is then in the launcher. Valve's `steam_latest.deb` installs too, with
`sudo apt install ./steam_latest.deb`: the first time Steam starts, it asks in a terminal to turn on
32-bit packages and install those it needs. What games need beyond what any program does:

- **32-bit programs.** Steam itself, many games, and parts of Wine are 32-bit. Linux's kernel runs
  them, and the [GPU's drivers](#the-gpu) are there for them.
- **Waits as Windows does them.** Linux's kernel has `ntsync`, which Wine uses in place of slower
  waits of its own, and has Wine answer the system calls of programs that make them without
  Windows' libraries (`SYSCALL_USER_DISPATCH`).
- **The whole display**, which a game that asks for it covers, and [draws each pixel
  of](vms/bridge.md#x11-programs-that-cover-the-display) whatever the display's scale. A GPU too slow
  for that many takes a lower resolution from the game's own settings. A game in a tile is enlarged
  on a scaled display.
- **User namespaces**, which Steam's containers are made of, are any user's to make.

### What runs in a guest

Asked for processes, `VmGuest.status` asks the agent for Linux's, all but its kernel's
threads, with each one's processor time and resident memory, and waits up to a second for the
answer. A paused guest is not asked: the worker answers with the list it last had. A guest that is
not paused wakes to answer, and asked every second, as Activity asks by default, it does not pause.
So ask only while someone is looking. [Stats](stats.md#guests) relays the guests,
`sysctl guest` prints them, and [Activity](../apps/activity/README.md) lists a guest's processes
beneath its worker.

## Memory

The guest's memory is one pageset, charged to its worker. A page costs nothing until Linux
touches it. Linux starts with part of the memory it may have, and grows and shrinks through
virtio-mem:

- **Growing.** The rest is the region, a virtio-mem device's, which Linux plugs in 4 MB at a time,
  up to the size the worker asks for, and onlines where it can unplug it again as far as its own
  needs allow (`memory_hotplug.online_policy=auto-movable`). Linux keeps a record of each page only
  once it has plugged it in. When Linux's processes wait for memory, the agent sends Pressure
  ([agent.md](vms/agent.md)), and the worker asks for a quarter more than Linux has, and at
  least 256 MB, up to the region's size and [what the host can spare](#what-the-host-can-spare).
  Programs that write many files, as an installer does, wait for memory however much Linux has,
  since its own file cache takes all of it.
  Linux takes on any allocation (`vm.overcommit_memory=1`), however much larger than the memory it
  has, and grows as the program touches it.
- **Running out.** A program can fill memory faster than the agent says it is short. So Linux tells
  the memory device before it kills a process for want of memory, and also once an allocation has
  waited 100 ms for Linux to reclaim some, since reclaiming can go on for minutes, freeing a few
  pages of files that are wanted back at once. The worker then asks for more as it does for
  Pressure, and whatever was allocating waits until the first of it is there, for up to 10 s. This
  is the [port](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux/README.md)'s own
  change to Linux, with a feature and a configuration field of the device's that virtio does not
  have. Linux kills a process once it has all it may have, or all the host can spare. Where reclaim
  goes on instead, finding next to nothing with less than a 32nd of Linux's memory available, it
  kills one after a second, which is the port's change as well. A container's own memory limit is
  not Linux running out.
- **What describes the memory.** Linux needs 2 MB for its record of each 128 MB before it can use
  them, in memory for itself rather than memory it can unplug. The driver sets 4 MB aside for that,
  and may use Linux's last reserve as well. While Linux has less than 32 MB free for itself, it
  keeps the next 128 MB it plugs in for itself.
- **Unplugging.** As the guest pauses, once it has reclaimed, the worker asks Linux to unplug all
  it plugged in but 128 MB of what it has free, and gives it 5 s. Linux unplugs only the blocks it
  can move every page off; the rest stays plugged.

### What the host can spare

The host sees a guest as one process, its worker. A host that runs out of memory
[ends the process that holds the most](../kernel/memory/memory.md#reclamation), which is likely a
large guest's worker, and every program in Linux ends with it. Linux that runs out kills one of its
own. So a guest may grow to nearly all of the computer's memory, and the worker keeps what Linux
could fill within what the host has.

What the host can spare (`Machine::margin`) is the memory it has available, as
[memory pressure](../kernel/memory/memory.md#volatile-memory-and-pressure) counts it, less what the
host is left, less what Linux has been let have and not touched, or touched and given back, which it
may fill without asking. `objectInfo` says how much of the guest's memory is resident.

The host is left an eighth of the computer's memory where Linux has run out, since Linux would
otherwise kill a process. That is what the host
[needs to run well](../kernel/memory/memory.md#reclamation): its kernel keeps a sixteenth free, and
its programs run from files that need about as much. Where Linux's programs only wait for memory,
the host is left a sixth, at which its pressure is normal.

- **Growing** stops at it. Less than 32 MB more is not given.
- **Taking back.** Programs on the host can take memory Linux was let have and does not use. Where
  that leaves the host 32 MB short of an eighth or more, the worker asks Linux to unplug that much
  of what it has free beyond 128 MB. It looks every 10 s while the guest runs, and as the host's
  pressure rises.

Linux can still fill memory it was let have in the 10 s before the worker takes it back, and guests
that grow at once each count the same memory as spare, so the host can still run out and end a
worker.

### Giving memory back

Linux gives memory back through its balloon driver:

- **Free page reporting.** Linux reports free blocks of 2 MB or more about 2 s after they are
  freed, up to 32 at a time, and leaves them alone until the worker answers. The worker discards
  them from the guest's memory, so they cost nothing until Linux uses them again, when they read
  as zeroes. Linux reports only while 64 MB more is free than it keeps in reserve.
- **The balloon** gives up as many pages as the worker asks for, which it discards the same way.
  Linux takes them back as it runs out of memory.
- **Statistics:** Linux says how much of its memory is free, available, and holding its caches as
  it starts, and again when the worker asks: as the guest pauses, when the host's memory is
  critically short, and when its processes are listed.
- **Reclaim.** The agent has Linux drop the caches and other memory it can do without, then
  [compress](#compressing-linuxs-memory) the memory its programs used least recently, stopping when
  that makes anything wait for memory, and gather free memory into blocks for Linux to report
  ([agent.md](vms/agent.md)).

The worker asks for reclaim as it pauses the guest, and when the host's
[memory pressure](../kernel/memory/memory.md#volatile-memory-and-pressure) rises to warning. At
critical, it also asks the balloon for all Linux has available beyond 128 MB, and gives it back
when pressure returns to normal. A paused guest is asked nothing: it gave back what it could as it
paused. Once memory runs short, the host compresses a paused guest's memory as it does a program's,
which it does not do while the guest runs ([compression.md](../kernel/memory/compression.md#guests)).

On an M4 Mac mini under HVF (aarch64, a 1 GB guest, 2026-12-12), 256 MB a command filled came
back between 0.8 and 1.8 s after the command ended, in eight runs of the suite's `linux`, which
prints it.

### Compressing Linux's memory

Linux compresses its programs' memory itself, in zram: a swap device in memory, whose pages LZ4
compresses into zsmalloc's. Its multi-gen LRU chooses the pages by when they were last used, which
the host cannot see of a guest's memory. The agent makes zram Linux's only swap as Linux starts,
the size of the most memory Linux may grow to, with no limit of its own. zram takes memory for the
pages it holds, and 16 bytes for each page it could hold, which is 14 MB on a computer of 4 GB.
Nothing is swapped to a disk.

Linux's own reclaim takes programs' memory only reluctantly (`vm.swappiness` 10), so a guest short
of memory [grows](#memory) into what the host can spare rather than compressing. The agent's
[reclaim](#giving-memory-back), as the guest pauses and when the host's pressure rises to warning,
compresses programs' memory after dropping the caches, and what that frees goes back to the host as
other free memory does. The oldest pages go first, whatever they hold, and zram keeps a page that
does not compress as it is, which frees nothing but leaves it out of the way of later steps; reclaim
stops after 256 MB that freed next to nothing. Once the guest is paused, the host's compression
fails on zsmalloc's pages, which it then
[passes over](../kernel/memory/compression.md#pages-that-do-not-compress).

On the build machine under KVM (`tools/drive.py start x86_64 --memory 4G`, December 21, 2026), a
guest holding 700 MB of random numbers and 900 MB of text in `/dev/shm` moved all of it into zram
when the host's pressure rose: zram held the 1.68 GB in 1.18 GB, about 500 MB less.

## Testing

The suite's `linux` runs `linux` with pipes and on a terminal, and checks exit codes, output, a
missing command and the terminal's size, that commands run as the user in its home on the disk, that
16 MB written to the disk and removed comes back to the user volume, that a shared folder is at its
path with only the names leading to it above, where Linux reads, writes, renames, links and dates
files as the host then sees and a 3 MB file it copies is the same, that one shared to read refuses a
change, that inotify in Linux reports a file the host adds, rewrites to the same length and removes,
and a directory it adds and removes, that Linux then reads the file rewritten, sees a name it found
missing once the host adds it, and is told of its own change once, that reading a 3 MB file the host
made leaves Linux's cache as it was, that Linux's copy of it is the same, that the host reads what
Linux writes into it at once, and Linux what the host adds to it, that a command starts in a shared
folder run in through `/Home`, in its home in a git work tree declined from below its root, and in a
folder approved while the guest runs, and in Linux's home when run in `/Volumes/Linux`, that the
home directory is there, where the host reads a file, a link and a 300 KB file Linux made, Linux
reads as the user's a file and a 200 KB one the host writes, and sees the host's rename and
removals, and a directory the host watches tells it of a file Linux adds, that memory a command
filled comes back once it ends, that Linux grows as fast as a command fills one buffer nearly as
large as the memory it may have, that with all but 1 GB of the computer's memory taken Linux kills a
command that fills more than is left, before and after it has grown, and its other programs go on,
that a busy command on a busy host has stolen time, that `linux` with no input ends on SIGTERM and
Linux hangs up on its command, that a server in Linux is reached at its port on the host's loopback,
both ways and with each end ending its sending in turn, and by a program in another sandbox with
`network:local`, and that `VmManager.guests` lists the agent but not Linux's kernel threads. At
`/dev/docker`, `linux` checks that the engine answers, loads an image made in `system` of its
BusyBox and musl, and runs a container from it that serves a shared folder at the port it publishes
on the host's loopback, and one that looks a name up and writes to a shared folder, that a container
binding a declined folder is refused with a message naming it, and that `exec` carries input and
output on its upgraded connection, with each end's end of sending. `linux` also runs a program that
[uses the GPU](#testing-the-gpu), and [windowtest](../apps/testsuite/linux/windowtest.c), one like
it that draws in shared memory, whose window `linux` finds on the desktop as Linux's, answering the
notification it sends with the button it has, and has closed. Where the run attaches a network,
Linux may reach the local network and not the internet, and `linux` checks that it fetches a page
and 4 MB from the run's HTTP server, posts 2.5 MB that come back the same, asks the run's DNS server
over UDP, looks up `localhost` through the host, is refused a name and an address on the internet,
is told a connection to a port nothing listens on was refused, and reaches a server of its own at
its interface's address. `linux` sets the host's time zone and checks that Linux has it. Every
command but those checking [environments](#environments) runs in `system`. The suite removes Linux's
disk before it starts the guest, so no environment is installed: `linux` checks that Debian 13 is
not installed without a terminal or `--install`, nor without the internet. Where the run attaches a
network, the suite puts an image on the run's HTTP server, which serves it as a registry does, of
two layers made in `system`: its userland and a layer that removes a file and adds one. `linux`
checks that `--install` installs it and that a command in it runs as the user, with the variable its
configuration names, without the files the image does not have, and with the shared folders, and can
make a user namespace, and that an image whose layer does not match its digest is not installed.
`linux` makes an [isolated guest](#isolated-guests) and checks that it sees the folder it was
allowed and none of Linux's, that the host sees what it writes there, that its home is its own, that
it keeps its environment, that `--list` lists it, that it is refused the local network and a name it
was not given but not one it was, and that given another host it is resumed with what it had in
memory; that two more are made from the same image, downloaded once; and that each is deleted with
what it kept and what was allowed it. It installs a [Linux tool](#linux-tools) whose image is
`system`, and checks that it runs by its path and through the Open service, with the folder and the
host its manifest declares and no other, and that it is refused once its manifest names another
image. The sheets and the question before a download need a person, so they were checked by hand on
x86_64 on 2026-12-19 with `tools/drive.py`: Claude Code, installed in an isolated guest given five
hosts, saw the one folder it was allowed and was refused every other host it asked for, and a Linux
tool was opened from the launcher and from zsh, and was asked about again once its bundle's files
had been replaced.

`linux` runs [the host's commands](#desktop-commands-in-linux) from `system`: that there are none
without a profile, that `Inspect` lists settings and programs and neither changes a setting nor
reads the log, which `Diagnose` does, that words, a megabyte of input and output, the terminal's
size, the folder and the exit status go through, that a command which ends before its input does
still gives its status, that a profile giving more than the shared guest and an isolated one have
gives each its own folders and network, and that a command ends with `desktop` and with `linux`. The
host test `commands for Linux` ([authority_test.cpp](vms/authority_test.cpp)) checks how a profile
is narrowed.

Late in the run, `linuxPauses` waits for the idle guest to pause, and checks that
it unplugged some of what it grew by and that a command resumes it with the time of day, then leaves
one waiting for a line on a terminal. Before its Docker checks, with `saveAfter` set to 15 seconds,
`linux` waits for the guest to be saved, checks that a command resumes it with what it wrote to
`/tmp`, that its stolen time has not gone backward, that a program it left running reads the files
it held open in a shared folder, one mapped, and that the saved guest is removed, waits for it to be
saved again, and removes it to check that a command then resumes Linux as it first started, in which
the Docker checks run. It ends leaving the guest running. On x86_64, a run with `--power restart`
boots again after the restart, and `linuxRestarted` checks that a command then resumes the guest the
computer saved as it stopped with what it wrote to `/tmp`, and that the command `linuxPauses` left
waiting is given a line by the same command on the same terminal. These skip themselves when the
Linux component is not installed, when the machine runs no guests, and under QEMU's x86_64 emulation
with more than one processor, as `guests` does ([kernel/guests.md](../kernel/guests.md#testing)).
The test machine's 2 GB give Linux little room to grow, so the checks that it grows and runs short
skip themselves unless the run has `--memory 4G` or more.

Where run.py passed `btports=`, `linux` pairs the
[simulated gamepad](../drivers/bluetooth.md#testing-under-qemu), and checks that a button pressed on
it reaches a program in Linux and a report written there reaches it, that both do once the guest has
been saved and resumed, and that Linux has no controller once it is forgotten. The controllers sheet
was checked by hand with `tools/drive.py` on x86_64 on 2026-12-19, as was revoking its answer.

Install the component in the test media first:

```bash
(cd ../DesktopOS-Ports && ./ports.py install linux --mode test --arch <arch>)
tools/run.py test <arch> --headless --tests linux,linuxPauses
tools/run.py test <arch> --headless --tests linux,linuxPauses --memory 4G
```

Where QEMU emulates x86_64, the runs need `--command-line smp=1`.

A rebuilt data volume, as after a change to the test media, does not have it, so install it again
after building. On an M4 Mac mini with QEMU 11.1.4 (2026-12-11), the worker's `Linux started in`
line said 700 ms on aarch64, under HVF with four processors, and 833 ms on x86_64 under QEMU's
emulation. In a Terminal on a production build, once each (`tools/drive.py run`, the same computer
and date), it said 696 ms on aarch64 and 565 ms on x86_64 with `--command-line smp=1`.

### Testing the GPU

No GPU QEMU has speaks a native context, so `tools/run.py test` gives the machine a GPU with no
hardware, [TestGpu](../drivers/testgpu/testgpu.cpp) (`software=testgpu`,
[drivers/README.md](../drivers/README.md#enumeration-and-matching)). It describes the HP
EliteBook's AMD GPU and serves AMD's protocol through the same
[service library](../drivers/gpuservice/README.md) as the AMD driver, with system memory for buffers,
and carries out only the commands that write data to memory, on the processor. With `testgpu=intel`
it describes the XPS 13's Intel GPU instead, serves xe's, and carries out nothing. It serves virtual
machines alone, so no program on the host finds it.

As Intel's it names the layouts the Intel driver presents, so Linux's windows take the
[GPU's path](vms/bridge.md#pictures) to the host, whose compositor refuses the buffers, and show
what is in them, which nothing drew. It logs a warning when a buffer one program maps compressed is mapped
uncompressed by another, or the reverse ([Compression](../drivers/intelgpu/README.md#compression)):
the real GPU would show such a buffer as noise.

[gputest](../apps/testsuite/linux/gputest.c), a Linux program with no libraries that the build makes
for the suite, uses it through Linux's virtio-gpu driver as Mesa does. It speaks AMD's protocol
alone, so `linux` fails with `testgpu=intel`, which is for running Intel's drivers by hand. `linux`
runs it to make contexts, buffers and mappings, wait for submissions by syncobj, share a buffer
between programs and lose a context to work that faults. While one holds a context, the guest must
pause, not be saved, and draw again once it resumes, and with `--power restart` on x86_64, the
context is lost in the guest `linuxRestarted` resumes.

Nothing in the suite runs Mesa's or Intel's drivers in Linux, or draws. The commands below run to
the end on TestGpu, with nothing drawn, in Debian 13 with
`sudo apt install weston vulkan-tools vainfo ffmpeg g++ libvulkan-dev`. That checks that each
library finds its driver and that the GPU's protocol is understood. On the laptops they check that
the drivers draw, and how fast:

```sh
# A cube, in a Wayland compositor with no screen.
export XDG_RUNTIME_DIR=/tmp/xdg WAYLAND_DISPLAY=w; mkdir -p -m 700 $XDG_RUNTIME_DIR
weston --backend=headless --renderer=gl --idle-time=0 --socket=w & sleep 2
vkcube --wsi wayland --c 1000

# A video, decoded and converted to RGB.
ffmpeg -benchmark -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 \
  -hwaccel_output_format vaapi -i FILE -vf scale_vaapi=format=bgra -f null -

# What drawing costs.
curl -O https://raw.githubusercontent.com/desktopos/DesktopOS/master/apps/vulkan/vkspeed.cpp
g++ -std=c++20 -O2 -o vkspeed vkspeed.cpp -ldl && ./vkspeed
```

On the host, run the same `ffmpeg` command with the
[ffmpeg port](https://github.com/desktopos/DesktopOS-Ports/blob/master/ffmpeg/README.md), which
ignores the device's path, and [`vkspeed`](../apps/vulkan/vkspeed.cpp), built from the same file.
Run each with the computer plugged in and nothing else drawing, since a GPU's clocks follow its
load. With Debian 13, one run each, the XPS 13's on 2026-12-15 and the HP EliteBook's on 2026-12-16:

| | XPS 13: Linux | Host | HP: Linux | Host |
| --- | ---: | ---: | ---: | ---: |
| 3840x2160 10-bit HEVC film, pictures a second | 262 | 272 | 64 | 64 |
| Heavy frames a second | 56.3 | 55.6 | 10.5 | 10.5 |
| Light frames a second | 5,004 | 5,054 | 788 | 794 |
| Round trips a second | 6,694 | 10,867 | 3,508 | 5,830 |
| Writing the GPU's memory, GB/s | 21.4 | 20.3 | 7.2 | 7.4 |
| Reading it, GB/s | 21.5 | 20.5 | 7.2 | 7.4 |

Linux draws and decodes as fast as the host, to within 4%. It waits longer to hear that the GPU has
finished, by 57 us on the XPS 13 and 114 us on the HP, which a program notices only if it waits
after each small piece of work. The memory is mapped the same in both, so its figures compare the
two C libraries' `memcpy`, both of which store a large copy
[past the cache](../library/README.md#the-c-library). The host's are from 2026-12-16 on both laptops.

### Testing games

Nothing in the suite runs Steam, Proton or a game. [gametest](../apps/testsuite/linux/gametest.c) is
a small Windows game for checking them by hand: it draws with Direct3D 11 over the whole display,
and shows and rumbles a controller through XInput. In Debian 13, with
`sudo apt install gcc-mingw-w64-x86-64 gcc-mingw-w64-i686`, and Proton run by
[umu-launcher](https://github.com/Open-Wine-Components/umu-launcher) or by adding the program to
Steam:

```sh
curl -O https://raw.githubusercontent.com/desktopos/DesktopOS/master/apps/testsuite/linux/gametest.c
for arch in x86_64 i686; do
  $arch-w64-mingw32-gcc -O2 -mwindows -o gametest-$arch.exe gametest.c \
    -ld3d11 -ldxgi -lxinput -luuid -lgdi32
done
umu-run ./gametest-x86_64.exe 60; cat gametest.log
```

On x86_64 under KVM on a Core i9-9980XE (2026-12-19), with GE-Proton 11-19 in Debian 13 and no GPU,
both covered the display at about 115 frames a second drawn on the processor, with input and rumble
of a simulated Xbox controller over Bluetooth and DualSense over USB, each unplugged and plugged in
again as the game ran. With [TestGpu](#testing-the-gpu) as either GPU, both found the GPU's driver in
Proton's container. On a display of 2560x1600 at 167% (2026-12-20), both drew all of its pixels, at
about 25 frames a second on the processor. Steam was run as far as its sign-in window. None of its
games has been run, nor any game on a GPU that draws.

## Limitations

- **Only TCP and UDP** go through: `ping` and raw sockets do not work.
- **Only Linux's TCP servers, containers' published ports among them, can be reached, and only from
  this computer**: the worker listens on
  loopback alone, and not for UDP.
- **A server is found only while a command runs**, or within 5 seconds of the last ending, and up to
  a second after it listens.
- **A connection to a server that has stopped listening** is taken and then closed, rather than
  refused.
- **Removing the `desktop` table from nftables**, as `nft flush ruleset` in Linux does, has every
  `connect` succeed at once until Linux next starts, and a connection the host cannot make is then
  reset.
- **A datagram the host cannot send is dropped**, with no error to the program that sent it.
- **Names are A, AAAA and PTR only**, and answers last 10 seconds, whatever the records say.
- **A rename on the host reaches Linux as a removal and an addition**: inotify reports `IN_DELETE`
  and `IN_CREATE` rather than a move, and a program in Linux in a directory renamed finds it
  deleted.
- **A rewrite on the host within 10 seconds of Linux's own change to a file**, leaving its length
  and time to the second as they were, is taken for Linux's: Linux keeps what it cached of the file
  for up to an hour.
- **Only 4,096 directories are watched at once.** In any further directory Linux holds, it sees a
  change on the host within a second, and inotify is not told.
- **A rewrite on the host of a file Linux maps to write**, keeping its length, is not reported to
  inotify in Linux.
- **A store to a mapped file finds a full volume by waiting** for room, which holds one of Linux's
  processors, rather than failing.
- **A store past the end of a mapped file the host has just shortened is lost**, rather than
  faulting.
- **Linux files on the host are cached as a share's are**: outside a watched directory, a program
  on the host sees Linux's change within a second, and a file it keeps open and reads without
  looking it up again is not checked.
- **What the host writes in Linux's files reaches Linux within 5 seconds**, or when synced.
- **A link in Linux's files leads where its target does on the host**: an absolute target, or one out
  of the home directory, names the host's file, not Linux's.
- **Only the home directory** is on the host, not the rest of Linux's files or environments'.
- **`system` has no `sudo`.**
- **`/usr/bin/pkexec` fails**: a program that runs `pkexec` by that path, rather than finding it
  on its `PATH`, gets the environment's own, which needs polkit.
- **An isolated guest given hosts reaches whatever shares their addresses**
  ([hosts](network.md#hosts)), and whatever one of them passes on: a host that stores what anyone
  sends it is a way out for what the guest can read.
- **Nothing removes or updates an environment kept for isolated guests** but deleting its folder in
  `/User/State/VmManager/Bases`, after which the next guest made with it downloads it again. One
  named by a tag such as `latest` stays the image it was then.
- **A guest with a connection open is paused but not saved**, as one whose program keeps a
  connection to the internet is.
- **A command in the background takes some of what is typed** in the Terminal it was started from, as
  any background program that reads its input does: there are no process groups to stop it. Give one
  with a window no input, as in `linux code < /dev/null &`.
- **Only [a command of the host's](#desktop-commands-in-linux) itself is sent `SIGHUP`**, not what it
  started, which may go on after it.
- **A command does not outlive the computer stopping**: its program is saved with the guest, but
  its connection to `linux` is gone as the guest resumes.
- **A guest that takes over a minute to save as the computer stops is not kept**: it starts again
  from its disk, to which Linux wrote what it had not, and loses what it had in memory. On x86_64 in
  QEMU under KVM on a Core i9-9980XE (`tools/run.py test x86_64 --headless --memory 32G`, with a
  step in the suite that filled 700 MB of `/dev/shm`, 2026-12-20), 802 MB took 3.5 s to write, after
  the 3 s for Linux to report what it freed: about 13 GB is the most there.
- **A guest saved by another worker or Linux component is not resumed**, as after a system update,
  nor on x86_64 one saved on a computer with other processors, losing what it had in memory and the
  programs it ran.
- **Linux does nothing against side channels**: its kernel is built without the mitigations for
  Spectre, Meltdown and the like, so a program in Linux may be able to read the memory of Linux's
  kernel and of other programs in Linux. Nor does the host protect itself from the guest
  ([The switch](../kernel/guests.md#the-switch)).
- **A name the host adds while a guest is saved** is not reported to inotify in Linux, unless Linux
  had looked it up and found it missing.
- **A file held across a save is opened again by its path**: one the host renamed meanwhile fails,
  and one put in its place is opened instead.
- **An environment is not a container**: its files are its own, but its processes share Linux's with
  every other environment's in the guest, and nothing starts its services. An
  [isolated guest](#isolated-guests) has one to itself.
- **Linux does not know when the host is offline**: where it may reach a network, its programs take
  the computer to have one, and their connections fail as the host's do.
- **Only an image's environment variables** are used of its configuration: not its user, working
  directory, entry point or command.
- **Nothing updates or removes an environment**: a tag pulled once stays as it was, and its space
  comes back only with Linux's disk.
- **Images only from registries that give tokens anonymously**, with no signing in; layers compressed
  with zstd are refused.
- **A full user volume** fails Linux's writes to its disk, after which ext4 makes the disk read-only
  until the guest next starts.
- **The disk does not grow**: its file system is the terabyte it was made with.
- **Docker makes no firewall rules**, so what it would enforce with them, such as keeping its
  networks apart, is not enforced.
- **Only images of the computer's architecture** run: Linux has no emulator for others.
- **The GPU draws only for environments with GNU's C library**, on x86-64: not for `system`'s programs,
  Alpine's or containers'. What each library lacks is in
  [linux-mesa](https://github.com/desktopos/DesktopOS-Ports/blob/master/linux-mesa/README.md#what-doesnt-work).
- **Games whose anti-cheat refuses a virtual machine or Proton** do not run.
- **Xbox controllers on USB, and Sony's and Nintendo's over Bluetooth**, are not
  [controllers Linux has](#game-controllers).
- **What Linux's windows lack** is in [their own list](vms/bridge.md#limitations).
- **`linux` does not install the component.** It is installed by hand, as [any port
  is](../README.md#installing-more-software).
