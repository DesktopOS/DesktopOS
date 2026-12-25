# Exceptions, suspension and inspection

DesktopOS has no asynchronous POSIX signals and no `fork`. A thread's
synchronous fault is instead an *exception*: the kernel stops the thread and offers the exception, as
a message on a channel, to whoever the process's handle rights let receive it.
The receiver resumes the thread (after fixing the cause or changing its
registers), passes the exception on, or ends the process. The same rights let a
crash reporter, debugger or sampling profiler suspend threads, read and write
their registers, and read and write the process's memory. The design follows
Fuchsia's [exception channels](https://fuchsia.dev/fuchsia-src/concepts/kernel/exceptions);
Windows' vectored handlers and Mach exception ports solve the same problem.

The interface is [exception.h](../common-include/base/system/exception.h), with
the thread state and suspension calls in
[thread.h](../common-include/base/system/thread.h) and the inspection calls in
[process.h](../common-include/base/system/process.h). The kernel side is
[process/exception.cpp](process/exception.cpp) and
[syscall/exception.cpp](syscall/exception.cpp).

## What raises an exception

Every exception ring three can cause on either architecture: page faults the
address space cannot resolve, including pages a pager failed; x86_64 general
protection and stack faults; undefined instructions; `int3` and `brk`; single
steps; alignment faults; and integer and floating point exceptions. A program
raises a software exception with `exceptionRaise`, which the C library's
`abort()` does. `ExceptionType` in exception.h lists them, and each message's
`ExceptionReport` gives the program counter, fault address, access, whether a
mapping refused the access or nothing maps the address (`kExceptionMapped`), and
the architecture's own syndrome.

