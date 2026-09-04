# toybox port

DesktopOS builds toybox 0.8.14 as `/Desktop/Apps/toybox`, one multicall binary holding every
command it is configured with. The generated headers, the source list and the names it is
installed under all come from `tools/toybox-port.py`, so the target build needs neither `make` nor a
runnable target-side build tool.

toybox is 0BSD, which is why it is here rather than GNU coreutils or busybox.

## What it does

The set is **what the system underneath can carry**, listed in `miniconfig`:

```
: [ basename cal cat cksum cmp comm count cp crc32 cut date dd dirname du echo
egrep env expand factor false fgrep file find fmt fold grep head help hexedit id
install logname ls md5sum mkdir mktemp more mv nl od paste printenv printf pwd
pwgen readlink realpath rev rm rmdir sed seq sha1sum sha224sum sha256sum sha384sum
sha512sum shuf sleep sort split stat strings tac tail tee test touch tr true
truncate tty uname uniq vi wc which whoami xxd yes
```

`sed` works but not `sed -i`; `find` has no `-exec` or `-delete`; `tail` has no `-f`.

The file commands expose the filesystem subset DesktopOS actually stores. Ordinary and recursive
copies, same-directory and copy/remove moves, file and directory installation, and timestamp
preservation work. Modes and ownership are accepted but are not stored. Extended-attribute lists
are empty, while attempts to get or set an attribute report `ENOTSUP`; hard-link, symlink-creation
and special-file options remain unavailable.

## What it does not, and why

Volumes under `/Volumes` can be written to, so the commands that change what is there are built.
`/Desktop` is the system's own install and is mounted read-only, so they refuse there -- which is
what a read-only mount is supposed to do rather than a gap. There are no pipes
(`Sysdeps<Pipe>` is `ENOSYS`), no signals at all, and no `fork` or `exec`.

So these are left out of the build rather than built and left to fail:

| Missing | Waiting on |
|---|---|
| `ln` | hard links, which FAT does not have |
| `xargs` `timeout` `nohup` `time` `find -exec` | `fork`/`exec`/`wait`, over `Loader.launch` |
| `kill` `killall` `trap` | signal delivery, which the kernel has none of |
| `ps` `free` `uptime` | nothing -- these are first party, in `apps/stats`. See `services/stats.md` |
| `top` `mount` `df` | nothing -- first party, in `apps/stats`, and `statfs()` is now built on `statvfs()` so the two agree |
| `w` | no notion of a logged-in user |
| `ln -s` | creating one, which no file system message does yet |
| `watch` | launching and waiting for a command repeatedly still needs fork/exec/wait, pipes, signals and polling beyond regular files and process streams |
| `less` | Toybox 0.8.14 has no `less` source to enable |

`mktemp` and `pwgen` draw through `getentropy` from the first entropy device. The pinned Toybox
`shuf` implementation seeds itself from time instead; that is upstream 0.8.14 behavior rather than
a claim that it uses the entropy interface.

## How the commands get their names

The way upstream intends: `/Desktop/Apps` holds the one binary and a symbolic link to it per
command, so `/Desktop/Apps/ls` is a link naming `toybox`. Three things meet there and none of them
knows the command list -- the shell finds the name on `PATH`, the Loader walks through the link to
the image, and the image reads the name it was entered under out of `argv[0]` and dispatches on it.

`tools/toybox-port.py --commands` prints the names, from the same resolved configuration the binary
is built from, and `meson.build` turns each into a `--symlink` for `tools/mkdesktopfs.py`. So a link
cannot name a command the binary does not carry.

Names zsh already has as builtins (`echo`, `printf`, `test`, `pwd`, `true`, `false`, `which`, …)
are linked like the rest and shadowed by the shell like they are anywhere else. Reaching one means
`/Desktop/Apps/echo`, and that is the shell's answer rather than something this port decides.

`toybox <command>` still works, and is what anything holding no `PATH` uses. The two are the same
launch: `Loader.launch` takes the name and walks it, so asking it for `ls` is asking it for a link
to the same image that `toybox` names directly.

None of this works on FAT, which has no symlinks. It is desktopfs that the install is on and
desktopfs that carries them -- see `services/storage.md`.

## The working directory a command starts in

There is no kernel record of a working directory -- it is a string the file library keeps -- so a
child cannot be handed one the way it is handed a stream. What it inherits is its environment, and
`PWD` is where a shell has always put the answer: `ports/zsh/launcher.cpp` writes `getcwd()` into
the child's `PWD`, and the constructor of `Files` in `library/base-cpp/files.cpp` reads it back.
A program launched by something that sets nothing starts at the root.

This is why inode numbers mattered before any of it worked. zsh does not trust `$PWD`: it checks it
with `stat()` against `stat(".")` first, and with every inode zero that check passed for `$HOME` as
well, so the shell decided it was in `/` and every command it launched agreed with it.

## What the port had to add to the system

Gaps a coreutils suite is simply the first program to fall into:

- **`Sleep`.** mlibc does not fall back to `ENOSYS` for this one -- `nanosleep()` reaches
  `__ensure(!"Cannot continue without sys_sleep()")` and kills the process. It is a `futexWait` on a
  word nothing wakes.
