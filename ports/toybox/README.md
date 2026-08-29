# toybox port

DesktopOS builds toybox 0.8.14 as `/Desktop/Apps/toybox`, one multicall binary holding every
command it is configured with. The generated headers, the source list and the shell aliases all
come from `tools/toybox-port.py`, so the target build needs neither `make` nor a runnable
target-side build tool.

toybox is 0BSD, which is why it is here rather than GNU coreutils or busybox.

## What it does

The set is **what the system underneath can carry**, listed in `miniconfig`:

```
basename cal cat cksum cmp comm count crc32 cut date dirname du egrep env expand
factor fgrep file find fmt fold grep head help id logname ls md5sum mkdir nl od
paste printenv printf pwd readlink realpath rev rm rmdir sed seq sha1sum
sha224sum sha256sum sha384sum sha512sum sleep sort stat strings tac tail tee test
tr true truncate tty uname uniq wc which whoami xxd yes
```

`sed` works but not `sed -i`; `find` has no `-exec` or `-delete`; `tail` has no `-f`.

## What it does not, and why

Volumes under `/Volumes` can be written to, so the commands that change what is there are built.
`/Desktop` is the system's own install and is mounted read-only, so they refuse there -- which is
what a read-only mount is supposed to do rather than a gap. There are no pipes
(`Sysdeps<Pipe>` is `ENOSYS`), no signals at all, and no `fork` or `exec`.

So these are left out of the build rather than built and left to fail:

| Missing | Waiting on |
|---|---|
| `cp` `mv` `install` | extended attributes: upstream's `toys/posix/cp.c` reaches for `xattr_flist` and friends unconditionally, and this system has none |
| `touch` | `utimensat`: a record's write time is set by writing to it, and there is no call that sets one on its own |
| `ln` | hard links, which FAT does not have |
| `dd` `split` | nothing in particular; they were never in the read-only set and have not been tried |
| `xargs` `timeout` `nohup` `time` `find -exec` | `fork`/`exec`/`wait`, over `Loader.launch` |
| `kill` `killall` `trap` | signal delivery, which the kernel has none of |
| `ps` `top` `free` `mount` `df` `uptime` `w` | `/proc`, `statfs`, and a process list |
| `ln -s` `readlink` of a real link | symlinks, which FAT cannot carry |
| `more` `less` `vi` `hexedit` `watch` | a real termios; `Tcsetattr` discards what it is given |
| `mktemp` `shuf` `pwgen` | `getentropy`, which needs a `GetEntropy` sysdep over `drivers/entropy.capnp` |

## How the commands get their names

FAT has no symlinks, so `/Desktop/Apps/ls` cannot be a link to `toybox`. Instead
`tools/toybox-port.py` writes a `zshrc` defining one shell function per command --
`ls() { toybox ls "$@"; }` -- generated from the same resolved configuration as the binary, so it
cannot name a command that is not in there. It is shipped to `/Desktop/Configuration/zshrc` and
read by an interactive zsh through `GLOBAL_ZSHRC`.

**An interactive shell must not be started with `-f`.** That is `NO_RCS`, and it skips every startup
file including the global one -- which leaves every command reachable only as `toybox <command>`.
`zsh -f -c` in the scripted tests is deliberate and does not see the file; `useZsh` sources it by
hand instead, so that what is checked is the file rather than how it is reached.

Names zsh already has as builtins (`echo`, `printf`, `test`, `pwd`, `true`, `false`, `which`, …)
are deliberately left alone: a function of that name would replace the shell's own.

Anything that is not a shell -- the Loader, the test suite -- reaches a command as
`toybox <command>`. Making `Loader.launch` resolve a command name to an image plus an `argv[0]` is
the change that would remove the difference, and nothing here depends on it not happening.

## The working directory a command starts in

There is no kernel record of a working directory -- it is a string the file library keeps -- so a
child cannot be handed one the way it is handed a stream. What it inherits is its environment, and
`PWD` is where a shell has always put the answer: `ports/zsh/launcher.cpp` writes `getcwd()` into
the child's `PWD`, and the constructor of `Files` in `library/base-files/files.cpp` reads it back.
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
