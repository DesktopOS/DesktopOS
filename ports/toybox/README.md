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

The port includes text processing, checksums, file inspection and mutation, simple
editors and pagers. Consult the miniconfig for the complete list rather than maintaining
a second list here. Notable restrictions include no `sed -i`, `find -exec`,
`find -delete` or `tail -f`.

Writable volumes support file and directory creation, recursive copying,
same-directory renaming, copy/remove moves and modification-time preservation.
`/Desktop` is sealed and mounted read-only. Ownership and permission changes are
accepted but not stored. Attribute lists are empty; attribute get/set returns
`ENOTSUP`. `ln -s` makes symbolic links on desktopfs volumes and `/tmp`, and fails
with `EPERM` on FAT ([files.md](../../services/files.md#symbolic-links)). Hard links
(`ln` without `-s`) and special files are unsupported.

| Excluded commands | Reason |
|---|---|
| `xargs`, `timeout`, `nohup`, `time`, `watch`, `find -exec` | Upstream process paths require unsupported fork/exec or signal behavior |
| `kill`, `killall` | No general POSIX signal delivery |
| `ps`, `free`, `uptime`, `top`, `mount`, `df` | First-party implementations in `apps/stats` |
| `w` | No login-session model |
| `less` | Absent from the pinned Toybox source |

Local pipes, stream readiness and Loader-based child launch exist in DesktopOS;
they do not make Toybox's unadapted Unix process paths usable.

## Compatibility code

- `include/` supplies headers unavailable in the POSIX-only mlibc configuration.
- `desktop.h` is force-included before upstream portability checks and defines the
  local `statfs` compatibility structure.
- `portability.c` replaces upstream platform-specific portability code.
- `compat.c` implements the required `statfs`, `fstatfs` and terminal-speed wrappers.

Keep upstream's `-funsigned-char` and `-fno-strict-aliasing` flags. Byte comparisons
in UTF-8 and file-type code depend on unsigned char behavior.

The system supports descriptor-relative traversal (`openat`, `fstatat`), opening
directories, nonzero inode/device identities, modification times and readiness
queries. `utimensat` stores modification time at the format's precision; access time
is not stored. FAT timestamps are interpreted as UTC because the volume has no zone.
`umask` is remembered as process state but is not an enforced filesystem policy.

The working directory is file-library state initialized from `PWD`; launchers pass
`getcwd()` to children in that variable. `/dev/null` and `/dev/urandom` are names in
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
