# toybox port

DesktopOS builds toybox 0.8.14 as `/Desktop/Apps/toybox`, one multicall binary holding every
command it is configured with. The generated headers, the source list and the shell aliases all
come from `tools/toybox-port.py`, so the target build needs neither `make` nor a runnable
target-side build tool.

toybox is 0BSD, which is why it is here rather than GNU coreutils or busybox.

## What it does

The set is **the commands that only read**, listed in `miniconfig`:

```
basename cal cat cksum cmp comm count crc32 cut date dirname du egrep env expand
factor fgrep file find fmt fold grep head help id logname ls md5sum nl od paste
printenv printf pwd readlink realpath rev sed seq sha1sum sha224sum sha256sum
sha384sum sha512sum sleep sort stat strings tac tail test tr true tty uname uniq
wc which whoami xxd yes
```

`sed` works but not `sed -i`; `find` has no `-exec` or `-delete`; `tail` has no `-f`.

## What it does not, and why

The file system is read-only -- `library/base-files/files.cpp` refuses any non-`O_RDONLY` open with
`EROFS`, and writing is phase 9 of `services/files.md`, designed but unbuilt. There are no pipes
(`Sysdeps<Pipe>` is `ENOSYS`), no signals at all, and no `fork` or `exec`.

So these are left out of the build rather than built and left to fail:

| Missing | Waiting on |
|---|---|
| `cp` `mv` `rm` `mkdir` `rmdir` `touch` `ln` `dd` `tee` `truncate` `split` `mktemp` `install` | writing |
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
read by an interactive zsh through `GLOBAL_ZSHRC`; `zsh -f -c` in the tests does not see it.

Names zsh already has as builtins (`echo`, `printf`, `test`, `pwd`, `true`, `false`, `which`, …)
are deliberately left alone: a function of that name would replace the shell's own.

Anything that is not a shell -- the Loader, the test suite -- reaches a command as
`toybox <command>`. Making `Loader.launch` resolve a command name to an image plus an `argv[0]` is
the change that would remove the difference, and nothing here depends on it not happening.

## What the port had to add to the system

Four things, all of them gaps a coreutils suite is simply the first program to fall into:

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
  `st_mtim` through `DirectoryEntry`, `File.map` and `FileInformation`.
- **`umask`.** Process state and nothing more -- nothing can create a file for it to apply to. It is
  held rather than refused because toybox's `main.c` calls `umask(0)` and puts it back for *every*
  command, and answering `ENOSYS` logged two warnings per command about a question the C library
  could perfectly well have remembered.

**Directories still have no modification time.** A directory's is in the entry its *parent* holds,
and a walk reaches one through `Directory.openDirectory` rather than through a listing, so there is
nowhere to read it from. `Directory` would need an `info()` method.

**There are no owners and no inode numbers.** `getuid()` is 0, there is no `/etc/passwd` for
`getpwuid()` to read, and `st_uid`/`st_gid`/`st_ino` stay zero. `ls -l` prints numeric ids.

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
