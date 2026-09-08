# CPython port

DesktopOS builds CPython 3.14 as `/Desktop/Apps/python`, one static image of about 6.6 MB with
every extension module linked into it, and the standard library beside it as
`/Desktop/Apps/python314.zip`, about 16 MB. Both are on the sealed system volume.

It runs statements, scripts and modules:

```
python -c 'print(1 + 1)'
python script.py
python -m json.tool
```

`tools/python-port.py` supplies what Autoconf and a recursive make would otherwise generate, so
the target build needs neither. The submodule is pinned to `v3.14.7`, which is also the version of
the interpreter on the build machine — see "Why the two versions have to match" below.

## Why the configuration is written by hand

`ports/python/pyconfig.h` is written out rather than probed, and this is the one decision in the
port that is not a matter of taste.

configure decides what a C library has by **linking** test programs. This tree never links at
configure time, and the answers would be the build machine's rather than this system's. That much
is true of the zsh port too, whose `config.h` says the same thing more briefly.

What makes it sharper here is what happens when the answer is wrong. mlibc reaches `fork()`,
`execv()`, `wait()`, `system()` and `popen()` through `sysdep_or_panic`, so with no sysdep behind
them they `__builtin_trap()` — the process dies, rather than the call failing. And every one of
those is *declared* by this system's headers, along with `posix_spawn`, `pipe`, `kill`, `socket`
and `dlopen`: a compile probe turns all of them on. So `os.fork()` under a probed configuration
would not raise `OSError`, it would take the interpreter down.

What can actually be called is what `library/base/mlibc/include/mlibc/sysdeps.hpp` implements, and
no compiler can be asked that question. The file is therefore written positively — an entry that
is absent is one CPython does not use — and the deliberate absences are listed at the bottom of it
with what each is waiting on, so that a later reader can tell "not available" from "not yet looked
at".

The sizes and alignments in it were measured with the target compiler against these headers, and
came out identical on x86_64 and aarch64. Only the x87 entries differ.

## Why the standard library is a zip

CPython's own `zipimport` reads it, so this costs nothing to support.

A directory tree would cost a good deal. `tools/mkdesktopfs.py` writes the system volume one
`--entry` at a time, and the library is 866 files — those would be 1732 arguments to that tool and
1732 records in an image that is sealed the moment it is written and never changed again. One file
is the right shape for something that is built once and read forever.

The entries are **stored, not deflated**: there is no zlib in this build, so `zipimport` could not
inflate one. That costs nothing either, because the volume itself is compressed — see `--compress`
in `meson.build`'s `volume_command`.

Bytecode goes in beside the source. The bytecode is what keeps start-up from being a compile of
the whole import chain; the source is what lets a traceback show the line it names. Both are
produced on the build machine, because `/Desktop` is sealed and nothing could write a
`__pycache__` next to a module at run time — which is also why `write_bytecode` is off in
`ports/python/main.c`.

`ports/python/stdlib.list` says what is left out, and says it by subtraction. A Python module names
its imports at run time and nothing in a build can see them: `pathlib` reaches `fnmatch` reaches
`functools` reaches `types`, and a list of wanted modules is a list that turns out to be wrong at
the far end of a chain. Subtracting whole subjects — networking, process creation, GUI, the test
suite — is a decision that can be read and checked. The tool refuses a line in that file that no
longer matches anything, which is how eight modules removed upstream before 3.14 were found rather
than left sitting there looking like decisions.

## Why the two versions have to match

The frozen modules and the library's bytecode are compiled by the interpreter on the build
machine, so its bytecode is what the target reads. `tools/python-port.py` compares
`PYC_MAGIC_NUMBER` from `external/cpython` against the running interpreter's own and refuses to
generate anything if they differ, rather than trusting that two version strings that look alike
mean the same thing.

## What the port does not reimplement

Following `tools/toybox-port.py`, which builds and runs upstream's `kconfig.c` rather than
transcribing what it does:

- **The source lists** come from `Makefile.pre.in`'s object variables, expanded by the script.
- **What each extension module is built from** comes from `Modules/Setup.bootstrap.in` and
  `Modules/Setup.stdlib.in`. `math` was `mathmodule.c _math.c` until 3.14 dropped the second file,
  and a transcribed list would still be asking for it.
- **The built-in module table** is `Modules/config.c.in`, upstream's own template, with the two
  marker comments filled in — which is what their `makesetup` shell script does to it.