- **`Openat`, and `stat` against a descriptor.** `lib/dirtree.c` walks a tree by opening each
  directory relative to its parent's descriptor and `fstatat`ing each entry against it, so `find`,
  `ls -R`, `du` and `grep -r` need both. A descriptor now remembers the path it was opened as.
- **`open()` on a directory.** It used to be refused with `EISDIR`, which is neither POSIX nor
  consistent with `openat()`: `ls` reaches a single directory named on the command line through
  `open()` and everything below it through `openat()`. Opening one now succeeds and *reading* it is
  what says `EISDIR`.
- **Modification times.** `stat` reported every file as 1970 because nothing carried a time.
  `fat::Scanner` now decodes the write time and date out of the 32-byte record, and it reaches
  `st_mtim` through `DirectoryEntry`, `File.map` and `FileInformation`. Directories answer through
  `Directory.info`, which exists because a directory's time is in the entry its *parent* holds and
  a walk opens each component by name rather than listing it.
- **Inode numbers.** `st_ino` was zero for everything, which does not read as "unknown" -- it reads
  as *every file is the same file*. zsh works out its own working directory by comparing `stat(".")`
  against `stat($HOME)`, so it decided it was in `$HOME` wherever it actually was, and every command
  it launched inherited that. The file systems already numbered what they held (`filesystem::Inode`,
  a FAT cluster); it just never reached `stat`.
- **Device numbers.** Inodes are only unique within a volume, so the namespace assigns one nonzero
  `st_dev` to its own directories and another to every mount. A client-side walk carries the device
  across the raw filesystem channels below a mount, alongside the inode that filesystem reports.
- **`umask`.** Process state and nothing more -- nothing can create a file for it to apply to. It is
  held rather than refused because toybox's `main.c` calls `umask(0)` and puts it back for *every*
  command, and answering `ENOSYS` logged two warnings per command about a question the C library
  could perfectly well have remembered.
- **`utimensat`.** Paths, descriptor-relative paths and descriptors can set modification time,
  including `UTIME_NOW`, `UTIME_OMIT` and no-follow operation. Formats keep their native whole-
  second precision; access time is not stored.
- **Entropy.** A small installed operations table lets libc ask the RPC layer for bytes from the
  first published entropy device without making libbase depend on RPC. Reads continue until the
  caller's buffer is full and report an honest error when no device exists.
- **Terminal paths and readiness.** `/dev/tty` and `/dev/console` are process-local character
  descriptors for the process's terminal stream rather than entries in a mounted `/dev`. The
  stream they name is whichever of the three the process was built with says it is a terminal, and
  not descriptor zero: `sysctl | more` gives the pager a pipe to read and a terminal to draw on, and
  the keypress that turns the page comes from the second. A process given no terminal at all gets
  `ENXIO`, which is what a pager reads as nobody watching and falls back to `cat` for.
  `poll()` reports regular-file and stream readiness, including the finite checks Toybox uses while
  decoding escape sequences.

**There are no owners.** `getuid()` is 0, there is no `/etc/passwd` for `getpwuid()` to read, and
`st_uid`/`st_gid` stay zero. `ls -l` prints numeric ids.

**FAT keeps local time with no zone**, anywhere on the volume, so what a date is read as is UTC. A
volume written in another zone reads that many hours out; inventing a zone to shift it by would be
wrong in a way that looks right.

## Building it

`ports/toybox/miniconfig` is a miniconfig in upstream's own sense -- what
`scripts/macos_miniconfig` is -- and `tools/toybox-port.py` expands it into a full `.config` with
upstream's own `scripts/kconfig.c`. It is written by hand rather than produced by `make defconfig`
for the reason `ports/zsh/config.h` gives: a probe of what the C library exports would overstate
what the system underneath it implements.

The submodule is never patched. What the port supplies instead:

- `include/` -- headers mlibc does not have and toybox includes unconditionally: `sys/mount.h`,
  `sys/syscall.h`, `pty.h`, `byteswap.h`, `paths.h`. They *add* headers rather than shadow any, which
  is why a stub directory works here and patching `toys.h` is not needed.
- `desktop.h` -- force-included. It includes `<fcntl.h>`, `<sched.h>` and `<sys/resource.h>` *before*
  `lib/portability.h` gets to guess at `O_DIRECT` and friends behind its `#ifndef` guards, and it
  defines the `struct statfs` that `portability.h` declares three functions over on every system and
  only Linux defines.
- `portability.c` -- replaces `lib/portability.c`, which is Linux-or-BSD and whose `#else` is the
  inotify branch.
- `compat.c` -- `statfs()`, `fstatfs()` and `cfsetspeed()`, which are C library surface rather than
  toybox's, and which mlibc does not build in a POSIX-only configuration.

Two compiler flags are correctness rather than taste, both upstream's own: `-funsigned-char`,
without which toybox's comparisons against 128, 206 and 255 throughout its UTF-8 and file-magic code
are always-true or always-false; and `-fno-strict-aliasing`.
