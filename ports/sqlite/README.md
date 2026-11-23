# SQLite port

DesktopOS builds [SQLite 3.54.1](https://sqlite.org/releaselog/3_54_1.html) from the
unmodified submodule in `external/sqlite`, into `/Desktop/Libraries/libsqlite3.so` and
the `/Desktop/Tools/sqlite3` shell, in test and production images on both
architectures. Python's `sqlite3` module links the same library. Initialize the
submodule with:

```sh
git submodule update --init --depth 1 external/sqlite
```

```sh
sqlite3 /Home/notes.db "CREATE TABLE notes(body TEXT); INSERT INTO notes VALUES ('hello');"
sqlite3 /Home/notes.db
python -c "import sqlite3; print(sqlite3.sqlite_version)"
```

The shell has no line editing: it is built without readline, editline or linenoise,
none of which the system has, so it reads lines as the terminal delivers them.

## Configuration

[meson.build](meson.build) lists the options in place of what upstream's configure would
decide:

- **The C library's functions**: `pread`/`pwrite`, `lstat`/`readlink` for resolving
  symbolic links in database names, the reentrant time conversions and `isnan`.
  `nanosleep`, which SQLite uses by default, sleeps for the busy handler. `fsync`
  serves for `fdatasync`, as upstream defaults. `posix_fallocate` preallocates a
  database's growth when a connection sets `SQLITE_FCNTL_CHUNK_SIZE`.
- **Features**: threads (`SQLITE_THREADSAFE=1`), FTS4 and FTS5, R*Tree, the math
  functions, column metadata, and the `dbstat`, `sqlite_dbpage` and `bytecode`
  tables, the second of which the shell's `.recover` reads. JSON is in by default.
- **The shell** links `libsqlite3.so` rather than compiling the amalgamation in, and
  links `libz.so` for `.archive` and the `zipfile` table.

The library exports only what upstream marks `SQLITE_API`.

## Files and locking

SQLite's `unix` VFS runs unchanged over the C library. It needs two things from
the file systems, both described in [files.md](../../services/files.md):

- **Byte-range locks** for its lock states, `F_SETLK` on the database, its journal
  and in WAL mode the `-shm` file; see
  [byte-range locks](../../services/files.md#byte-range-locks). The owner of a lock is
  the process, as SQLite expects, so two connections in one process share one
  owner and SQLite's own bookkeeping keeps them apart.
- **One length for every descriptor**, so a connection sees the database grow when
  another commits; see [libc descriptors](../../services/files.md#libc-descriptors-and-concurrency).
  The pages are shared, so their contents are coherent already.

WAL mode's index is a `MAP_SHARED` mapping of the `-shm` file beside the database,
which every process maps from the file's one pageset. That file is an ordinary file
on the volume, so its pages are written back like any other's. `PRAGMA
locking_mode=EXCLUSIVE` keeps the index in memory instead.

Durability is what `fsync` gives: [`File.flush`](../../services/files.md#writes-and-durability)
writes the file's pages, commits the volume and waits for the device. Databases on
`/tmp` live in memory and are gone at restart. The system volume is read-only, so a
database there opens read-only.

## Build integration

[sqlite-port.py](../../tools/sqlite-port.py) runs upstream's configure-free
`Makefile.linux-generic`, which includes `main.mk`, with the build machine's compiler and
`make`. Upstream's rules build their host tools (`jimsh` from `autosetup/jimsh0.c`, so
no Tcl is needed, `lemon` and `mkkeywordhash`) and generate `sqlite3.c`, `sqlite3.h`,
`sqlite3ext.h` and `shell.c` in the build directory. A submodule bump changes
`manifest.uuid`, which is what reruns the generation.
[library/sqlite](../../library/sqlite/meson.build) links `libsqlite3.so`. The
[SDK](../../library/sdk.md) exports `sqlite3.h` and `sqlite3ext.h` and the `sqlite3`
pkg-config package.

## Validation

```sh
tools/run.py test aarch64 --headless
```

`useSqlite` in [testsuite.cpp](../../apps/testsuite/testsuite.cpp) runs the shell, with
a database on the data volume and the built-in features, and Python's module. Then
[sqlite.cpp](../../apps/testsuite/sqlite.cpp), on the data volume and in `/tmp`, in
rollback-journal and WAL modes, opens one database through two connections in the
suite and through child processes: a second writer is refused with `SQLITE_BUSY`,
readers see each commit, a child that exits partway through a transaction leaves
nothing of it, and the database passes `PRAGMA integrity_check`. Upstream's Tcl test
suite is not run.

## License

SQLite is in the public domain; its [LICENSE.md](../../external/sqlite/LICENSE.md) is
installed as `/Desktop/Licenses/sqlite`.
