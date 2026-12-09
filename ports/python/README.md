# CPython port

DesktopOS builds CPython as `/Desktop/Tools/python`, with `python3` a link to it, so
`/usr/bin/python3` and `#!/usr/bin/env python3` find it. Its standard library is the directory
`/Desktop/Data/Python` on the sealed system volume, with extension modules in `lib-dynload`
there. The pinned upstream source is in `external/cpython`; configuration and build
generation are local.

Python has no manifest. Like zsh, it runs whatever it is asked to, so it has the authority of
whoever starts it ([bounded launches](../../library/loader.md#bounded-launches)), and the
launcher's Run row opens it in a Terminal as a full-access terminal would run it.

```sh
python -c 'print(1 + 1)'
python script.py
python -m json.tool
```

## Configuration and standard library

[pyconfig.h](pyconfig.h) enables implemented facilities explicitly. Header declarations
and linkable libc symbols do not prove the underlying sysdeps work; some unsupported
mlibc calls trap. Cross-build probes must not substitute host capabilities for
DesktopOS behavior.

[python-port.py](../../tools/python-port.py) reads upstream source lists and module
definitions, generates the built-in module table and freezes startup modules with
upstream's Python freezer. [modules.list](modules.list) selects extension modules and
says which are built into the interpreter and which are objects beside it.

The standard library is laid out as upstream installs it: each module's source, with its
bytecode in `__pycache__` beside it, compiled on the build machine as unchecked-hash
`.pyc` files, which the importer uses without comparing them with the source. Target
bytecode writing is disabled on the sealed install. The build checks the host
interpreter's bytecode magic against the target CPython source and rejects incompatible
versions. Matching version strings alone is insufficient.

`sys.path` names `/Desktop/Data/Python` and its `lib-dynload` directly ([main.c](main.c)),
since a [sandbox profile](../../library/loader.md#sandbox-profiles) can see `/Desktop`
without `/usr`. `sys.prefix` is `/usr`, and `/usr/lib/python3.15` is a link to the same
directory ([POSIX names](../../services/files.md#posix-names)), so `sysconfig` reports the
paths a POSIX installation has. There is no `site-packages` directory.

[stdlib.list](stdlib.list) excludes modules and packages from upstream `Lib`;
everything else is included. Unmatched exclusions fail generation. The library is
required for interpreter startup, including the `encodings` package.

The library also holds a generated `_sysconfigdata__desktopos_`, the module upstream's
build writes from its Makefile for `sysconfig`. It sets only `TZPATH`, to
`/Desktop/Data/Zoneinfo`, which is where `zoneinfo` finds the
[time zone database](../../services/time.md); `sysconfig` reports every other build
variable as `None`, though it computes the installation's paths from `sys.prefix`. `time.localtime` and naive `datetime` conversions use the C library's local
time, so they follow `TZ` and the system's zone.

## Extension modules

The bootstrap set from `Modules/Setup.bootstrap.in` is built in, because core
initialization imports it before there is an import system to open anything with. The
hashlib fallbacks are built in as well: their HACL support objects overlap, and six
separate objects would carry six copies. Everything else in `modules.list` is a shared
object in `/Desktop/Data/Python/lib-dynload`, named `<module>.<SOABI>.so` and opened by
`Python/dynload_shlib.c` the first time something imports it. The modules wrapping a
system library link its shared object: `zlib` links `libz.so`, `_zstd`, behind
`compression.zstd`, [zstd](../zstd/README.md)'s `libzstd.so`, `_ssl` and `_hashlib`
[OpenSSL](../openssl/README.md)'s, and `_sqlite3`, under the `sqlite3` package,
[SQLite](../sqlite/README.md)'s `libsqlite3.so`.

The interpreter is one image and exports the API those modules call: it is linked with
`--export-dynamic`, and `PyAPI_FUNC`/`PyAPI_DATA` are what carry default visibility past
`-fvisibility=hidden`. There is no shared `libpython`. A module is therefore linked
without `--no-undefined`, unlike every other shared object in this tree; binding is eager,
so a name nothing answers fails the import rather than the call.

`dlopen` here takes the path the importer found -- see [library/loader.md](../../library/loader.md).
Modules can use native TLS under the [runtime TLS contract](../../library/loader.md#thread-local-storage).

## Interactive use

With a terminal, the default prompt uses `_pyrepl` for history, completion and
multiline editing. `TERM=xterm-256color` selects its built-in capability fallback;
there is no system terminfo database. `PYTHON_BASIC_REPL=1` selects the basic prompt.
The terminal supports a subset of the advertised terminal family; see
[terminal.md](../../services/terminal.md).

Ctrl-C raises `KeyboardInterrupt`, at the prompt, in a blocking call such as `time.sleep`, and in
a loop that makes none: [main.c](main.c) starts the C library's attention thread, which runs
CPython's handler as the interrupt arrives, and the interpreter raises the exception at its next
check. A shell passes Ctrl-C on to the Python it is running rather than ending it; see
[interrupts and window changes](../../services/terminal.md#interrupts-and-window-changes).
`signal.signal` handlers for `SIGTERM`, `SIGHUP` and `SIGWINCH` run the same way, and `os.kill`
reaches this process and the children `subprocess` started, so `Popen.terminate` and
`Popen.send_signal` work.

## subprocess and threads

The port supplies [_posixsubprocess.cpp](_posixsubprocess.cpp) with the entry point
upstream `subprocess.py` calls. It launches through `library/base-cpp/spawn.cpp`
instead of `fork` and `exec`. Captured output and piped input are supported:

```python
subprocess.run(['toybox', 'echo', 'hello'], capture_output=True)
subprocess.run(['toybox', 'cat'], input=b'hello', capture_output=True)
```

The pipes, files and devices `subprocess` gives a child are the child's own, so Python may
close its copies at once; anything else is served to it by a thread of Python's, as
[the C library](../../library/README.md#the-c-library) describes.

`threading` uses native threads and futexes. Any thread may use any descriptor, and one
blocked on a descriptor holds up no other
([libc descriptors](../../services/files.md#libc-descriptors-and-concurrency)). `select` and `poll`
wait on descriptor readiness events, and `select.epoll` is a
[watch set](../../services/files.md#watch-sets), which `selectors.DefaultSelector`
chooses; see [readiness](../../services/files.md#readiness-and-poll). `asyncio` runs on
that selector and wakes its loop through `socket.socketpair`. `waitpid` waits for a specific child launched by this
process or for any of them, collecting each once; group waits are unsupported.

## Limits

| Facility | Limitation |
|---|---|
| `fork`, `exec`, `system`, `popen` | No corresponding process model/sysdeps; use supported `subprocess` operations |
| `multiprocessing`, `ProcessPoolExecutor` | Excluded from the library; `concurrent.futures` keeps `ThreadPoolExecutor` |
| `preexec_fn`, sessions, process groups, user/group changes and child umask | Rejected by the subprocess adapter |
| Sockets | TCP and UDP over IPv4 and IPv6, as [the C library](../../services/network.md#sockets) provides, and `AF_UNIX` with [its limits](../../services/local-sockets.md#limitations): names only under `/tmp`, no named datagram sockets or abstract names, and `send_fds` passing only local sockets. No `getservbyname`, `getprotobyname` or `gethostbyaddr` |
| `ctypes` | libffi is not built; the loading it would sit on works -- see Extension modules above |
| Signals and alarms | Only `SIGINT`, `SIGTERM`, `SIGHUP`, `SIGWINCH`, `SIGALRM` (from `signal.alarm` and `ITIMER_REAL`) and `SIGCHLD` arrive from outside ([attention](../../kernel/attention.md#the-c-library)); `ITIMER_VIRTUAL` and `ITIMER_PROF` raise `OSError`, and `os.kill` reaches another program only as [ending a chosen program](../../library/loader.md#ending-a-chosen-program) allows, which needs `loader:signal`, as full access has |
| Hard-link and FIFO creation | No creation API; `os.symlink` works where [the file system has links](../../services/files.md#symbolic-links) |
| `pwd`, `grp` | The C library's [one-user database](../../library/README.md#the-c-library): the [user name](../../services/storage.md#the-user-name) and group, ID 1000, home `/Home` |
| `pty.fork`, `pty.spawn` and full termios | `os.openpty` and `pty.openpty` work, but there is no `forkpty`; termios has only the documented terminal subset |
| `os.times`, `time.process_time`, `resource.getrusage` | Processor time is all reported as user time, since the kernel does not split it. The calling process's includes the current quantum of the thread asking but not of its other running threads. Children's time is that of children collected with `wait`, not their own children's |

Production sets `HOME` to `/Home` and `TMPDIR` to `/tmp`. Files carry no owner or
permissions.

## Validation

```sh
tools/run.py test aarch64 --headless
```

`usePython` in `apps/testsuite/testsuite.cpp` launches Python and checks execution,
imports of all three kinds -- frozen, built in and opened off the volume -- exceptions,
threads, file I/O, subprocess behavior, local sockets, epoll and `asyncio`, `zlib`, OpenSSL's `hashlib` and `ssl`, and, with a
network attached, a socket to the host's echo server and `urllib` fetches over HTTP and HTTPS
from the fixtures `tools/run.py` serves, verified against the system trust store. `useSqlite`
checks the `sqlite3` module. Report failures with `logError` so they are
visible at the default logging threshold.
