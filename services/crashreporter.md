# Crash reporter

A program that faults, or raises an exception, and has nothing to handle it ends: the whole
process, never only the faulting thread ([exceptions](../kernel/exceptions.md)). Before it ends,
the crash reporter, `CrashReporter`, records where it was: it names every thread's frames by function,
logs them, and writes a text report and a minidump on the user volume. It is
[crashreporter.cpp](crashreporter/crashreporter.cpp), with the interface in [crashreporter.capnp](crashreporter/crashreporter.capnp).

## What the Loader sends

The Loader supervises every process it starts and is the last to be offered each of its
exceptions, with the process's other threads already suspended
([the Loader as supervisor](../kernel/exceptions.md#the-loader-as-supervisor)). An exception that
reaches it goes to a crash handler the process's launcher gave, if there is one; otherwise the
Loader calls `CrashReporter.crashed` with:

- the exception, which cannot be resumed, so the thread stays stopped until the service decides
  it or closes it, either of which ends the process;
- the process, with `kObserve`, `kInspect` and `kTerminate`: it can read the process and end it
  but not change it;
- the exception's report, and the program's name, the path its image was loaded from, its
  session, whether it provides a service, and whether it is a [helper](#helpers).

The service starts at boot (`"start": "boot"` in [crashreporter.json](crashreporter/crashreporter.json)), and the
Loader gives it crashes only once it is running: starting it opens the namespace and loads it from
the system volume, and what crashed may be what those wait for. A crash before then, and a crash of
the service itself, is logged by the Loader as it logs every crash without a handler: where each
thread was, by region label. Unlike a launcher's handler, the service is given no deadline: it
bounds how long it holds a process itself, except one it gives a debugger, and a service that ends
closes what it holds, which ends the process. Only the Loader's connection may call `crashed`; any
other is refused with `kAccessDenied`.

## What happens to a crash

The service answers `crashed` at once and works on the crash in a task of its own, in an order
that keeps it from waiting on what crashed:

1. **Capture.** Everything it needs of the process, read through the kernel alone: see
   [Capturing](#capturing).
2. **End a service or a helper.** A program that provides a service may be what other programs,
   the service's own logging, or its files wait for, so it is ended as soon as it has been
   captured, and the Loader starts it again or restarts the machine as it would for any service
   that ends ([when a service ends](../library/loader.md#when-a-service-ends)). A
   [helper](#helpers)'s launcher waits to see it end, so it is ended then too.
3. **Keep an application's windows**, which close as it ends: the service tells the compositor of the
   crash (`Compositor.programCrashed`), which puts them [to sleep](restore.md#after-a-crash).
4. **Name** each frame's object and function, from the objects' files: see
   [Naming frames](#naming-frames).
5. **Log** it: see [The log](#the-log).
6. **Write** its [text report and minidump](#reports).
7. **Keep** it for [`CrashReporter.recent`](#asking-about-crashes), the latest 32, without its
   memory.
8. **Hold or end an application**, which nothing is waiting on. While a Shell is connected to the
   service's [bar item](#on-the-desktop), it holds the process stopped for 15 seconds, so Debug can
   give it to a debugger; Dismiss, Debug and opening the application again end the hold sooner.
   Otherwise, as in the test suite, it ends the process at once. A helper, already ended, is not shown
   on the desktop at all.

## Helpers

A process that a running process of the same application launched is a helper of it, as a
browser's renderers and utility processes are of the browser: the Loader says so when it gives the
crash (`helper` in `CrashReporter.crashed`), comparing the identities it gives the two programs'
services ([Provider.connect](loader/service_registry.capnp)), so a bundle's helpers are those it
launches from its own program. The launcher sees its helper end, by its exit code, and shows what
that means itself, as a browser shows a tab whose renderer crashed. So a helper's crash is
captured, named, logged, written and kept for `recent` as any other, but the process is ended as
soon as it has been captured, and the crash gets no status, no place in the bar item's menu and no
Debug. A helper whose launcher has ended is reported as an application.

## Capturing

[capture.cpp](crashreporter/capture.cpp) reads the stopped process with the inspection calls of
[process.h](../common-include/base/system/process.h):

- **The loaded objects**: every reservation `processRegions` lists with a label other than the
  data ones (`stack`, `thread-stacks`, `heap`; see
  [locating a fault](../library/loader.md#locating-a-fault)), with its range, load bias, and the
  build ID its ELF headers' note segment gives where those pages can be read.
- **Every thread**, from `threadList`: its name and, through `processThread` with `kReadState`, its
  general and vector registers. A thread still on its way to stopping cannot be read, and is
  listed as still running. A thread blocked in a call reads as it entered the call.
- **Each thread's stack**, from its stack pointer, less the x86-64 red zone, to the end of its
  reservation or the first page that cannot be read: for a thread in `thread-stacks`, the guard
  below the next thread's stack. Up to 256 KB of the thread that raised the exception, 64 KB of
  each other, 8 MB in all.
- **Each thread's frames**, by [unwinding](#unwinding) its registers over that memory.

A handle with only `kInspect` reads no page the process's pager has not supplied, rather than ask
for it ([memory and regions](../kernel/exceptions.md#memory-and-regions)), so capturing waits for
nothing, even when the crashed process is a pager. What cannot be read is left out: an object's
build ID whose header page was never supplied is read from its file when frames are named.

A fault in the [guarded heap](../library/guarded-allocation.md#reports) also reads what the
allocator kept about that memory, so the crash is reported as what it was: a use after free, a
double free or an overflow, with where the memory was allocated and, if it has been, freed.

## Unwinding

[frames.cpp](crashreporter/frames.cpp) follows each thread's chain of frame records from its frame
pointer: every function the tree compiles keeps one, the caller's frame pointer and then the
return address, on both architectures ([frame records](../library/trace.md#frame-records)), which
the sampling profiler walks the same way. The first frame is the program counter; each after it is
a return address. The walk ends at a record that holds zero, or that is not above the one before
it, or more than 1 MB above it, or below the stack pointer, and after 256 frames.

The unwind tables are not read, so the walk has the profiler's limits: a thread stopped in the
first instructions of a function, before it stores its record, or the last, after it loads its
caller's, skips its caller; and code without records, such as hand-written assembly using the frame
pointer register or a port built with `-fomit-frame-pointer`, ends the walk or misleads it. A
debugger reading the [minidump](#reading-a-minidump) on the build machine unwinds with the tables.

## Naming frames

A frame is named by the object holding its address and the function holding it there. A return
address can be the first instruction after a call that ended its function, so a return address is
looked up one byte back.

The function comes from the object's symbol table, read from its file: a program's from the path the
Loader loaded it from; a library found by soname from its bundle's `Libraries` if it has the file,
and `/Desktop/Libraries` otherwise; and any other library from the path it was opened by, which its
label is. A file whose build ID differs from the one the process had loaded is a different build,
and names nothing. The 16 tables used last are kept between crashes. C++ names are demangled, and
the suffix ThinLTO adds to a local function it moves between modules is dropped.

The tree's images keep their functions' names for this: [link-and-split.py](../tools/link-and-split.py)
strips them of everything else, but keeps every defined function in the symbol table, static ones
included. On 2026-11-02 the aarch64 build's 162 programs and libraries held 8.4 MB of names in
80 MB (`llvm-readelf -S` on each object `tools/lldb.py` links into `build/aarch64/debug-root`). Images
the [SDK](../library/sdk.md) links keep only their exported names, since a port as large as
Chromium would carry hundreds of megabytes of them; their frames are named where they are in an
exported function and given as object and offset otherwise. Every image, the SDK's included, has a
build ID (`--build-id=sha1`).

## The log

The service logs a crash as warnings, under its own tag: what happened, then each thread, with up
to 64 frames of the one that raised the exception and 16 of each other:

```
WARN CrashReporter: TestSuite (process 865) crashed with a page fault writing 0x0, where nothing is mapped.
WARN CrashReporter:   thread 866, which raised it:
WARN CrashReporter:     #0 0x733c9f9a2be4 in TestSuite+0x2e4be4 desktop::(anonymous namespace)::faultingChild()+0x14
WARN CrashReporter:     #1 0x733c9f9a14d8 in TestSuite+0x2e34d8 desktop::(anonymous namespace)::callingChild()+0xc
WARN CrashReporter:     #2 0x733c9f9a13c0 in TestSuite+0x2e33c0 desktop::crashChild()+0x54
WARN CrashReporter:   thread 867:
WARN CrashReporter:     #0 0x733cb3e1eecc in libbase.so+0x95ecc mlibc::SysdepImpl<Sleep>::operator()(long*, long*)+0x268
WARN CrashReporter:     #1 0x733cb3f4ebd4 in libbase.so+0x1c5bd4 sleep+0x20
```

Each frame's object and offset are written as the kernel's fault reports write them
([locating a fault](../library/loader.md#locating-a-fault)), so the offset is the address to look
up in the object's debug file. The kernel still logs its own report of the exception as the
process ends.

## Reports

The service writes two files for each crash to its data directory, `/User/State/CrashReporter`,
named for when it happened, the program and the process: `2026-11-02-101500-Shell-42.txt` and
`.dmp`. The text report holds the system's [version](../building.md#releases) and architecture, the
log's lines with every frame of every thread, then the loaded objects with their ranges, paths and
build IDs. The minidump holds what a debugger needs to look at
the crash on another machine. The files of the 16 newest crashes are kept, by the time in their names
and then the process ID; older ones are removed as each is written, never the one just written. A machine with no user volume keeps none, and the service says so once.

### Minidumps

A minidump is the format Windows defined and Breakpad, Crashpad and lldb read.
[minidump.cpp](crashreporter/minidump.cpp) writes six streams:

| Stream | What it holds |
|---|---|
| System information | The processor: AMD64, or Breakpad's ARM64 for its context layout, which is the one lldb reads. The platform is Breakpad's generic Unix (`0x8000`), which no reader takes for another system; its version string is `DesktopOS`. |
| Threads | Each stopped thread's ID, thread pointer, stack and registers: Windows' x86-64 `CONTEXT` with the integer, control and floating point parts, or Breakpad's first ARM64 context with the general and vector registers. A thread still running when it was captured is left out. |
| Objects | Each object's range, its path on the machine, and its build ID in a Breakpad `BpEL` record. |
| Memory | Each stack the service captured ([Capturing](#capturing)). |
| Exception | The thread that raised it and its registers, the signal a POSIX system raises for it, the fault address or program counter, and the `ExceptionReport`'s own fields as its parameters: type, access, program counter, address, syndrome, pager error, code, data and flags. |
| Miscellaneous | The process ID. |

Only the stacks are memory: a debugger reads code and constant data from the objects' files.

### Reading a minidump

On the build machine, `tools/lldb.py` opens one with lldb. Given a file, it opens that; given `--dump` alone
or with a file's name, it reads that minidump, or the newest, from `/State/CrashReporter` on the
user volume of the last run in QEMU and copies it to `out/<arch>/<mode>/crashes`:

```bash
tools/lldb.py aarch64 --dump
tools/lldb.py x86_64 --dump ~/Downloads/2026-11-02-101500-Shell-42.dmp
```

lldb finds each object by its name in the build's `debug-root` tree
([the client](../ports/lldb/README.md#the-client)), uses it only if its build ID is the one the
dump records, and reads its debug file through its GNU debug link. A dump from a build whose files
have since changed shows those objects without symbols, so read it against the build that ran.

On 2026-11-02, Xcode's lldb (lldb-2103.0.34.407), which knows nothing of DesktopOS, read the
suite's crash on both architectures: every thread's backtrace with functions, source lines and
inlined frames, the faulting thread's registers, its locals on the stack, and the objects loaded.
It names the stop `Exception 0x0000000b encountered at address 0x0`, since only for systems it
knows does it read the exception code as a signal. The toolchain's lldb, which knows DesktopOS
live, reads the platform as generic Unix too.

## On the desktop

The service publishes a [bar item](../library/bar/README.md), `bar.crashreporter`
([item.cpp](crashreporter/item.cpp)):

- **Its [status](status.md)**: Failed, "Shell quit unexpectedly", or how many programs did, until the
  menu is opened. A [helper](#helpers)'s crash has none, and is not in the menu below.
- **The icon**, a warning, while there are crashes no one has dismissed. Its tooltip names the
  program, or counts them.
- **Its menu**: the last 8 such crashes, newest first, each with the time it happened and a menu of
  its own, Details…, Debug and Dismiss, and Dismiss All.

Details… opens a dialog saying what happened, the first 8 frames of the thread that raised the
exception, and where the report is; its only button is Close. Dismissing a crash takes it off the
item; the reports stay.

### The GPU

The item also shows that the desktop is drawn on the CPU because the GPU failed, which makes it slow
and leaves it without [HDR](color.md#hdr): its status is Failed, "The GPU is not working", and its menu
has the GPU before the crashes, with Details… and Dismiss. Details… says what that means and to restart
the computer. The compositor says so with `CrashReporter.gpuFailed`, which takes the scope
`crashreporter:gpu` that only it has, and says so again once the GPU works, which takes it off the item
([when it counts as failed](windows.md#backends)). It writes no report; the log has the reason.

### Opening a crashed program again

The service starts no crashed program again. All it knows of the program is the path of the file that
crashed, which anything with write access to that directory could have put there, and opening that
path would run it without the review an opening through the launcher gets. A person opens the
application again from its [window](restore.md#after-a-crash), which shows Details… too, or from the
launcher; both go through the [Open service](open.md). It asks the crash reporter to let go of the
[single instance](open.md#single-instances) it would give an opening to (`CrashReporter.letGo`), so that
one held for Debug ends and another starts.

### Debugging a crash

Debug gives the held process to [lldb-server](../ports/lldb/README.md), which waits for a debugger
on port 1234, and opens a dialog saying so and how to connect from the build machine:

```bash
tools/lldb.py aarch64 python --connect 192.168.1.20:1234
```

The service starts it through the Loader as `lldb-server gdbserver *:1234 --attach <process>`,
bounded by the service's own authority, which declares `network:local` for it to listen, and gives
it the crash as a startup handle (`kCrashStartupHandle` in
[process.h](../user-include/base/process.h)): a channel holding a `CrashHandoff`, the exception's
report and the program's entry point, which the service reads from the program's file, with the
exception and the process as a crash handler has them. lldb-server can read the process's threads,
registers and memory, but not resume it, change it or set breakpoints in it: `continue` fails,
which ends lldb's session, and killing or detaching ends the process. The process ends with
lldb-server. One crash is debugged at a time, so Debug is offered for no other while one is.

On 2026-11-02, the toolchain's lldb debugged a Python that aborted on a production desktop in QEMU
(aarch64, `tools/drive.py start --forward 1234`): every thread's backtrace with source lines,
through Python's own functions. Xcode's lldb read the same, but for Python's frames, since it
leaves a position-independent program where it was linked; see
[the client](../ports/lldb/README.md#the-client).

## Asking about crashes

A program whose manifest declares `crashreporter`, which an installed application's cannot, can ask
what the service has kept since it started. `CrashReporter.recent` lists each crash in a line: the program, the process and thread,
when, what happened, and where its reports are. `CrashReporter.crash` gives one of them with its
threads' frames and the objects loaded. A reply is one message, at most 64 KB, so it keeps the
frames the log gives, 64 of the thread that raised the exception and 16 of each other, and drops
the frames of threads past what fits, the raising thread's last; `shortened` says it did. The text
report has every frame.

## Testing

`tools/run.py test aarch64 --headless` runs `crash reporter`, in
[crashreporter.cpp](../apps/testsuite/crashreporter.cpp): a child of the suite faults two calls deep while a
second thread sleeps, and the suite checks what `CrashReporter.crash` gives of it: both threads stopped,
the faulting thread's frames naming the function that faulted and its two callers in `TestSuite`,
the sleeping thread's naming the function it sleeps in, the program and libbase with their paths
and build IDs, a text report naming both, and a minidump. It also checks that a program other than the Loader
cannot give a crash. Every other test that ends a child with a fault goes through the service too.

`debugger` in [debugger.cpp](../apps/testsuite/debugger.cpp) connects to the service's bar item as
the Shell does, which makes the service hold an application's crash. A child of the suite's own,
a helper, crashes first: it is listed in `recent`, ends within five seconds and is not offered to
Debug. Then a child the Open service started crashes, and the test presses Debug and speaks the
GDB remote protocol to the lldb-server it starts: the stop is the fault's `SIGSEGV`, both threads
are listed, continuing is refused, and killing ends the child.

`meson test 'crash reporter'` in a build directory checks the walk, the symbol tables, the build
ID, the wording, the layout of a minidump, and what the bar item and Details show on the build
machine, over memory and objects made in
[crashreporter_test.cpp](crashreporter/crashreporter_test.cpp). The in-system test checks that a
minidump was written; that lldb reads one was checked by hand, as
[Reading a minidump](#reading-a-minidump) describes.

Not covered automatically: a crashed service being ended before its frames are named, the Loader's
fallbacks when the service is not running or cannot be reached, and a report that cannot be written.

## Limitations

- Frames are found by their records, not the unwind tables; see [Unwinding](#unwinding).
- Only stacks are captured, not the heap or other memory a debugger might want, and a minidump
  names no threads.
- A port's static functions are not named on the machine ([Naming frames](#naming-frames)), and JIT
  code, such as V8's, is in no object.
- A crashed application is held for Debug only while a Shell is connected, and only for 15
  seconds.
- lldb-server listens on port 1234 alone, for one crash at a time.