- **The frozen modules** are produced by running upstream's `Programs/_freeze_module.py`, a pure
  Python freezer maintained beside the C one for exactly this case. Which modules are frozen comes
  from the rules in `Makefile.pre.in`, because `Python/frozen.c` has a fixed include list and a
  fixed table; that is upstream's decision and not this port's.

`ports/python/modules.list` records only what this port does differently from
`Setup.bootstrap.in`: one exclusion, `pwd`, and the standard library's own C modules on top of it.
A release that adds a module the interpreter cannot start without therefore brings it along,
rather than leaving it to be discovered at link time.

Where a module needs support code that its `Setup` line does not mention — the HACL\* hashes do,
and their object lists overlap — the line names the `Makefile.pre.in` variable that holds it and
the script keeps the first mention of each file. A variable whose whole value is its own `@NAME@`
stands for nothing here, because it is one configure would have filled in: that is how
`LIBHACL_BLAKE2_SIMD128_OBJS`, the BLAKE2 for a vector unit configure decided the target had,
correctly compiles to nothing.

## The standard library is not a separate phase

It looks like one and it is not. `Python/frozen.c` carries the import system, `zipimport` and
about fifteen modules, but deliberately not the `encodings` package — upstream leaves it out on
purpose, to keep the build's output quiet. An interpreter with nothing to import from therefore
gets through core initialisation, reads its own configuration, prints it, and dies at

```
Fatal Python error: Failed to import encodings module
```

before evaluating a line. So there is no useful intermediate state between "no library" and "a
library": the zip is part of having an interpreter at all.

## The interactive prompt does not take a line yet

`python -c`, a script and `-m` all work. Given a terminal instead, the interpreter starts and
prints its banner, and then nothing typed at it reaches the evaluator — the prompt sits there until
the run's timeout.

What is known: it is not `_pyrepl`, CPython 3.13's own line editor. Leaving that package out of the
zip, so that `Modules/main.c` falls back to the plain prompt which reads whole lines through stdio,
changes nothing — so the theory that the editor believes it is in raw mode while the terminal is
still cooked, which the three real `c_lflag` bits would make plausible, is not the explanation.
Both prompts hang the same way.

Also known: the prompt calls `time.process_time()` in a loop while it waits, which is what made the
missing `_SC_CLK_TCK` answer show up as a wall of warnings. That answer is now given, and the
warnings are gone, but the loop is still there — so whatever it is waiting for, it is waiting
rather than blocked.

This wants a person at a terminal rather than another suite run: `tools/run.py production x86_64`
and the approach in the QEMU interactive notes. It is deliberately not in `apps/test/test.cpp`,
because a test that hangs takes the whole run to its timeout and says nothing.

## What it does not do, and what each is waiting on

| | Waiting on |
|---|---|
| `subprocess`, `os.fork`, `os.execv`, `os.system` | Process creation is the Loader's — `services/loader/loader.capnp` — and nothing here forks. The route in is a first-party `_posixsubprocess` over `Loader.launch`: CPython's own `subprocess.py` calls exactly that one function on POSIX, so supplying it would need no patched stdlib. `os.pipe()` is now there; what is left is a `Waitpid` over the process handle `Loader.launch` returns. |
| `socket`, `ssl`, `http`, `urllib`, `asyncio` | There is no network stack in `services/` and no driver to put one on. |
| `ctypes`, run-time extension loading | `dlopen`. `__dlapi_open` returns null; `library/loader.md` names it as the loader's one remaining piece. |
| `os.kill`, `signal.raise_signal`, `signal.alarm` | `Kill`, and an itimer that fires. `SetItimer` is accepted and inert, so an alarm would never go off — which is why `HAVE_ALARM` is off rather than on and silent. |
| `gzip`, compressed `zipfile` | zlib, which is not built. |
| `os.symlink`, `os.link`, `os.mkfifo` | Nothing creates a link or a node. Reading one works: `readlink` and `lstat` are real. |
| `tempfile.TemporaryFile`, `NamedTemporaryFile(delete=True)` | An unlinked file gives its blocks back at once, so the unlink-while-open idiom is not a temporary file here — the same finding `ports/zsh/README.md` records for here-documents. `mkstemp` and explicit cleanup work, and `TMPDIR` is `/Home`. |
| `zoneinfo`, aware `datetime` | Timezone data, of which the image has none. |
| `pwd`, `grp`, `os.getlogin` beyond a constant | A passwd or group database. `expanduser` falls back to `$HOME`, which `meson.build` sets to `/Home`. |
| `pty`, `tty`, `termios` beyond three flags | `services/terminal.md`: `ICANON`, `ECHO` and `ISIG` are the real `c_lflag` bits, plus `c_cc[VMIN]`. There is no pty layer. |
| `time.sleep()` interrupted by Ctrl-C | `nanosleep` is a futex wait and never returns `EINTR`, so a sleep runs to completion. |
| `os.times()`, `time.process_time()` reporting anything | `Times` and `GetRusage` answer with zeroed structures. There is no per-process CPU accounting. |


