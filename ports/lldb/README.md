# lldb-server

`/Desktop/Apps/lldb-server` is LLVM's debug server, from the same `external/llvm-project`
revision as the toolchain, with a process plugin built on the kernel's
[exception channels, suspension and inspection](../../kernel/exceptions.md) in place of
ptrace. A debugger on another machine, such as lldb on the Mac building the system, connects
to it over the GDB remote protocol.

It is in the system image rather than [DesktopOS-Ports](../../library/sdk.md#ports): the
plugin is written against the kernel's debugging calls and the Loader's debug launch, which
change with the kernel, and the suite debugs a program with it on every test run.

## Debugging a program

On the DesktopOS machine, start the program under the server from a Terminal:

```sh
lldb-server gdbserver *:1234 -- /Desktop/Apps/TestSuite --debuggee
```

The server starts it stopped before its first instruction and waits for a client. On the
Mac, [tools/lldb.py](../../tools/lldb.py) starts lldb (Xcode's, through `xcrun`, unless
`--lldb` names another) with the build's objects and connects:

```bash
tools/lldb.py test aarch64 TestSuite
```

In QEMU, `tools/run.py ... --forward 1234` connects port 1234 on the Mac's loopback to the
guest's, which is the default `--connect`. On a physical machine, pass its address:
`--connect 192.168.1.20:1234`.

The server names each loaded library by its path on the machine, `/Desktop/Libraries/<soname>`
for one found by soname. `tools/lldb.py` makes `<build>/debug-root`, a tree shaped like
`/Desktop` of links to the build's stripped objects and the debug files beside them, which
their GNU debug links name, and maps `/Desktop` there with `target modules search-paths`.

On 2026-10-18, with Xcode's lldb-2103 against a test build in QEMU (aarch64, TCG), these
worked: the stop at `_start`, breakpoints by name, `bt` through libbase and libc++ with their
symbols and source lines, `frame variable`, `register read`, an `expression` assigning a
global, `next`, `finish` with its return value, the program's output, and its exit status.
That lldb does not know the `desktopos` OS, so it has no dynamic loader for it, and it lists
each library twice in `image list`, having taken the library list from the first stop twice;
symbols and breakpoints were not affected.

## What works

- Launching a program stopped at its first instruction, its standard output and error
  forwarded to the client and its standard input from it, and its exit code.
- Software breakpoints, single steps, and continuing; every thread stops when one does, and a
  thread can be kept stopped while others run.
- Reading and writing registers (the general registers, x87, SSE and AVX on x86_64; the
  general and vector registers and TPIDR_EL0 on aarch64) and memory.
- Faults reported as the signals the C library's `sigaction` would give a handler for them,
  and passed on to the program's own handler when the client continues with the signal.
  Signals are numbered as the GDB remote protocol numbers them (`SIGSTOP` is 17, `SIGBUS` 10),
  which is also what lldb uses for a system it does not know, so neither needs to know
  DesktopOS. `QPassSignals` lets faults through without stopping.
- The loaded libraries, from the reservations the Loader labels (`processRegions`). A stop
  reply says when they changed since the last one, so a client with no dynamic loader for the
  system loads them; one opened by `dlopen` is seen at the next stop. The auxiliary vector is
  read from the first thread's stack before it starts.
- A client that goes ends the server, and the program with it, as ptrace's exit-kill ends a
  Linux debuggee.

The suite's `debugger` test, in [debugger.cpp](../../apps/testsuite/debugger.cpp), speaks the
protocol to the server over a local socket it is given as `--fd 3`: the stop at start, the
library list, a breakpoint in code the program has not run, the program counter, a second
thread blocked in a wait listed and read, memory read and written, a single step, the program's
output, its exit code, and a client going away.

## What does not

- Attaching to a running process. Only the Loader holds a handle that can debug a process it
  did not start for a debugger; see [Limitations](../../kernel/exceptions.md#limitations).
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
from it with LLVM's own CMake build against the build directory's SDK, in `build-<arch>/lldb`.
The manifest, [lldb-server.json](lldb-server.json), grants `jit`, since a breakpoint is a write
to code (see [executable memory](../../library/loader.md#executable-memory)), and `network`.
The Loader maps the code of a program it starts for a debugger copy-on-write, so the write can
be made ([image placement](../../library/loader.md#image-placement-and-relocation)).

lldb's core links clang's front end, so a build directory's first build of the server compiles
most of LLVM and clang for the target: about 20 minutes with `-j8` on a 10-core Mac, on
2026-10-18. The program is 12 MB stripped. The Meson target runs again when the SDK is exported
or the worktree is prepared again; while editing the worktree, run the script by hand:

```bash
tools/build-lldb-server.py --sdk build-aarch64/sdk --stamp build-aarch64/sdk.stamp --build build-aarch64/lldb --output build-aarch64/lldb-server
```
