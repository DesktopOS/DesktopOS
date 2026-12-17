# lldb-server

`/Desktop/Tools/lldb-server` is LLVM's debug server, from the same `external/llvm-project`
revision as the toolchain, with a process plugin built on the kernel's
[exception channels, suspension and inspection](../../kernel/exceptions.md) in place of
ptrace. A debugger on another machine, such as lldb on the Mac building the system, connects
to it over the GDB remote protocol.

It is in the system image rather than [DesktopOS-Ports](../../library/sdk.md#ports): the
plugin is written against the kernel's debugging calls and the Loader's debug launch, which
change with the kernel, and the suite debugs a program with it on every test run.

## Debugging a program

A program that has already crashed is read from the minidump the crash reporter wrote instead; see
[reading a minidump](../../services/crashreporter.md#reading-a-minidump).

On the DesktopOS machine, start the program under the server from a Terminal:

```sh
lldb-server gdbserver *:1234 -- /Desktop/Apps/TestSuite --debuggee
```

The server starts it stopped before its first instruction and waits for a client. On the
build machine, [tools/lldb.py](../../tools/lldb.py) starts lldb with the build's objects and
connects. The lldb is [the client](#the-client) built from the toolchain's revision, or Xcode's or
the system's until that has been built, or whichever `--lldb` names:

```bash
tools/lldb.py aarch64 TestSuite
```

In QEMU, `tools/run.py ... --forward 1234` connects port 1234 on the build machine's loopback to
the guest's, which is the default `--connect`. On a physical machine, pass its address:
`--connect 192.168.1.20:1234`.

The server names each loaded library by its path on the machine, `/Desktop/Libraries/<soname>`
for one found by soname. `tools/lldb.py` makes `build/<arch>/debug-root`, a tree shaped like
`/Desktop` of links to the build's stripped objects and the debug files beside them, which
their GNU debug links name, and maps `/Desktop` there with `target modules search-paths`.

On 2026-10-18, with the toolchain's lldb against a test build in QEMU (aarch64, TCG), these
worked: the stop at `_start` with every library loaded and each listed once, breakpoints by
name in the program and in libbase, `bt` from libbase through the program to `_start`, with
symbols and source lines, a library the program opened with `dlopen` listed at the stop after
it, `frame variable`, `register read`, `finish` with its return value, `next`, an `expression`
assigning a global, the program's output, and its exit status. With the program connected
without naming an architecture, lldb took `desktopos` from the server.

## The client

lldb has to know DesktopOS to pick a dynamic loader, an ABI and the signal numbers for its
programs, which [patch 0003](../../toolchain/patches/lldb/0003-Teach-lldb-s-client-about-DesktopOS.patch)
teaches it. `tools/toolchain.py lldb` builds that lldb for the build machine; see
[the debugger](../../toolchain/README.md#the-debugger).

- **Loaded objects.** The Loader keeps no `r_debug` for a debugger to read and calls nothing on
  a load that one could stop at, so Linux's dynamic loader plugin has nothing to work with.
  DesktopOS's, `desktopos-dyld`, places the program by the entry point in its auxiliary vector
  and loads the objects the server lists, and again whenever a stop reply says the list
  changed, dropping those no longer listed. So a library opened by `dlopen` is loaded at the
  next stop rather than when it is opened, and a breakpoint in it resolves only then: one in
  code that runs before the program next stops, such as the library's initializers, is not hit.
- **Expressions** are interpreted, never compiled into the program, since the server allocates
  no memory for a client.
- **Signals** are lldb's generic set, which numbers them as the GDB remote protocol does, as
  the server reports them.
- **x86-64** programs get the System V ABI, which lldb gives no OS it does not list.

`tools/lldb.py` creates the target with the `desktopos` triple, which the objects do not carry,
so the toolchain's lldb chooses its loader for DesktopOS before it connects.

Xcode's lldb, which `tools/lldb.py` falls back to, does not know `desktopos`. It debugs the
program through its static loader, which loads the objects the server lists too, but leaves the
program where it was linked rather than where it was placed, so the program's own frames and
symbols are not found; lists each library twice in `image list`; and cannot compile expressions
either.

## What works

- Launching a program stopped at its first instruction, and its exit code. The standard
  streams the client does not redirect are on a [pseudoterminal](../../services/terminal.md#pseudoterminals),
  as on Linux: the server reads the program's output from the master end and forwards it to the
  client, writes what the client sends into it as typed input, and makes the program the
  terminal's session, so the interrupt character typed with that input reaches it.
- Software breakpoints, single steps, and continuing; every thread stops when one does, and a
  thread can be kept stopped while others run.
- Reading and writing registers (the general registers, x87, SSE and AVX on x86_64; the
  general and vector registers and TPIDR_EL0 on aarch64) and memory.
- Faults reported as the signals the C library's `sigaction` would give a handler for them,
  and passed on to the program's own handler when the client continues with the signal.
  Signals are numbered as the GDB remote protocol numbers them (`SIGSTOP` is 17, `SIGBUS` 10),
  which is lldb's generic set: the one the toolchain's lldb uses for DesktopOS, and Xcode's for
  a system it does not know. `QPassSignals` lets faults through without stopping.
- The loaded libraries, from the reservations the Loader labels (`processRegions`). A stop
  reply says when they changed since the last one, and the client loads the list again; one
  opened by `dlopen` is seen at the next stop. The auxiliary vector is
  read from the first thread's stack before it starts.
- A client that goes ends the server, and the program with it, as ptrace's exit-kill ends a
  Linux debuggee.

The suite's `debugger` test, in [debugger.cpp](../../apps/testsuite/debugger.cpp), speaks the
protocol to the server over a local socket it is given as `--fd 3`: the stop at start, the
library list, a breakpoint in code the program has not run, the program counter, a second
thread blocked in a wait listed and read, memory read and written, a single step, the program's
output from a terminal, input it reads typed into it, its exit code, and a client going away.

## What does not

- Attaching to a running process. Only the Loader holds a handle that can debug a process it
  did not start for a debugger; see [Limitations](../../kernel/exceptions.md#limitations).
  `--attach` takes only a crash the crash reporter hands over, which can be read but not run on or
  changed; see [debugging a crash](../../services/crashreporter.md#debugging-a-crash).
- Watchpoints and hardware breakpoints, which the kernel does not give debuggers.
- Single stepping, or changing the registers of, a thread stopped while blocked in a system
  call, until the call returns: the kernel refuses to write its state before then.
- `lldb-server platform`, and launching from the client (`process launch`). The server is
  started with the program it debugs.
- Memory region information (`qMemoryRegionInfo`): only labelled reservations are listed, and
  nothing gives their protections.
- Sending signals: the system has none. `SIGKILL` from the client ends the process, and
  `SIGSTOP` or `SIGINT` stops it.
- Debugging a pager while reading memory it serves waits for good: a debugger's reads are
  served as the process's own would be ([memory](../../kernel/exceptions.md#memory-and-regions)).

## How it is built

The changes to LLVM and lldb are [toolchain/patches/lldb](../../toolchain/patches/lldb), applied
to the debugger's worktree; see [the debugger](../../toolchain/README.md#the-debugger).
[tools/build-lldb-server.py](../../tools/build-lldb-server.py) cross-compiles `lldb-server`
from it with LLVM's own CMake build against the build's SDK, in `build/<arch>/lldb`, once for
both modes.
The manifest, [lldb-server.json](lldb-server.json), grants `jit`, since a breakpoint is a write
to code (see [executable memory](../../library/loader.md#executable-memory)), and `network:local`,
since the debugger connects to it from the local network ([reach](../../services/network.md#reach)).
The Loader maps the code of a program it starts for a debugger copy-on-write, so the write can
be made ([image placement](../../library/loader.md#image-placement-and-relocation)).

lldb's core links clang's front end, so a build directory's first build of the server compiles
most of LLVM and clang for the target: about 20 minutes with `-j8` on a 10-core Mac, on
2026-10-18. The program is 12 MB stripped. The Meson target runs again when the SDK is exported
or the worktree is prepared again; while editing the worktree, run the script by hand:

```bash
tools/build-lldb-server.py --sdk out/aarch64/sdk --stamp build/aarch64/sdk.stamp --build build/aarch64/lldb --output build/aarch64/lldb-server
```