## What the port had to add to the system

A lock, a pipe and three sysdeps — all of them system improvements rather than Python ones, which
is the shape `ports/toybox/README.md` records for `Sleep` and `openat`.

**The descriptor table was not thread-safe**, and CPython is the first program here with threads
doing file I/O. One executor serves every operation and nothing took a lock, so two threads took
each other's replies: four threads opening the same file got `FileNotFoundError` for a file that
was there. There is now one lock at the boundary the C library enters through — see
`services/files.md`.

**`pipe()` is two descriptors over a buffer in this process**, not a round trip to a service:
both ends begin here, so asking something else would be this process asking itself a question
through the executor the caller is already inside. Its waiting happens with the table lock let go,
which is the constraint the lock above leaves behind — a reader blocked while holding it would
stop the writer that would have woken it. A blocking write writes *all* of it rather than what
fits, because that is what POSIX says and because a short return looks to a caller like a pipe
that quietly truncates.

The sysdeps:

- **`Pselect`**, so `select.select()` works. Written over the readiness loop `Poll` already has
  rather than beside it: the waiting, the timeout arithmetic and the readiness question are one
  loop, and a second copy is a second thing to get wrong. What is left is the conversion between a
  bitmap and a list, which is what the two calls actually differ by. The signal mask is ignored,
  because nothing here delivers a signal asynchronously and so there is no window between
  unblocking and waiting for one to arrive in — which is the whole reason `pselect` takes a mask.
- **`Sysconf`**, so `os.cpu_count()` answers with the machine. Without it mlibc says one processor
  and logs a warning in red on every call, on a machine running four. It answers only the questions
  the kernel can answer properly — the processor counts from `systemProcessorInfo` and the page
  totals from `systemMemoryInfo` — and returns `EINVAL` for the rest, which mlibc reads as "the
  sysdep has nothing to say about this one" and falls through to its own table. Note that
  `systemProcessorInfo` reports how many entries it *wrote*, capped by the count it was given, so
  asking about one processor is answered with one however many there are; the call has to pass the
  whole array.

## What the port did *not* have to add

Worth recording, because it is the larger half. Nothing in the kernel changed at all. The four
things an interpreter needs that a coreutils suite does not were already here:

- **Threads.** CPython has required them since 3.7. `library/base/mlibc/thread.cpp` implements
  `Clone`, `PrepareStack` and `ThreadExit` over real kernel futexes, with 2 MiB stacks and guard
  pages, so `threading` is the system's threads rather than an emulation.
- **A randomness source at start-up.** `Python/bootstrap_hash.c` seeds the hash randomisation
  before anything else runs and gives up if it cannot. `GetEntropy` reaches the entropy device.
- **`mmap`, anonymous and file-backed**, which is what obmalloc's arenas are built on.
- **A signal that arrives.** `user-include/base/signal.h` records dispositions and delivers exactly
  two, `SIGINT` and `SIGWINCH`, on the stack of a blocking terminal read before it returns
  `EINTR`. That is the shape `PyErr_CheckSignals` is written for, so Ctrl-C raises
  `KeyboardInterrupt` rather than doing nothing.

## Building it

```
tools/run.py test x86_64 --headless
```

`usePython` in `apps/test/test.cpp` is the suite: it starts the interpreter as a child of the test
process and checks arithmetic, exit status, tracebacks, frozen imports, the built-in modules,
threads, text and reading a file, and then the library itself — `json`, `re`, `datetime`,
`pathlib`, `collections`, `textwrap`, `hashlib`, a directory listing, a file written to `/Home`,
and `-m json.tool`. It reports failures with `logError` rather than `debugf`, because the logger
boots at `info` and drops the latter, so a failing check would otherwise say only that it failed.
