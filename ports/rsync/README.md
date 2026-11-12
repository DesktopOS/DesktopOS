# rsync port

DesktopOS installs `/Desktop/Apps/rsync`, client and server, in test and production images on
both architectures. It is [openrsync](https://github.com/kristapsdz/openrsync), the ISC-licensed
implementation of the rsync protocol, from the unmodified submodule in `external/openrsync`, at
its main branch of 2026-07-29 (`8235c68`). It speaks protocol 27, which upstream says works with any rsync
that supports it, and accepts openrsync's subset of rsync's options, which `rsync` with no
arguments lists.

```sh
rsync -av /Home/Documents/ /Volumes/Stick/Documents/
rsync -av user@example.com:photos/ /Home/Photos/
rsync -av --no-perms /Home/Projects/ user@example.com:backup/projects/
```

A remote host needs an rsync on its `PATH`, or `--rsync-path`. rsync starts `ssh` by its bare
name, which the Loader resolves to `/Desktop/Apps/ssh` ([OpenSSH](../openssh/README.md)); `-e`
names another remote shell, split at spaces. A local transfer starts `rsync --server` the same
way, so its server is always this one.

It is openrsync rather than rsync itself because rsync's receiving side forks into two
processes, the generator and the receiver, which share the file list and I/O state the fork
copies and end with `kill(SIGUSR2)` to each other. DesktopOS has neither `fork` nor signals
between processes. openrsync runs both halves in one process with an event loop, and forks only
to start the remote shell or a local server.

## What it may use

Its manifest, [rsync.json](rsync.json), declares `network:internet` and `network:local`, for
rsync:// servers and the ssh it starts, and `keys:ssh`, so that ssh can sign with the person's
keys through the [key agent](../../services/keys.md), as scp and sftp do. What rsync starts is
bounded by what rsync has ([declared use](../../library/loader.md#declared-use)).

## How it is built

[rsync-port.py](../../tools/rsync-port.py) reads the sources from upstream's `Makefile` (`OBJS`
and `main.o`) when Meson configures, and at build time writes `config.h` and four upstream files
with changes. [meson.build](meson.build) compiles them as the `rsync` program and links zlib.

**`config.h`** is what upstream's own configure writes, run with every test answered by
[configure.local](configure.local), upstream's mechanism for overriding its tests, rather than
by compiling the test: the tests link against the C library, which this build makes later.
`make`, which configure asks for the default compiler, is the only tool it runs. The answers are
what the tests found against the [SDK](../../library/sdk.md). A test upstream adds or drops
fails the build until `configure.local` answers exactly the tests configure runs. For each
feature answered 0, `config.h` declares upstream's replacement, which `compats.c` defines.

**Headers** the C library lacks are in [include](include): `<fts.h>` includes `config.h`, which
declares upstream's fts, since `strmode.c` includes `extern.h`, which names `FTSENT`, without
`config.h`; `<resolv.h>` and `<arpa/nameser.h>` are empty, since nothing compiled uses them.

**Rewrites.** Each replacement checks that the text it replaces is there exactly once, so an
upstream change fails the build rather than quietly dropping a change:

- `main.c` starts the remote shell, or for a local transfer the server, with
  `desktop_spawn_server` in [desktop.c](desktop.c) in place of `fork`. It gives the child its end
  of upstream's socket pair as its standard input and output with `posix_spawnp`, and the child
  reads, writes and polls that socket itself
  ([spawn.h](../../user-include/base/spawn.h)). Upstream's child branch is never taken.
- `flist.c` sends each mode with the umask applied (`desktop_sent_mode`), since `stat` reports
  0777 for anything writable (see [Limitations](#limitations)). It also reads a true return
  from `hash_file_by_path()` as success, which upstream took for failure, an upstream bug that
  failed every file of a directory sent with `--checksum` with `hash_file_by_path: Success`.
- `blocks.c` rolls the fast checksum over `signed char`, as `hash_fast()` computes it, an
  upstream bug: plain `char` is unsigned on AArch64, where no block was found away from its old
  offset, so everything after the first change in a file was sent whole.
- `uploader.c` acknowledges received files only where writes are multiplexed, an upstream bug:
  the acknowledgements are tagged messages, which a client receiving files cannot send, so every
  pull through a remote shell ended in an assertion (exit 134) after writing the files.

## Limitations

- **Modes and owners.** DesktopOS files have no permission bits or owners
  ([the C library](../../library/README.md#the-c-library)): each reports as one anyone may read
  and run, and write unless it is read-only. So `-a` (or `-p`) sends 0755 for every file and
  directory, which marks regular files executable on the other side; `--no-perms` leaves new
  files to the receiver's defaults. Received modes, owners and groups (`-p`, `-o`, `-g`) change
  nothing here.
- **Modification times.** A write into pages of a file that were written since the volume last
  wrote them back does not change the file's modification time. A file changed in place without
  changing its size can then look unchanged to rsync's quick check, size and time, and be
  skipped. `-c` (compare checksums) or `-I` (ignore times) finds it. Times are kept to the
  second.
- **Not in openrsync:** a daemon (`--daemon`; rsync:// is client only), `--remove-source-files`,
  `--chmod`, ACLs and extended attributes. Hard links (`-H`) and device files (`-D`) have nothing
  to become on DesktopOS, which has neither; neither has been tried.
- **Ctrl-C** ends rsync without its cleanup, which can leave a temporary file behind, and cannot
  end the server or ssh it started, since `kill()` reaches only its own process. Not tried.
- **Other implementations.** The suite tests Apple's openrsync, the Mac's `/usr/bin/rsync`, as
  the server. rsync 3.x as the other side, an rsync:// server that answers, transfers larger than
  32 MiB and long transfers have not been tried.

## Validation

```sh
tools/run.py test aarch64 --headless --tests useNamespace,useRsync
```

`useRsync` in [testsuite.cpp](../../apps/testsuite/testsuite.cpp) works on the data volume,
which `useNamespace` finds. It copies a directory locally, then copies it again with
`--no-whole-file` (a local copy otherwise sends whole files, as rsync's does) after bytes are
inserted near the start of a file, and checks most of that file was matched rather than sent,
then copies with `--checksum`. With the SSH fixture
`tools/run.py` serves (see [OpenSSH](../openssh/README.md#validation)) and an rsync on the host,
it pushes the directory to the host through ssh and pulls it back.

## License

The notices of every file rsync is built from, collected into `/Desktop/Licenses/openrsync`
([licenses.md](../../licenses.md)).
