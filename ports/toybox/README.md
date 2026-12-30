# Toybox port

Toybox is installed as `/Desktop/Tools/toybox`, with symlinks for enabled commands.
It dispatches using `argv[0]`; `toybox <command>` also works. Upstream source is a
pinned submodule under `external`, licensed under 0BSD.

[miniconfig](miniconfig) selects commands. [toybox-port.py](../../tools/toybox-port.py)
uses upstream `scripts/kconfig.c` to resolve the configuration and emits source lists,
headers and command names. Meson uses that same command list to create symlinks in
the desktopfs system image. Shell builtins can shadow those names; an absolute path
selects the installed command.

## Supported behavior

The port includes text processing, checksums, file inspection and mutation, archives
and compression, a hex editor and a pager, and network clients and servers. Consult the
miniconfig for the complete list rather than maintaining a second list here, and
[Excluded commands](#excluded-commands) for what is left out.

`gzip`, `zcat` and the compression `tar -z` runs use the system's [zlib](../zlib/README.md).
`tar` starts its compressor or decompressor as a child, found by name. When it reads an archive of
a kind it has to detect from a stream it cannot seek back in, such as `tar x` from a pipe without
`-z`, it also restarts itself in a child to unpack what the decompressor produces, and feeds the
decompressor itself (see [Starting children](#starting-children)). `cpio -p` restarts itself the
same way, to read in the target directory the archive it writes. Neither `tar` nor `cpio` makes
the hard links an archive records, and neither creates device nodes or FIFOs.

`time` reports the processor time the C library reads from the kernel, all of it as user time
(see `GetRusage` in [sysdeps.cpp](../../library/base/mlibc/sysdeps.cpp)). `watch` reruns its
command as a child and signals only that child. `nice` maps its niceness onto the scheduler's
levels ([niceness](../../kernel/scheduling.md#niceness)) and starts its command as a child, which
starts at the lowered level. `fallocate` calls `posix_fallocate`
([files.md](../../services/files.md#writes-and-durability)). `cp`, and whatever else copies a whole
file into an empty one through `sendfile_len`, clones it first with `fclone()`, which shares its
blocks within a desktopfs volume ([files.md](../../services/files.md#clones)). Where that fails,
`sendfile_len` has the file system copy, as a share's server does
([files.md](../../services/files.md#copying-within-a-file-system)), and reads and writes what it
does not.

`timeout` sends its signal to the command alone, since there are no process groups, and learns
that the command ended from `SIGCHLD` interrupting its wait. `nohup` ignores a hang-up and waits
for its command; a hang-up a shell passes on reaches only the job's process, nohup, not the
command it started ([terminal.md](../../services/terminal.md#interrupts-and-window-changes)).
`setsid` starts its command outside the job its shell passes the terminal's signals to, and
returns at once unless `-w` has it wait; `-c` and `-d` change nothing, since a terminal's session
is set from its master end. A standard stream that `nohup`, `setsid` or `netcat` serve to their
command rather than pass on (see [Starting children](#starting-children)) ends when they do.
`nproc` reports every processor the kernel started, with or without `--all`, since a program's
threads may run on any of them.

The network commands use the C library's sockets
([network.md](../../services/network.md#sockets)): `wget` over HTTP (it is built without TLS, so
an `https` URL fails), `ftpget`, `ftpput`, `telnet`, `tftp` and `netcat` as clients, and `netcat
-l` or `-L` to accept connections. With a command, `netcat` starts it as a child for each
connection with the connection as its standard streams, so `nc -l -p 8080 httpd DIR` serves `DIR`;
`httpd` and `nbd-server` serve one connection on their standard streams, as under inetd. Without
`-p`, `netcat -l` prints the port it bound and stays in the foreground. `sntp` asks a time server
the time: `-s` fails with `EPERM`, since only the network service may set the clock
([network.md](../../services/network.md#the-clock)), `-a` fails with `ENOSYS`, since nothing
slews it, and `-d` continues in a child that restarts toybox.

`logger` writes through `syslog()`, which the C library sends to the Logger
([the C library](../../library/README.md#the-c-library)). `hostname` reports the machine's name,
`desktop`, and cannot change it. `getconf` reports what `sysconf()`, `pathconf()` and `confstr()`
answer, and "undefined" for a name the C library does not know. `stty` shows and changes what a
pseudoterminal's line discipline implements ([terminal.md](../../services/terminal.md)), and
exits with an error when a setting does not hold, as `stty raw` and `stty sane` do, since each
changes flags the discipline does not keep. `blkid` and `fstype` identify the format of an image file; with
no argument, `blkid` looks for disks in Linux's `/proc/partitions`, which does not exist. `man` reads pages
from `-M` or `MANPATH`, and none are installed. `memeater` needs `-M`, since `mlock()` fails with
`ENOSYS`. `shred` overwrites a file through its file system, which on desktopfs, a copy-on-write
file system ([storage.md](../../services/storage.md)), writes new blocks and leaves the old ones,
and any snapshot holding them, as they were.

`tail -f` follows each regular file with a
[directory watch](../../services/files.md#watching-directories) on its resolved path (see
[portability.c](portability.c) and [watch.cpp](watch.cpp)). An append is printed once its
directory reports it, which is when the writer closes or syncs the file, or within about five
seconds while the writer keeps it open and unsynced. A pipe or terminal is not followed, as POSIX
has `-f` ignore a pipe on standard input; with nothing to follow, `tail -f` ends after printing the
tail. A file renamed away is no longer followed. `tail -F` reopens files by polling, as upstream's
does. The suite's `sharesFiles` follows a file through an append, and `useZsh` runs `sed -i` and
`find -delete`.

`ls` writes a folder's files as a [table](../../services/terminal.md#tables) in a Terminal that
draws them, with their names, sizes and times, and with `-l` their modes, links, owners and groups
too. **Open** types [`open`](../../services/open.md#the-open-command) and the file. `ls` writes text
to a pipe or a file, with an option that chooses the output's form (`-1`, `-C`, `-m`, `-x`, `-g`,
`-n`, `-o`, `-ll`, `-w`) or how names are written (`-b`, `-q`, `-N`), with `-R`, `-f`, `-i`, `-s` and
`-Z`, and for more files than
[a table holds](../../library/description/README.md#commands-output). A table copied is one file to a
line, as `ls` writes to a pipe, without the total of `-l`.

Writable volumes support file and directory creation, recursive copying, renaming
and moving within a volume, copy/remove moves between volumes and modification-time
preservation.
`/Desktop` is sealed and mounted read-only. Ownership and permission changes are
accepted but not stored. Attribute lists are empty; attribute get/set returns
`ENOTSUP`. `ln -s` makes symbolic links on desktopfs volumes and `/tmp`, and fails
with `EPERM` on FAT ([files.md](../../services/files.md#symbolic-links)). Hard links
(`ln` without `-s`) and special files are unsupported.

## Excluded commands

Every command upstream ships is built except those its `android` and `example` directories hold,
which are Android's and upstream's samples, and those below. Most of what remains reaches Linux
interfaces that have no counterpart here.

| Excluded commands | Reason |
|---|---|
| `ps`, `top`, `free`, `uptime`, `sysctl`, `mount`, `df` | First-party programs of the same names in `apps/stats` report from the [Stats service](../../services/stats.md) |
| `vi` | [Vim](../vim/README.md) is the editor |
| `iotop`, `pgrep`, `pkill`, `pidof`, `pmap`, `pwdx`, `lsof`, `vmstat`, `netstat` | Read Linux's `/proc`, which does not exist; the Stats service reports processes and the system |
| `killall`, `killall5` | Find processes by name in Linux's `/proc`, which does not exist; `kill` is built, and reaches any program the Loader started but an essential one ([ending a chosen program](../../library/loader.md#ending-a-chosen-program)) |
| `renice` | Changes the niceness of process IDs typed at a shell, which name processes it cannot reach ([niceness](../../kernel/scheduling.md#niceness)) |
| `ulimit`, `prlimit` | Set another process's limits by its ID, by default the shell's; zsh's `ulimit` builtin sets the shell's own |
| `chrt`, `taskset`, `ionice`, `iorenice`, `uclampset`, `linux32` | Linux's scheduling policies, processor affinity, I/O priorities and personalities, which have no counterpart ([scheduling.md](../../kernel/scheduling.md)) |
| `flock` | Locks a descriptor number its shell opened, and a descriptor on a file never reaches a child, so the lock would be the command's own and end with it ([whole-file locks](../../services/files.md#whole-file-locks)) |
| `reboot`, `halt`, `poweroff` | Linux's `reboot()`; the first-party `shutdown` asks the [Power service](../../services/power.md) |
| `dmesg`, `klogd`, `syslogd` | Read Linux's kernel log or stand in for a syslog daemon; programs and `syslog()` write to the Logger ([output.md](../../services/output.md)), and `logview` reads the log |
| `umount` | Programs do not mount or unmount: the namespace mounts each volume as it appears ([files.md](../../services/files.md#namespace-and-mounting)) |
| `ifconfig`, `ip`, `ipaddr`, `iplink`, `iproute`, `iprule`, `iptunnel`, `route`, `arp`, `arping`, `brctl`, `tunctl`, `vconfig`, `rfkill`, `dhcp`, `dhcp6`, `dhcpd`, `dumpleases` | Configure Linux's network interfaces through ioctls, netlink or raw sockets; the network service configures its interfaces, and `net` shows and changes its settings ([network.md](../../services/network.md)) |
| `ping`, `ping6`, `traceroute`, `traceroute6` | Need ICMP or raw sockets, which programs are not offered; `net ping` sends echoes from the network service |
| `host` | Builds DNS queries itself with `res_mkquery()` and reads servers from `/etc/resolv.conf`, neither of which exists; `net lookup` asks the resolver |
| `dnsdomainname` | Looks the machine's name up in DNS, which does not know it |
| `tftpd` | Reads datagrams, and who sent them, from a UDP socket given as standard input, which a child here is given only as a stream ([the C library](../../library/README.md#the-c-library)) |
| `telnetd`, `tcpsvd`, `udpsvd` | `telnetd` logs a user in for each connection, and the other two fork for each; upstream builds them only with fork |
| `login`, `sulogin`, `getty`, `su`, `passwd`, `chsh`, `useradd`, `adduser`, `userdel`, `deluser`, `groupadd`, `addgroup`, `groupdel`, `delgroup`, `who`, `w`, `last`, `mkpasswd` | There is one user and no logins: the [user database](../../library/README.md#the-c-library) is fixed and nothing records sessions; `mkpasswd` also needs `crypt()`, which the C library does not have |
| `init`, `oneit`, `chroot`, `pivot_root`, `switch_root`, `nsenter`, `unshare` | Start the system, or change a process's root or Linux namespaces; the Loader starts every process with the namespace its launcher gives it ([loader.md](../../library/loader.md)) |
| `insmod`, `rmmod`, `lsmod`, `modinfo`, `modprobe`, `mdev` | Linux's kernel modules and device nodes; drivers are programs the Device Manager starts ([drivers](../../drivers/README.md)) |
| `hwclock`, `rtcwake`, `devmem`, `gpiodetect`, `gpiofind`, `gpioget`, `gpioinfo`, `gpioset`, `i2cdetect`, `i2cdump`, `i2cget`, `i2cset`, `i2ctransfer`, `mix`, `microcom`, `openvt`, `chvt`, `deallocvt`, `watchdog`, `acpi`, `lsusb`, `lspci`, `ucsicontrol` | Open Linux's device files or read `/sys`; a device belongs to its driver, `lsdev` lists them and `battery` reports the battery |
| `blockdev`, `blkdiscard`, `losetup`, `freeramdisk`, `fsfreeze`, `partprobe`, `eject`, `fdisk`, `fsck`, `nbd-client`, `makedevs`, `mknod`, `mkfifo` | Act on block devices through Linux's ioctls or its kernel, or make device nodes and FIFOs; programs reach disks only through the volumes the namespace mounts, and no file system makes special files |
| `mkswap`, `swapon`, `swapoff` | Linux's swap; memory is compressed rather than swapped ([compression.md](../../kernel/memory/compression.md)) |
| `link` | Makes a hard link, which no file system supports |
| `chattr`, `lsattr`, `setfattr`, `getfattr`, `chcon` | Inode flags, extended attributes and SELinux contexts, which no file system stores |
| `inotifyd` | Reports Linux's inotify events by kind; a [directory watch](../../services/files.md#watching-directories) reports which names changed, not how |
| `readahead` | Linux's `readahead()`; a file's pages are read when its mapping is touched |
| `iconv` | The C library has no `iconv()` |
| `ipcs`, `ipcrm` | System V IPC, which the C library does not implement |
| `strace` | Linux's `ptrace()`; `DESKTOP_TRACE_MESSAGES` traces a program's messages ([trace.md](../../library/trace.md)) |
| `crond`, `crontab`, `bootchartd` | `crond` runs each job with `/bin/sh` in a vforked child; upstream builds the other two only with fork |
| `sh`, `toysh`, `bash` and toysh's builtins (`cd`, `export`, `[[` and the rest) | toysh, which upstream lists as unfinished, runs pipelines and subshells in vforked children; [zsh](../zsh/README.md) is the shell |
| `gitclone`, `gitinit`, `gitremote`, `gitfetch`, `gitcheckout` | Upstream's prototype, which fetches only toybox's own repository, over HTTPS |
| `less` | Absent from the pinned Toybox source |

## Starting children

There is no `fork`, so the port starts children with `posix_spawn`
([the C library](../../library/README.md#the-c-library)). Upstream creates nearly every child in
`xpopen_setup()` in `lib/xwrap.c`, which forks, rearranges standard input and output, and execs.
[portability.c](portability.c) replaces it with the same descriptor changes as spawn file
actions. `xargs` vforks itself, so its child setup is rewritten into a call to the same function.
`env` with a command would replace itself with it, so it is rewritten to start the command as a
child with the environment it built, wait for it and exit with its status. As upstream's does, it
exits with 127 when the command is not found and 126 when it cannot be started for another
reason. `nice` and `nohup` would replace themselves with their command too, `time` would exec in
a vforked child and `setsid` would make a session, forking first if it had to, and exec; each is
rewritten the same way as `env`, though `setsid` waits only with `-w`. `netcat` serving a command
forks for each connection under `-L` and execs; it starts the command as a child with the
connection as its standard streams instead, waiting for it under `-l`. `timeout` puts its child in
its own process group from a callback, which is dropped, since a process is its own group here.
`find -exec` (through `xrun()`), `xargs`, `env`, `nice`, `nohup`, `time`, `timeout`, `setsid`,
`watch`, `netcat`, `man`'s decompressor, `tar`'s compressors and the restarts of `tar`, `cpio -p`
and `sntp -d` are the built commands that start children.

- A name without a slash that is a toybox command starts the toybox binary with that name as
  `argv[0]`, as upstream runs a builtin in its forked child. Any other name is resolved by the
  Loader: a bare name as it [resolves one](../../library/loader.md#application-bundles), or a
  path. `PATH` is not searched, including by
  `env`, whose upstream searches it itself.
- The child starts in this process's working directory, which `posix_spawn` passes on, so
  `find -execdir` runs its command where it changed to.
- A child that cannot be started reports `exec NAME` on standard error and counts as one that
  exited with 127.
- `xargs` and `find -exec +` size command lines from `sysconf(_SC_ARG_MAX)`, which is 32 KB
  because the arguments and environment travel to the Loader in one message.
- A command that restarts itself in a child (`xpopen_setup()` with no `argv`) runs the toybox
  binary again with the same arguments and the high bit of the first byte of `argv[0]` set, as
  upstream's build for systems without fork does with `CONFIG_TOYBOX_FORCE_NOMMU`. `main()`
  clears the bit and leaves `toys.stacktop` null, which is how the command knows it is the child.
  The child is given the same descriptors and working directory as any other.
- An `xpopen_setup()` callback runs code in the child before it starts its command, which needs a
  copy of the running process. It is refused with an error; no built command passes one.
- A child is given the standard streams its parent was given, and pipe and pseudoterminal ends,
  files, devices such as `/dev/null` and local sockets, as they are. Anything else on descriptors
  0 to 2, such as a network connection, is served to it by the parent
  ([the C library](../../library/README.md#the-c-library)), so it ends when the parent does.

## Compatibility code

- `include/` supplies headers unavailable in the POSIX-only mlibc configuration, and three the C
  library does not have at all: `arpa/telnet.h`'s protocol codes, `linux/tty.h`'s count of line
  disciplines and `sys/timex.h`'s clock adjustment.
- `desktop.h` is force-included before upstream portability checks and defines the
  local `statfs` compatibility structure.
- `portability.c` replaces upstream platform-specific portability code, and `xpopen_setup()`;
  its `spawn_command()` resolves and starts every child, and its `xnotify` functions follow files
  for `tail -f`.
- [toybox-port.py](../../tools/toybox-port.py) compiles `lib/xwrap.c` without its
  `xpopen_setup()`, and `env.c`, `netcat.c`, `nice.c`, `nohup.c`, `setsid.c`, `time.c`,
  `timeout.c` and `xargs.c` with their child setup replaced, from rewritten copies that `--rewritten`
  lists. `taskset.c`, which also holds `nproc`, has its Linux system calls replaced, and
  `getconf.c` defines the names it lists that the C library does not, as upstream does for macOS.
  Each replacement must find its text exactly once, so an upstream change fails the build.
- Two rewrites fix upstream bugs. `tar`, reading a compressed archive from standard input that it
  cannot seek back in, moves the decompressor's input pipe onto descriptor zero, which was the
  archive's, and so passes on only the first 512 bytes; the rewrite moves the archive's descriptor
  first. `hexdump` prints a short last line only for a file named last, so not from standard
  input. Upstream's tests use inputs too small or too plain to show either.
- `describe.h` and `describe.cpp` make `ls`'s table, which a rewrite of `ls.c` fills in.
- `watch.h` and `watch.cpp` follow paths with `vfs::PathWatch` for `tail -f`.
- `compat.c` implements the required `statfs`, `fstatfs` and terminal-speed wrappers, and an
  `adjtimex()` that fails with `ENOSYS`.

Keep upstream's `-funsigned-char` and `-fno-strict-aliasing` flags. Byte comparisons
in UTF-8 and file-type code depend on unsigned char behavior.

The system supports descriptor-relative traversal (`openat`, `fstatat`), opening
directories, nonzero inode/device identities, modification times and readiness
queries. `utimensat` stores modification time at the format's precision; access time
is not stored. FAT timestamps are interpreted as UTC because the volume has no zone.
`umask` applies to what `open` and `mkdir` make, and `chmod` keeps what the file system can
([permissions](../../services/files.md#permissions)).

The working directory is file-library state initialized from `PWD`; launchers pass
`getcwd()` to children in that variable. `getcwd()` reports it with symbolic links
resolved, so in `/Home` it is the home directory's path on its volume. `/dev/null` and `/dev/urandom` are names in
the [device file system](../../services/files.md#devices). `/dev/tty` and `/dev/console`
are local aliases for an inherited terminal stream, not entries there.
They let a pager read keys even when stdin is a pipe. Without a terminal, opening
those aliases returns `ENXIO`.

`mktemp` and `pwgen` use `getentropy`, which reads the kernel's generator
([random.md](../../kernel/random.md)). The pinned `shuf` implementation seeds from
time. User and group IDs are reported as zero, and the C library's
[user database](../../library/README.md#the-c-library) names that one user for the
[user volume](../../services/storage.md#the-user-name).

See [files.md](../../services/files.md), [terminal.md](../../services/terminal.md)
and [stats.md](../../services/stats.md) for the underlying contracts.
