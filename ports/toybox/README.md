# Toybox port

Toybox is installed as `/Desktop/Apps/toybox`, with symlinks for enabled commands.
It dispatches using `argv[0]`; `toybox <command>` also works. Upstream source is a
pinned submodule under `external`, licensed under 0BSD.

[miniconfig](miniconfig) selects commands. [toybox-port.py](../../tools/toybox-port.py)
uses upstream `scripts/kconfig.c` to resolve the configuration and emits source lists,
headers and command names. Meson uses that same command list to create symlinks in
the desktopfs system image. Shell builtins can shadow those names; an absolute path
selects the installed command.

## Supported behavior

The port includes text processing, checksums, file inspection and mutation, archives
and compression, simple editors and pagers. Consult the miniconfig for the complete list
rather than maintaining a second list here.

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
([files.md](../../services/files.md#writes-and-durability)).

`tail -f` follows each regular file with a
[directory watch](../../services/files.md#watching-directories) on its resolved path (see
[portability.c](portability.c) and [watch.cpp](watch.cpp)). An append is printed once its
directory reports it, which is when the writer closes or syncs the file, or within about five
seconds while the writer keeps it open and unsynced. A pipe or terminal is not followed, as POSIX
has `-f` ignore a pipe on standard input; with nothing to follow, `tail -f` ends after printing the
tail. A file renamed away is no longer followed. `tail -F` reopens files by polling, as upstream's
does. The suite's `sharesFiles` follows a file through an append, and `useZsh` runs `sed -i` and
`find -delete`.

Writable volumes support file and directory creation, recursive copying, renaming
and moving within a volume, copy/remove moves between volumes and modification-time
preservation.
`/Desktop` is sealed and mounted read-only. Ownership and permission changes are
accepted but not stored. Attribute lists are empty; attribute get/set returns
`ENOTSUP`. `ln -s` makes symbolic links on desktopfs volumes and `/tmp`, and fails
with `EPERM` on FAT ([files.md](../../services/files.md#symbolic-links)). Hard links
(`ln` without `-s`) and special files are unsupported.

| Excluded commands | Reason |
|---|---|
| `timeout` | Sets its child up through a callback in the child (`xpopen_setup()`), which needs a copy of the running process |
| `renice` | Changes the niceness of process IDs typed at a shell, which name processes it cannot reach ([niceness](../../kernel/scheduling.md#niceness)), as for `kill` |
| `kill`, `killall` | `kill` reaches only the caller's own children ([attention](../../kernel/attention.md#the-c-library)), so a process ID typed at a shell names nothing it can signal |
| `flock` | Locks a descriptor number its shell opened, and a descriptor on a file never reaches a child, so the lock would be the command's own and end with it ([whole-file locks](../../services/files.md#whole-file-locks)) |
| `nohup` | Replaces itself with the command, and there is no `exec` |
| `ps`, `free`, `uptime`, `top`, `mount`, `df` | First-party implementations in `apps/stats` |
| `w` | No login-session model |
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
reason. `nice` would replace itself with its command too, and `time` would exec in a vforked
child; both are rewritten the same way as `env`. `find -exec` (through `xrun()`), `xargs`, `env`,
`nice`, `time`, `watch`, `tar`'s compressors and the restarts of `tar` and `cpio -p` are the
built commands that start children.

- A name without a slash that is a toybox command starts the toybox binary with that name as
  `argv[0]`, as upstream runs a builtin in its forked child. Any other name is resolved by the
  Loader: a bare name within `/Desktop/Apps`, or a path. `PATH` is not searched, including by
  `env`, whose upstream searches it itself.
- The child starts in this process's working directory, which `posix_spawn` passes on, so
  `find -execdir` runs its command where it changed to.
- A child that cannot be started reports `exec NAME` on standard error and counts as one that
  exited with 127.
- `xargs` and `find -exec +` size command lines from `sysconf(_SC_ARG_MAX)`, which is 32 KiB
  because the arguments and environment travel to the Loader in one message.
- A command that restarts itself in a child (`xpopen_setup()` with no `argv`) runs the toybox
  binary again with the same arguments and the high bit of the first byte of `argv[0]` set, as
  upstream's build for systems without fork does with `CONFIG_TOYBOX_FORCE_NOMMU`. `main()`
  clears the bit and leaves `toys.stacktop` null, which is how the command knows it is the child.
  The child is given the same descriptors and working directory as any other.
- An `xpopen_setup()` callback runs code in the child before it starts its command, which needs a
  copy of the running process. It is refused with an error; no built command passes one.

## Compatibility code

- `include/` supplies headers unavailable in the POSIX-only mlibc configuration.
- `desktop.h` is force-included before upstream portability checks and defines the
  local `statfs` compatibility structure.
- `portability.c` replaces upstream platform-specific portability code, and `xpopen_setup()`;
  its `spawn_command()` resolves and starts every child, and its `xnotify` functions follow files
  for `tail -f`.
- [toybox-port.py](../../tools/toybox-port.py) compiles `lib/xwrap.c` without its
  `xpopen_setup()`, and `env.c`, `nice.c`, `time.c` and `xargs.c` with their child setup
  replaced, from rewritten copies. Each replacement must find its text exactly once, so an
  upstream change fails the build.
- `tar.c` is rewritten too, for an upstream bug: reading a compressed archive from standard input
  that it cannot seek back in, it moves the decompressor's input pipe onto descriptor zero, which
  was the archive's, and so passes on only the first 512 bytes. The rewrite moves the archive's
  descriptor first. Upstream's tests use archives smaller than that.
- `watch.h` and `watch.cpp` follow paths with `vfs::PathWatch` for `tail -f`.
- `compat.c` implements the required `statfs`, `fstatfs` and terminal-speed wrappers.

Keep upstream's `-funsigned-char` and `-fno-strict-aliasing` flags. Byte comparisons
in UTF-8 and file-type code depend on unsigned char behavior.

The system supports descriptor-relative traversal (`openat`, `fstatat`), opening
directories, nonzero inode/device identities, modification times and readiness
queries. `utimensat` stores modification time at the format's precision; access time
is not stored. FAT timestamps are interpreted as UTC because the volume has no zone.
`umask` is remembered as process state but is not an enforced filesystem policy.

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
[user database](../../library/README.md#the-c-library) names that one user `user`.

See [files.md](../../services/files.md), [terminal.md](../../services/terminal.md)
and [stats.md](../../services/stats.md) for the underlying contracts.
