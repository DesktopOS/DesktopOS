# Proposal: exceptions, thread inspection and crash supervision

Status: proposed, 2026-10-14; none of the calls, rights, objects or Loader
behavior below exist. The [current behavior](#current-behavior) section
describes the implementation at the time of writing.

DesktopOS has no POSIX signals and no `fork`, by decision. Signals were also the
only mechanism Unix programs have for handling a fault, and nothing has replaced
them: a fault in ring three ends the process. This proposal adds that missing
mechanism in the kernel's own terms (objects, handles, rights and channels),
following Fuchsia's exception channels. It covers the in-process handling a JIT
needs, the out-of-process inspection a crash reporter, debugger or sampling
profiler needs, the authority over both, and how the C library offers the
synchronous part of `sigaction` on top of it. Asynchronous signals (`SIGINT`,
`SIGTERM`, `SIGCHLD`, timers) remain out of scope.

## Current behavior

- **Faults end the process.** A ring-three exception the kernel cannot resolve
  is logged and ends the whole process with exit code -1:
  `terminateOrPanic` and `pageFaultHandler` in
  [x86_64](arch/x86_64/exception.cpp) ([page faults](arch/x86_64/paging.cpp)) and
  [aarch64](arch/aarch64/exception.cpp). The report names the reservation
  holding the program counter and fault address; see
  [Locating a fault](../library/loader.md#locating-a-fault). The comment there
  gives the reason the process ends rather than the thread: whatever the fault
  left inconsistent is shared with the other threads.
- **Two x86_64 traps panic from ring three.** `breakpointHandler` and
  `debugHandler` panic unconditionally. `int3` in ring three does not reach
  `breakpointHandler`, because the gate's privilege level is zero
  ([init.cpp](arch/x86_64/init.cpp)), so it is reported as a general
  protection exception. But a program can set the trap flag with `popf`, and
  the single-step trap that follows arrives at `debugHandler` from ring three
  and panics the machine. This needs fixing regardless of this proposal.
- **sigaction only records handlers.**
  [sysdeps.cpp](../library/base/mlibc/sysdeps.cpp) stores the action; a handler
  runs only for terminal events turned into `SIGINT`/`SIGWINCH` and for signals
  the program raises at itself ([signal.h](../user-include/base/signal.h)).
  `abort()` reaches `kill` and exits with 128 + `SIGABRT` without anything
  recording where it happened.
- **No thread or memory inspection.** `threadList` returns IDs, which by design
  cannot be turned into handles ([process.h](../common-include/base/system/process.h)).
  No call suspends a thread, reads or writes its registers, or reads another
  process's memory.
- **The x86_64 frame is partial.** The trap frame holds the caller-saved
  registers and the XSAVE area; `rbx`, `rbp` and `r12`–`r15` are not saved on
  entry, so nothing can read a stopped thread's full register set
  ([context.h](arch/x86_64/include/arch/context.h)). The aarch64 frame already
  saves `x0`–`x30` ([context.h](arch/aarch64/include/arch/context.h)).
- **Launchers get every right.** The Loader's `launch` reply duplicates the
  child's process handle with `ProcessRights::kAll`, `kCreateThread` included
  ([loader.cpp](../services/loader/loader.cpp)), although the comment there
  says the caller needs it to wait and read the exit code, which needs no right.

## Consumers

| Consumer | What it needs |
|---|---|
| V8 WebAssembly trap handler | A guard-page fault in Wasm code handled synchronously: its POSIX handler ([handler-inside-posix.cc](https://chromium.googlesource.com/v8/v8/+/refs/heads/main/src/trap-handler/handler-inside-posix.cc)) checks a thread-local guard, that the fault was kernel-generated, and that the address and program counter are covered, then rewrites the program counter to a landing pad and puts the faulting pc in a register (`r10` on x64, `x16` on arm64). Without a handler V8 emits explicit bounds checks, which is slower but correct. |
| Crash reporting (Crashpad) | From another process: learn of the crash before the process is gone, keep its threads stopped, read every thread's registers and stack, read memory and the list of loaded objects, then let it end. Crashpad already has backends for Mach exception ports and Fuchsia exception channels, which are this shape. |
| Debuggers | Attach, stop and resume threads, read and write registers and memory, software breakpoints, single step; later hardware breakpoints and thread start/exit events. |
| Sampling profilers | Suspend a thread, read its registers (and copy its stack), resume. V8's `libsampler` does this on Windows and Fuchsia, and Chromium's stack sampler on Windows and macOS, rather than with `SIGPROF`. |
| Ports with fault handlers | `sigaction(SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGTRAP)` with an `SA_SIGINFO` handler that reads `siginfo_t` and may change the `ucontext_t`. |
| Every program | `abort()` and `__builtin_trap()` (Chromium's `CHECK`) reaching a crash reporter rather than only an exit code. |

## Prior designs

**Fuchsia** delivers each exception as a message on an *exception channel*,
created on a thread, process or job with `zx_task_create_exception_channel`.
The message carries a `zx_exception_info_t` and an *exception handle*. While
that handle exists the faulting thread stays stopped; closing it passes the
exception to the next channel (`ZX_EXCEPTION_STATE_TRY_NEXT`, the default) or,
after setting `ZX_PROP_EXCEPTION_STATE` to `ZX_EXCEPTION_STATE_HANDLED`, resumes
the thread. The order is the process debugger channel, the thread channel, the
process channel, the process debugger again if it asked for
`ZX_EXCEPTION_STRATEGY_SECOND_CHANCE`, then each enclosing job's channel up to
the root. If nobody handles it the process is killed with
`ZX_TASK_RETCODE_EXCEPTION_KILL`. Registers are read and written with
`zx_thread_read_state`/`zx_thread_write_state`, allowed only while the thread
is suspended or held in an exception; `zx_task_suspend` returns a suspend token
whose closing resumes the task. The system crash service holds the root job's
channel, so every unhandled crash reaches it. See
[Exceptions](https://fuchsia.dev/fuchsia-src/concepts/kernel/exceptions).

**Windows** runs exception dispatch on the faulting thread. The kernel copies
the exception record and `CONTEXT` to the user stack and resumes at
`ntdll!KiUserExceptionDispatcher`, which calls vectored handlers
(`AddVectoredExceptionHandler`) and then frame-based handlers. A handler returns
`EXCEPTION_CONTINUE_EXECUTION`, after which `NtContinue` loads the possibly
modified context, or `EXCEPTION_CONTINUE_SEARCH`. An attached debugger is asked
first and again if nothing handles it (first and second chance, through the
debug port), and Windows Error Reporting gets what is left. Thread inspection is
`SuspendThread` and `GetThreadContext`/`SetThreadContext`.

**What this proposal takes:** Fuchsia's structure (exceptions as objects
delivered over channels, handled by a thread that is not the faulting one, with
authority following handle rights, and register access only on a stopped
thread). It does not take on-thread kernel dispatch, which is Windows' and
POSIX's model; see [alternatives](#alternatives-considered). The C library
gets on-thread semantics for ports by redirecting the faulting thread in user
space.

DesktopOS has no jobs, and this proposal does not add them. The Loader creates
every process after the first and already holds each one's handle, so it fills
the job's role: it holds every process's *supervisor* channel.

## Model

An exception stops the faulting thread and offers it to up to four handlers in
turn. Each is a channel the kernel writes to; the reader receives an exception
object and decides what happens.

1. **Debugger, first chance**, if a debugger channel exists.
2. **Process**, the in-process handler, if a process channel exists, and unless
   the faulting thread is the one that channel names as serving it.
3. **Debugger, second chance**, if the debugger channel asked for one.
4. **Supervisor**, if one exists: the Loader, for every process it starts.
   Before this stage the kernel suspends the process's other threads, so what
   a crash reporter captures is what the fault left, and code does not keep
   running on state the fault corrupted. That keeps the guarantee the current
   kernel comment gives for ending the whole process.
5. **Default**: end the process with the exception's exit code and log the
   report the kernel logs today, so `tools/faults.py` keeps working.

Each stage either resumes the thread (it fixed the cause, or changed the
registers), passes the exception on, or ends the process. Resuming without
change re-executes the faulting instruction, so a handler that only changed
memory protection, as a write barrier does, resumes the same access. There is
no resolution that ends only the thread, for the reason the current comment
gives.

The other threads keep running during stages 1 to 3: the in-process handler is
one of them. A handled exception is not logged; a Wasm out-of-bounds trap is
normal execution.

Faults a system call takes on a user pointer stay what they are today: the call
returns `kFault` and no exception is raised. Policy terminations (a page limit
reached at a fault, the out-of-memory killer, `processTerminate`) are not
exceptions either; a supervisor sees them as the process's exit.

### Where the thread waits

The faulting thread records the exception in the fault handler and waits at
its return to ring three, the point where `end_exception` and the system call
exit already check for termination ([kernel.S](arch/x86_64/kernel.S)). There
the thread holds no kernel locks and has nothing of the kernel's on its stack,
and termination already works. Suspension uses the same point. A thread ended
while it waits (by its process ending or `processTerminate`) ends there, and
resolving its exception afterwards returns `kAlready`.

## Kernel interface

Names follow the existing headers; everything here is proposed.

### Exception objects and channels

```cpp
// common-include/base/system/exception.h (proposed)

enum class ExceptionType : uint32_t {
  kPageFault,             // an access no mapping allows, or a page its pager failed
  kGeneral,               // x86_64 #GP and #SS, including non-canonical addresses
  kUndefinedInstruction,  // #UD; aarch64 unknown-reason and illegal-state classes
  kBreakpoint,            // int3, brk
  kSingleStep,            // x86_64 #DB with DR6.BS; aarch64 software step
  kAlignment,             // #AC; aarch64 alignment faults, pc and sp alignment
  kArithmetic,            // #DE, #MF, #XM; aarch64 trapped floating point
  kSoftware,              // raised by exceptionRaise, for abort() and similar
};

enum class ExceptionAccess : uint32_t { kNone, kRead, kWrite, kFetch };

// The message body. Followed in the same message by one ExceptionHandle.
struct ExceptionReport {
  ExceptionType type;
  ExceptionAccess access;
  uint64_t processId;
  uint64_t threadId;
  uint64_t pc;            // as the architecture reports it; see "Architecture specifics"
  uint64_t address;       // the fault address, or zero where the hardware gives none
  uint64_t syndrome;      // x86_64: vector << 32 | error code; aarch64: ESR_EL1
  int32_t pagerError;     // a pager's SystemCallError for a failed page, else success
  uint32_t code;          // kSoftware: the raiser's code
  uint64_t data[2];       // kSoftware: the raiser's data
};

enum class ExceptionStage : uint32_t { kProcess, kDebugger, kSupervisor };

// Options for exceptionChannelCreate.
inline constexpr uint32_t kExceptionSecondChance = 1u << 0;  // debugger only

// Creates the channel for one stage and returns its read end; the kernel holds
// the other. One per stage per process: a second is kExists until the first is
// closed. `serving` is the thread that reads a kProcess channel, whose own
// exceptions skip that stage; invalid for the other stages.
//
// kProcess and kDebugger need ProcessRights::kControl, kSupervisor needs
// kInspect. Exceptions from a channel made through a handle without kControl
// cannot resume the thread.
SystemCall SystemCallError exceptionChannelCreate(ProcessHandle process, ExceptionStage stage,
                                                  uint32_t options, ThreadHandle serving,
                                                  ChannelHandle *channel);

// A handle to the faulting thread, stopped while the exception is held:
// kObserve and kReadState, with kSuspend and kWriteState as well if the
// exception has kResume.
SystemCall SystemCallError exceptionThread(ExceptionHandle exception, ThreadHandle *thread);

enum class ExceptionResolution : uint32_t { kResume, kPass, kTerminate };

// Decides the exception and closes the handle. kResume needs kResume. Closing
// the handle any other way, including by closing the channel with the message
// unread or ending the reader's process, is kPass.
SystemCall SystemCallError exceptionResolve(ExceptionHandle exception,
                                            ExceptionResolution resolution);

// Raises a kSoftware exception on the calling thread. Returns if a handler
// resumes it; otherwise the process ends with `exitCode`.
SystemCall SystemCallError exceptionRaise(uint32_t code, const uint64_t data[2], long exitCode);
```

`ObjectType::kException` is new. `ExceptionRights` has `kTransfer`, `kObserve`
and `kResume`, but no `kDuplicate`: one holder decides, as with Fuchsia's
non-copyable exception handle. A holder that forwards an exception for
inspection only uses `handleReplace` to drop `kResume` first.

The kernel writes at most one message per thread at a time, so a channel's
queue holds at most one exception per thread; these writes are charged to the
faulting process and are not refused for a full queue. The reader watches the
channel with `objectWaitAsync`, as it would any channel.

### Rights

| Right | Grants |
|---|---|
| `ProcessRights::kInspect` (new) | `processThread` with read-only rights, `processReadMemory`, `processRegions`, `processSuspend`, a supervisor channel. Reading memory reveals everything the process holds in it, so this is close to `kControl` in what it exposes, but it cannot change the process. |
| `ProcessRights::kControl` (renames `kCreateThread`) | Everything `kInspect` grants, plus thread handles with write rights, `processWriteMemory`, the process and debugger channels, and resuming exceptions. Creating a thread already lets its holder act as the process, which is what writing memory or registers allows too, so one right covers them. |
| `ThreadRights::kSuspend` (new) | `threadSuspend`. |
| `ThreadRights::kReadState` (new) | `threadReadState`. |
| `ThreadRights::kWriteState` (new) | `threadWriteState`. |

`kCurrentProcess` and `kCurrentThread` keep every right, so a process can
always handle its own exceptions and inspect its own threads.

### Threads and suspension

```cpp
// Stops a thread at its next return to ring three. The thread stays stopped
// while any suspend handle to it exists. Needs kSuspend.
SystemCall SystemCallError threadSuspend(ThreadHandle thread, SuspendHandle *suspension);

// Suspends every thread of the process, including threads it creates while
// the handle exists. Needs kInspect.
SystemCall SystemCallError processSuspend(ProcessHandle process, SuspendHandle *suspension);

enum class ThreadStateKind : uint32_t { kGeneral, kVector, kDebug, kSingleStep };

// Copies a stopped thread's state. kNotReady while it is still running: wait
// for kSignalSuspended. Needs kReadState.
SystemCall SystemCallError threadReadState(ThreadHandle thread, ThreadStateKind kind,
                                           void *buffer, size_t size);

// Replaces a stopped thread's state, validated as below. kNotReady unless the
// thread is stopped at a return to ring three or held in an exception. Needs
// kWriteState.
SystemCall SystemCallError threadWriteState(ThreadHandle thread, ThreadStateKind kind,
                                            const void *buffer, size_t size);

// Loads the calling thread's general and vector state and returns to ring
// three with it: the C library's equivalent of sigreturn. Validated as
// threadWriteState validates.
[[noreturn]] SystemCall void threadContinue(const ThreadGeneralState *general,
                                            const ThreadVectorState *vector);
```

A new thread signal, `kSignalSuspended` (bit 7, the first of the kernel's
reserved bits), is set while the thread is stopped for a suspension or an
exception. `ObjectType::kSuspend` is new; it has no operations but closing.

A suspended thread that is running is interrupted with the existing
inter-processor interrupt and stops on its way back to ring three. A thread
blocked in a wait is reported stopped at once and its wait continues: its
state is readable (the program counter after the system call instruction, and
the call's arguments), which is what a crash report or a profile wants, but
writes return `kNotReady` until the wait completes and the thread reaches ring
three's boundary, where it then stops. This avoids Fuchsia's restartable
system calls, whose difficult case here would be `channelCall` (the write has
happened, so restarting must not repeat it). If debuggers need to redirect a
thread blocked in a wait, restarting is the extension: deadlines are already
absolute, which most waits need for a restart to be correct.

### Process threads, memory and layout

```cpp
// A handle to one of the process's threads, by the ID threadList reports.
// Rights beyond kObserve, kSuspend and kReadState need kControl. Needs kInspect.
SystemCall SystemCallError processThread(ProcessHandle process, uint64_t threadId,
                                         ThreadRights rights, ThreadHandle *thread);

// Copies from another process's memory. Pages a pager would have to supply are
// not requested: the copy stops there and reports what it read, so a crash
// reporter cannot hang on a pager that is itself stopped or dead. Needs kInspect.
SystemCall SystemCallError processReadMemory(ProcessHandle process, uintptr_t address,
                                             void *buffer, size_t *size);

// Writes into another process's memory, including read-only and executable
// mappings (through a private copy of the page), for breakpoints. On aarch64
// the kernel cleans and invalidates the written range from the caches so
// instruction fetch sees it. Needs kControl.
SystemCall SystemCallError processWriteMemory(ProcessHandle process, uintptr_t address,
                                              const void *buffer, size_t *size);

// Lists the process's labelled reservations: name, start, size and load bias,
// the same labels the kernel's fault reports use. A crash reporter's module
// list. Needs kInspect.
SystemCall SystemCallError processRegions(ProcessHandle process, uintptr_t after,
                                          RegionEntry *entries, size_t *count);
```

The address space's `fault` already takes `allowPager`, which is what
`processReadMemory` needs. Build IDs for symbolization are read from each
object's notes through `processReadMemory`. The C library's object list (what
`dl_iterate_phdr` walks, in [dynamic.cpp](../library/base/mlibc/dynamic.cpp)) is
in process memory too, but reading it means trusting the crashed process's own
data structures, which `processRegions` does not.

## Authority and launch

| Holder | How it gets authority | Stage |
|---|---|---|
| The process itself | Its reserved process handle | Process channel; the C library owns it (below) |
| The Loader | Creates the process and keeps `kAll` | Supervisor channel, created before the first thread starts, so no exception escapes it |
| The launcher | Its handle from `launch` | Asks the Loader to route its child's unhandled exceptions to it; debugs its child if it asked for a debuggable launch |
| A crash service | Exceptions and `kInspect` process handles the Loader forwards | Inspects; resolves by passing or ending the process |
| A debugger | `kControl` over the process, from the launcher or a later attach | Debugger channel |

The supervisor channel belongs to the Loader because the Loader already owns
every process's lifetime: it creates them, and `endPrograms` ends them at
shutdown ([loader.capnp](../services/loader/loader.capnp)). The
Loader watches every supervisor channel on its port and routes each exception
to the first of:

1. A handler the launcher supplied at `launch`, for that child. Chromium's
   browser would pass its Crashpad handler's channel for each renderer.
2. A handler the process registered for itself over its Loader connection,
   which is already per-process, so it cannot name another. The browser
   registers its own Crashpad handler this way.
3. The system crash service, if one is running.
4. Nobody: the Loader resolves with `kTerminate`.

The Loader forwards the exception without `kResume`, with a process handle of
`kObserve | kInspect | kTerminate`. It waits a bounded time for the handler
and then ends the process itself, so a missing or hung handler cannot leave a
crashed process suspended. A handler is a Cap'n Proto interface:

```capnp
# Proposed.
interface ExceptionHandler {
  # The process's other threads are suspended. Resolving the exception, or
  # dropping it, ends the process.
  report @0 (exception :UInt32 $Rpc.handle(exception),
             process   :UInt32 $Rpc.handle(process),
             report    :Data) -> ();
}
```

`launch` changes:

- The reply's process handle gets `kObserve | kTerminate | kDuplicate |
  kTransfer` rather than `kAll`, which is what the existing comment says it is
  for.
- `crashHandler :UInt32 $Rpc.handle(channel)` routes the child's unhandled
  exceptions (item 1 above).
- `debug :Bool` returns the handle with `kInspect | kControl` and the initial
  thread not yet started, with `kStart`, so a debugger can create its channel
  before the first instruction runs. Whether every launcher may ask for this,
  or only one whose manifest declares it, is a policy decision for the Loader;
  a launcher had `kCreateThread` over its child until now, so allowing it
  removes nothing that existed.

Attaching a debugger to a process the debugger did not launch needs `kControl`
from whoever holds it, which is the Loader; an `attach` call restricted to a
declared debugger service, with user consent, is the likely shape but is not
designed here.

The kernel's first process (the Loader itself) has no supervisor; its
exceptions take the default and end it, as they do today.

## In-process handling and the C library

The C library owns the process channel and offers it to programs as
`sigaction`. Most ports then need no change, and V8's POSIX trap handler runs
as written.

**Dispatcher thread.** The first `sigaction` that installs a handler for
`SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE` or `SIGTRAP` creates the process
channel, naming a dispatcher thread as its serving thread, and starts that
thread. It waits on the channel, allocates nothing after start-up, and takes no
lock another thread could hold when it faulted: the faulting thread may be
inside the allocator or the descriptor table. A fault in the dispatcher itself
skips the process stage, so it reaches the supervisor rather than deadlocking.

**Mapping.** The dispatcher turns each report into a signal and `si_code`:

| Exception | Signal |
|---|---|
| `kPageFault`, no mapping | `SIGSEGV`, `SEGV_MAPERR` |
| `kPageFault`, protection | `SIGSEGV`, `SEGV_ACCERR` |
| `kPageFault`, pager failed the page (an I/O error on a mapped file) | `SIGBUS`, `BUS_ADRERR` |
| `kAlignment` | `SIGBUS`, `BUS_ADRALN` |
| `kGeneral` | `SIGSEGV`, `SI_KERNEL`, address zero, as Linux reports a non-canonical access |
| `kUndefinedInstruction` | `SIGILL`, `ILL_ILLOPC` |
| `kArithmetic` | `SIGFPE`, `FPE_INTDIV` or the floating point code from MXCSR/FPSR |
| `kBreakpoint`, `kSingleStep` | `SIGTRAP`, `TRAP_BRKPT`, `TRAP_TRACE` |

If the signal's action is the default or ignored, the dispatcher passes the
exception on. Ignoring a synchronous fault would re-execute it forever, so
`SIG_IGN` passes too, which ends the process as Linux does.

**Running the handler on the faulting thread.** Otherwise the dispatcher
builds a `siginfo_t` and `ucontext_t` (from `threadReadState`) on the faulting
thread's stack, below the 128-byte red zone on x86_64, or on its alternate
stack if the action has `SA_ONSTACK` and `sigaltstack` set one (recorded in the
thread's control block; the dispatcher finds it through the faulting thread's
thread pointer). It sets the thread's registers to call a library trampoline
with the three handler arguments, and resumes the exception. The trampoline
calls the handler, then `threadContinue` with the `ucontext_t`, including
whatever the handler changed. If the frame cannot be written (a stack overflow
with no alternate stack) the dispatcher passes the exception, which is what
Linux's result amounts to.

`<abi-bits/signal.h>` in [library/base/mlibc](../library/base/mlibc/include/abi-bits/signal.h)
is a copy of mlibc's Linux ABI, so `mcontext_t` already has Linux's layout on
both architectures. Code that reads `uc_mcontext.gregs[REG_RIP]` or
`uc_mcontext.pc`, as V8 does, works unchanged. Handlers run synchronously on
the faulting thread, as on Linux, with the same restrictions on what they may
call. `SA_RESETHAND` is applied by the library; `SA_NODEFER` and the signal mask
have nothing to act on, since nothing is delivered asynchronously.

V8's fallback when a fault is not its own is to restore the previous action and
return, so the fault happens again; the second time the dispatcher finds the
default action and passes it to the supervisor. V8 also requires
`si_code > 0`, which the mapping gives every kernel-raised exception.

**abort.** With no `SIGABRT` handler, `abort()` calls `exceptionRaise` with
exit code 128 + `SIGABRT`, so a crash handler captures it with every thread's
state. If nothing resolves it, the exit status is what it is today.

**Cost.** A fault handled this way takes the exception, a switch to the
dispatcher, two state calls and a resolve, a switch back, and `threadContinue`.
That suits a Wasm trap, which ends the Wasm call, and occasional faults. It
does not suit programs that take a fault per write, such as a collector using
page protection as a write barrier; [on-thread dispatch](#alternatives-considered)
is the remedy if one matters. Measure on both architectures before relying on
any figure.

A native program, or a port adapted to it, can read the process channel
directly instead, for instance V8's embedder-driven mode, where the embedder
calls V8's trap check itself.

## Out-of-process use

**Crash capture.** A handler receives the exception with every other thread
already suspended. It gets the faulting thread from the exception and the
others with `processThread`, reads their state, reads their stacks with
`processReadMemory` and the module list with `processRegions`, writes a dump,
and resolves (or drops) the exception, ending the process. Crashpad's Fuchsia
backend is the closest model for a native backend. A first system crash service
need not write minidumps: logging every thread's registers and a stack scan in
the form `tools/faults.py` already reads would make every crash in the test
suite diagnosable.

**Debuggers.** The debugger channel, register and memory writes, software
breakpoints (`int3`, `brk`) and single step are the minimum for an
`lldb-server` port. Hardware breakpoints and watchpoints (`kDebug` state) and
thread start and exit notices on the debugger channel come later.

**Sampling profilers.** `threadSuspend`, wait for `kSignalSuspended`,
`threadReadState`, copy the stack with `processReadMemory` (or directly, in the
same process), close the suspension. The sampler must not take locks the
suspended thread may hold, the same rule Chromium's sampler follows on other
platforms. Kernel-side sampling through the [trace facility](../library/trace.md)
is a separate, cheaper option for whole-system profiles.

## Architecture specifics

**x86_64**

- Save `rbx`, `rbp` and `r12`–`r15` into the trap frame on every entry from
  ring three (exceptions, interrupts and system calls) and restore them on the
  way out. The frame's seven words of padding before the XSAVE area have room
  for all six, so the frame does not grow; the cost is six stores and six loads
  per entry, to be measured with the RPC round-trip benchmark. Without them a
  thread blocked in a call, most threads in a crash dump, has unreadable
  registers.
- General state: the 16 general registers, `rip`, `rflags` and the thread
  pointer (`fs` base, as `threadSetPointer` sets it). Vector state: the XSAVE
  area as the frame holds it (x87, SSE and AVX), in the standard format.
- Writes are validated: `rip` canonical and below the user limit; only the
  status flags, `TF`, `DF`, `AC` and `ID` taken from `rflags`, with `IF` forced
  on and `IOPL`, `NT`, `VM` and `RF` cleared. A thread whose state was written
  returns through `iretq`, never `sysretq`, which would replace `rcx` and `r11`
  and load whatever `r11` holds into `rflags`. The system call exit already
  takes `iretq` for a non-canonical `rip`.
- `debugHandler` must handle ring three: read `DR6`, clear it, and raise
  `kSingleStep` (or, before this proposal, end the process).
  `breakpointHandler`'s gate gets privilege level three so `int3` raises a
  breakpoint rather than a general protection exception. After `int3`, `rip`
  is the following instruction; the report's `pc` is the `rip` the processor
  saved, and a debugger subtracts one, as on other systems.
- `#GP` and `#SS` give no address; a non-canonical access is reported as
  `kGeneral` with `address` zero. `#DE` is integer division; `#XM` and `#MF`
  are floating point exceptions unmasked in MXCSR or the x87 control word.

**aarch64**

- The frame already holds `x0`–`x30`; general state adds `sp` (SP_EL0), `pc`
  (ELR_EL1), `pstate` (from SPSR_EL1) and the thread pointer (TPIDR_EL0).
  Vector state: `q0`–`q31`, FPCR and FPSR.
- Writes: only the NZCV bits of `pstate` are taken, with the mode forced to
  EL0t and the interrupt masks clear; `pc` must be below the user limit. A
  misaligned `pc` or `sp` faults in user mode afterwards, as an exception of
  the thread's own.
- `brk` leaves ELR_EL1 at the `brk` instruction itself, unlike `int3`; a
  handler resuming past it adds four. The report gives the immediate, which
  distinguishes `__builtin_trap` from a debugger's breakpoint.
- Single step uses MDSCR_EL1.SS and SPSR_EL1.SS, set per thread on the way back
  to EL0; breakpoint, watchpoint and software-step classes from a lower level
  become `kBreakpoint` and `kSingleStep`.
- FAR_EL1 is valid for instruction and data aborts and PC alignment faults; the
  report's `address` is zero otherwise. Integer division by zero does not trap,
  so `SIGFPE` with `FPE_INTDIV` never occurs on aarch64.
- Code written by `processWriteMemory` is made visible to instruction fetch by
  the kernel. A process that writes its own code, as a JIT does, keeps doing
  its own cache maintenance.
- SError stays fatal to the machine: it is asynchronous and cannot be pinned to
  a thread.

## Alternatives considered

- **On-thread kernel dispatch**, as Windows and POSIX signals do: the kernel
  writes the context to the user stack and resumes at a registered dispatcher.
  It saves the switch to a dispatcher thread and suits programs that fault
  often. It brings back the kernel writing signal frames into user stacks,
  alternate stacks in the kernel, and a second mechanism alongside the channels
  that out-of-process handlers need anyway. Kept as a later optimization behind
  the same `sigaction` behavior, if measurements call for it.
- **Thread-level channels**, as Fuchsia has: nothing identified needs them, and
  the library dispatches per thread itself. They can be added as another stage.
- **Jobs**: a job hierarchy would let supervision nest. The Loader already
  creates every process, and a launcher's routing covers the nested case
  identified (a browser and its renderers).
- **Ending only the faulting thread** as a resolution: rejected for the reason
  given in the current exception handler.

## Open questions

- Whether the system crash service writes minidumps, and where; how long it may
  hold a crashed process; how dumps are limited in size and kept from
  exposing one user's memory to another.
- Who may attach a debugger to a running process, and how a user consents.
- Whether exit codes should distinguish an unhandled exception from
  `exit(-1)`, as Fuchsia's `ZX_TASK_RETCODE_EXCEPTION_KILL` does.
- Whether `processReadMemory` should reach pages that are compressed (yes,
  probably: decompressing does not involve a pager) and pages being written
  back.

## Implementation sequence and validation

Each step is tested with `tools/run.py test <arch> --headless` on both
architectures. The test suite already starts children that fault on purpose
(see [Locating a fault](../library/loader.md#locating-a-fault)), which these
tests extend.

1. **Ring-three debug and breakpoint traps.** `debugHandler` ends the process
   for a ring-three single step instead of panicking; give `int3`'s gate
   privilege level three. Test: a child that sets `TF` with `popf` ends with a
   report and the machine keeps running. Independent of the rest; worth doing
   first.
2. **Exception objects, process and supervisor stages, resolution.** Fault
   handlers record the exception and wait at the return to ring three; save
   the x86_64 callee-saved registers on entry. Tests: a handler thread that
   `vmarProtect`s the page and resumes; one that passes, ending the process
   with the usual report; a fault in the serving thread skipping its own
   stage; termination of a process with an exception held; other threads
   suspended at the supervisor stage.
3. **Register state.** `threadReadState`, `threadWriteState` (for a thread in
   an exception) and `threadContinue`, with validation. Tests: skip a faulting
   instruction by advancing `pc`; rejected `rflags`/`pstate` bits; a written
   `rcx` surviving a return from a system call exit.
4. **C library.** The dispatcher, `sigaction` mapping, frames, `sigaltstack`
   and `abort` through `exceptionRaise`. Tests: an `SA_SIGINFO` handler sees
   the right `si_addr` and `si_code` and resumes after changing the
   protection; a handler on an alternate stack after a guard-page overflow.
   Then V8's trap handler tests when V8 builds.
5. **Loader supervision.** Supervisor channels, routing, the `launch` rights
   and options, the handler deadline.
6. **Suspension and inspection.** `threadSuspend`, `processSuspend`,
   `kSignalSuspended`, `processThread`, `processReadMemory`, `processRegions`,
   and a first crash service that logs every thread.
7. **Debugging.** Debugger channel and second chance, `processWriteMemory`,
   single step, then hardware breakpoints and thread start/exit notices.