Not exceptions: a system call given a bad pointer returns `kFault`, and the
policy terminations (a page limit reached at a fault, the out-of-memory killer,
`processTerminate`, and the default action for an [attention](attention.md)
event) end the process without asking anyone. A supervisor sees
those as the process's exit. The kernel's own, the page limit and the
out-of-memory killer, end it as `SIGKILL` would (`signalledExitCode` in
[process.h](../common-include/base/system/process.h)). SError on aarch64
remains fatal to the machine. A page its pager failed raises none in the one
routine that [recovers from it](#recovering-from-a-failed-page).

A fault in the kernel itself panics, with one exception: on x86_64,
`readMsrSafe` ([arch/msr.h](arch/x86_64/include/arch/msr.h)) reads a
model-specific register CPUID cannot vouch for, and the general protection
fault a missing register raises resumes it to report the failure. Its one
`rdmsr` is the only instruction the handler resumes past.

## Stages

An exception is offered to up to four channels in turn, each a *stage* of the
faulting process:

1. **Debugger, first chance**, if a debugger channel exists.
2. **Process**: the process's own handler, which the C library runs for
   `sigaction`. A thread named as serving this stage skips it, so its own
   faults cannot wait for themselves.
3. **Debugger, second chance**, if its channel was created with
   `kExceptionSecondChance`.
4. **Supervisor**: the Loader, for every process it starts. Before this stage
   the kernel suspends the process's other threads, so a crash handler sees
   what the fault left and nothing runs on state it corrupted.

Each stage's message carries an `ExceptionHandle`. While it exists the thread
stays stopped; `exceptionResolve` decides it (`kResume`, `kPass` or
`kTerminate`), and closing the handle any other way passes it: closing it from
the table, dropping the message unread, closing the channel, or ending the
holder's process. Resuming without changing anything runs the faulting
instruction again, so a handler that changed a page's protection resumes the
same access. If every stage passes, or one decides `kTerminate`, the process
ends and the kernel logs the report
[Locating a fault](../library/loader.md#locating-a-fault) describes. It ends as
the signal a POSIX system raises for the exception would end it, so
`waitpid()` reports a crash as one: `SIGSEGV` for a page or general protection
fault, `SIGBUS` for a page its pager failed or an alignment fault, `SIGILL`,
`SIGTRAP` and `SIGFPE` (`exceptionExitCode` in
[exception.h](../common-include/base/system/exception.h)). A software exception
ends it with the code `exceptionRaise` was given. An exception that is resumed
is not logged.

The whole process ends, never just the faulting thread: what a fault leaves
inconsistent is shared between threads. There is no resolution that ends one
thread.

The faulting thread waits in the kernel's exception handler, at passive level
and holding no locks, on the exception object. A thread asked to terminate
while it waits stops waiting and ends at its trap return; resolving its
exception afterward returns `kAlready`. A thread already being terminated when
it faults is not offered to anyone.

## Recovering from a failed page

A file is read by copying from its mapping, so a page the file system cannot
supply is found out by a load instruction, which has no way to return an error.
A process therefore has one routine that recovers from such a page, named with
`exceptionSetRecovery`: when a load or store in it needs a page the pager fails,
the kernel resumes the thread at the routine's recovery address with the pager's
error and the address in the two registers a function returns a pair in, and
offers no stage an exception. Only a page a pager failed recovers. A bad pointer
passed to the routine raises an exception as anywhere else, as does an
instruction fetch.

The base library names its own copy before the program runs, and `copyMapped`
([base/mapped.h](../user-include/base/mapped.h)) is how anything uses it: it
returns how many bytes were copied and why the rest were not. The copy is
assembly ([x86_64](../library/base/arch/x86_64/copy.S),
[aarch64](../library/base/arch/aarch64/copy.S)), since the recovery finds every
register and the stack as the instruction that faulted had them. After a failure
`copyMapped` copies again a page at a time up to the page that failed, which is
how it knows what was copied. `read()` and `pread()` copy with it
([reads that fail](../services/files.md#reads-that-fail)).

This is how the Linux kernel recovers its own copies to and from user memory,
through a table of the instructions that may fault, done here for a routine in
ring three. A copy that succeeds makes no system call and checks nothing. The
alternatives cost every read something, or cannot be shared: a system call to
make the copy costs an entry to the kernel, and a `SIGBUS` handler, which is how
programs recover on Linux and macOS, starts the dispatcher thread and takes the
one handler the program may want.

## Channels and rights

`exceptionChannelCreate` returns the read end of one stage's channel; the kernel
holds the write end and writes to it past the queue's limits, since each thread
has at most one exception outstanding. One channel per stage: another is
`kExists` until the first's reader closes it. Teardown releases the kernel's
ends, which is how a reader learns the process has gone (`kSignalPeerClosed`).

| Right | Grants |
|---|---|
| `ProcessRights::kControl` | Creating threads, writing memory (`processWriteMemory`), thread handles that can write registers, the process and debugger stages, and resuming. Each lets the holder run code as the process. |
| `ProcessRights::kInspect` | Reading memory (`processReadMemory`), the labeled regions (`processRegions`), thread handles that can suspend and read (`processThread`), suspending the process (`processSuspend`), and the supervisor stage, whose exceptions can be resumed only with `kControl` as well. |
| `ProcessRights::kSuspend` | Suspending the process (`processSuspend`) and nothing else, as a shell stops a job; `Loader.launch` gives it to the launcher. |
| `ThreadRights::kSuspend`, `kReadState`, `kWriteState` | `threadSuspend`, `threadReadState`, `threadWriteState`. |
| `ExceptionRights::kResume` | Resuming the exception. Given only for a channel made through a handle with `kControl`; a holder forwarding an exception for inspection drops it with `handleReplace`. An exception handle has no `kDuplicate`, so one holder decides it. |

The reserved `kCurrentProcess` and `kCurrentThread` carry every right, so a
process can always handle its own exceptions and read its own threads.

## Suspension and thread state

`threadSuspend` and `processSuspend` return a `SuspendHandle`; the thread, or
every thread of the process including ones created while it lasts, runs no
ring-three instruction until every suspension is closed. They return at once.
A thread's `kSignalSuspended` is set once it is stopped: held in an exception,
or suspended and either parked at its trap return, blocked in a call, or not
yet started. A running thread is interrupted with the scheduler interrupt and
parks on its way back to ring three, where the trap return already checks for
termination; a thread blocked in a call stays blocked and counts as stopped,
since it cannot reach ring three without stopping.

`threadReadState` copies a stopped thread's general registers, vector registers
or single-step setting (`ThreadStateKind`); `threadWriteState` replaces them.
Both need the thread stopped, and writing needs it stopped where it next
returns to ring three: a thread suspended while blocked in a call reads as it
entered the call, with the call's result once it returns, and refuses writes
with `kNotReady` until then. A thread may read and write its own state, which
is its state as it entered the call.

Every entry from ring three records the trap frame it built, so a stopped
thread's state is always one frame: both architectures save every general
register there, the callee-saved ones included. Writes are checked before they
are applied:

- x86_64: `rip` and the thread pointer must be canonical user addresses; only
  the arithmetic flags, `DF`, `TF`, `AC` and `ID` are taken from `rflags`, with
  `IF` forced on; `mxcsr` may not set bits the processor's MXCSR mask reserves.
  A thread whose state was written leaves through `iretq` rather than
  `sysretq`, which would replace `rcx` and `r11` and load `rflags` from `r11`.
- aarch64: `pc` and the thread pointer must be user addresses; only NZCV is
  taken from `pstate`, so the thread stays in EL0t with interrupts unmasked.

`threadContinue` is a thread replacing its own general and vector state and
returning to ring three with it, which the C library's signal handlers return
through. Its result is not stored over the state it loaded.

### Single step and breakpoints

`kSingleStep` state raises a `kSingleStep` exception after each instruction
while it is set. On x86_64 it is the trap flag in the thread's `rflags`. On
aarch64 the trap return arms software step for a thread with the setting
(MDSCR_EL1.SS, and SPSR_EL1.SS for one instruction), writing MDSCR_EL1 only
when it changes; exception setup clears the OS lock, which otherwise disables
the step exception.

`int3` reports the program counter after itself; `brk` reports the `brk`, so a
handler resuming past one adds four. On x86_64 the `int3` gate has privilege
level three, so ring three's `int3` is a breakpoint rather than a general
protection fault.

## Memory and regions

`processReadMemory` and `processWriteMemory` copy through a kernel buffer a
page at a time and report how much they copied, stopping at the first page they
cannot reach. Pages are produced as the process's own access would, except that
a page its pager has not supplied is asked for, and waited for, only through a
handle with `kControl`: a debugger sets breakpoints in code the program has not
run yet, and a crash reporter, which may only inspect, cannot wait on a pager
that is itself stopped. A thread serving a pager never waits for one. A debugger
of a pager that reads memory the stopped pager itself serves waits for good.
Writing reaches pages the process may write and, for a debugger setting
breakpoints, pages of copy-on-write spans it may not: the reservation gets a
private copy with the span's own permissions, as a write fault would make. A shared pageset mapping the process may not write is refused, and so is
a page mapped executable unless the writer may make executable memory itself
(see [executable memory](../library/loader.md#executable-memory)), so a debugger is
a program granted `jit`. The code of a program the Loader starts for a debugger
(`Loader.launch`'s `debug`) is mapped copy-on-write rather than shared, so it can
be written; see [Image placement](../library/loader.md#image-placement-and-relocation).
On aarch64 written code is cleaned from the data cache and the instruction caches
are invalidated.

`processRegions` lists the labeled reservations, the names and load biases the
kernel's fault reports use, which is a crash reporter's module list, as the
[crash reporter's](../services/crashreporter.md#capturing) is.

## The C library

[faults.cpp](../library/base/faults.cpp) builds `sigaction` for `SIGSEGV`,
`SIGBUS`, `SIGILL`, `SIGFPE` and `SIGTRAP` on the process stage. The first
`sigaction` installing a handler for one of them starts a dispatcher thread that
serves the stage, and waits until it does. For each exception the dispatcher
picks the signal and `si_code` Linux would, and:

- with no handler (the default, or ignored, which would only fault again),
  passes it on;
- otherwise writes Linux's `siginfo_t` and `ucontext_t` on the faulting thread's
  stack, below the x86_64 red zone, or on its alternate stack if the action has
  `SA_ONSTACK` and `sigaltstack` set one; points the thread at a trampoline that
  calls the handler; and resumes it. Returning from the handler resumes the
  thread with the `ucontext_t` as the handler left it, through
  `threadContinue`. The trampoline's return address is the faulting program
  counter, and on x86_64 its frame pointer, like aarch64's, is the faulting
  code's, so a stack trace taken in the handler walks on into the code that
  faulted and through callers that keep frame pointers.

The frame is written with `processWriteMemory`, so a stack overflowed into its
guard page fails the write rather than faulting the dispatcher, and the
exception goes on. `<abi-bits/signal.h>` has Linux's `mcontext_t` layouts, so
code reading `uc_mcontext.gregs[REG_RIP]` or `uc_mcontext.pc`, as V8's trap
handler does, works unchanged. `SA_RESETHAND` is honored; the signal mask and
`SA_NODEFER` have nothing to act on. The dispatcher reads another thread's
alternate stack through that thread's pointer, since the base library's
thread-local block is at the same offset from every thread's pointer.

A signal with no handler whose default ends the program, raised by `raise()`,
`kill()` of itself or `abort()`, is raised as a software exception with the
signal as its code first, so a crash handler sees where it happened. Raised
from a fault's handler, as Chromium's raises the fault's signal again once it
has printed a stack trace, the exception's data is the fault's program counter
and address, which the Loader's report names. Unhandled,
the process then ends as that signal ends one (`signalledExitCode` in
[process.h](../common-include/base/system/process.h)), which `waitpid()` reports
with `WIFSIGNALED`.

A handled fault costs the exception, a switch to the dispatcher, its state calls
and a switch back, then `threadContinue`. That suits a WebAssembly trap or an
occasional fault, not a collector taking a fault per write.

## The Loader as supervisor

The Loader creates each process's supervisor channel before its first thread,
so no exception escapes it ([loader.cpp](../services/loader/loader.cpp),
`LoaderService::supervise`). An exception that reaches it goes to the process's
crash handler if it has one: a channel its launcher gave `Loader.launch`'s
`crashHandler`, or one it gave `Loader.setCrashHandler` itself. The handler
receives the exception channel's message with a second handle, the process with
`kObserve`, `kInspect` and `kTerminate`, and the exception without `kResume`;
deciding or dropping it ends the process, and the Loader ends a process its
handler leaves for 30 seconds. With no handler, the exception goes the same way,
with no deadline, to the [crash reporter](../services/crashreporter.md), which names every thread's frames,
logs them and writes a text report and a minidump. Before that service is running, and for its own
crashes, the Loader logs where each thread was, by region label and with its name
if it was given one, and ends the process. See
[loader.capnp](../services/loader/loader.capnp).

`Loader.launch` gives its caller a process handle that can wait for the process,
read its exit code and end it. With `debug`, the handle has every right and the
reply carries a suspension the Loader took before the first thread started, so
a debugger can create its channel before the program's first instruction.

The kernel's first process, the Loader, has no supervisor: an exception no
earlier stage resumes ends it.

## Testing

`tools/run.py test <arch> --headless` runs `exceptions` in
[exceptions.cpp](../apps/testsuite/exceptions.cpp), whose scenarios each run in
a child: an in-process handler resuming after a protection change and after
changing registers, passing, ending, a software exception, and a fault in the
serving thread; from another process, suspension with both threads stopped and
the counter frozen, rights refused through `kInspect`, memory read and written,
a debugger attached before the child starts that rewrites registers and single
steps past a breakpoint, and a crash handler given a fault with the other
thread suspended; and `sigaction` for a write barrier, a skipped instruction, a
breakpoint with `SA_RESETHAND`, a stack overflow on an alternate stack, a
signal with no handler, and `abort()`. `debug traps in ring three` checks that
a breakpoint and an x86_64 single step end the process. `tools/faults.py`
recognizes the deliberate reports these leave.

`crashes` checks what the [crash reporter](../services/crashreporter.md#testing) records
of a child's fault.

`debugger` in [debugger.cpp](../apps/testsuite/debugger.cpp) debugs a child
through [lldb-server](../ports/lldb/README.md), which sets a breakpoint in code
the child has not run, so it writes another process's code, through a
copy-on-write span the Loader made, from a page its pager had not yet supplied.

`useMappedCopies` in [mappedcopies.cpp](../apps/testsuite/mappedcopies.cpp)
checks `copyMapped`'s copies of every small size and alignment, and has a pager
of its own fail pages under copies that reach them from either side.

## Limitations

- Hardware breakpoints and watchpoints, and thread start and exit notices for
  debuggers, are not implemented.
- A thread blocked in a call cannot have its state written until the call
  returns, its single-step setting included, so a debugger cannot step a thread
  it stopped there until the call returns; restarting interrupted calls, as
  Fuchsia does, is the alternative.
- Who may attach a debugger to a running process it did not launch is not
  decided: only the Loader holds the rights to do so. The crash reporter gives a
  debugger a crashed process to read, with the rights a crash handler has
  ([debugging a crash](../services/crashreporter.md#debugging-a-crash)).

