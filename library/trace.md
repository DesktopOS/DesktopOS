# Tracing

Tracing records user-space operations, scheduler switches, page faults and I/O,
and samples which code busy processors are running. Records travel through the debug
port into `run.log`; the host tool produces text reports, Chrome trace JSON and folded
stacks.

```sh
tools/run.py test aarch64 --headless --trace=loader,rpc
tools/trace-report.py out/aarch64/test/run.log
tools/trace-report.py out/aarch64/test/run.log --tree startFromNamespace
tools/trace-report.py out/aarch64/test/run.log --mode compare --against /tmp/baseline.log
tools/trace-report.py out/aarch64/test/run.log --flame --within startFromNamespace > stacks.folded
```

The runner writes `trace.json` beside `run.log`. It can be opened in Perfetto.
Use `--trace` without a value for all categories. To set an install's default,
use the Meson `trace_categories` option, which sets the default of
`system.boot.traceCategories`.

| Category | Records |
|---|---|
| `app` | Application-defined work |
| `loader` | Process launch and dynamic linking |
| `rpc` | Client round trips |
| `sched` | Thread switches, and what woke each thread; see [Critical paths](#critical-paths) |
| `pager` | Page faults, requests and supplies |
| `compress` | Memory compression, decompression and store counters |
| `block` | Block-device transfers |
| `fs` | Filesystem operations and page fills |
| `ui` | A [window host's](ui/README.md#window-host) rebuilds, layout, painting and commits, and [input to photon](#input-to-photon) |
| `power` | Package and core power from the processor's [energy counters](../kernel/energy.md#tracing) |
| `sample` | What each busy processor is running, with its stack, a thousand times a second; see [Sampling](#sampling) |

The [boot command line](commandline.md) overrides configuration, including an empty
`trace=` to disable it. The Loader sets its own mask, calls `traceControl` for the
kernel and passes `DESKTOP_TRACE` to children. Unknown category names are ignored.

## Interpreting results

Durations include waiting. A long `DeviceRegistry.watch` is normally a pending
membership watch, not expensive computation. Scheduler records help distinguish
running time from time spent waiting.

Tracing also adds work. User-space timestamps require `clockGet`, and flushing
records through an emulated debug device can be expensive. Flushes are recorded
as child spans but remain part of the enclosing duration. Enable only the categories
needed for a measurement.

Compare runs with the same architecture, acceleration settings, workload and disk
state. QEMU timings include emulation or virtualization overhead and do not predict
bare-metal performance. Persistent data images and retained snapshots can change
filesystem costs between runs.

Unflushed records at shutdown are absent. Full buffers can drop records, and the
report identifies drops and unmatched spans. A process that exits between kernel
flushes may appear only by numeric identity.

## Record and buffer design

[trace_record.h](../common-include/desktop/trace_record.h) defines the record layout;
[trace-report.py](../tools/trace-report.py) mirrors it. Records carry monotonic
microsecond timestamps, full-width thread identities and inline names. Begin/end
pairs expose incomplete spans and allow mismatches to be detected.

User-space buffers are allocated per thread on first use. Each thread writes and
flushes its own buffer without a shared writer lock. `traceFlush` flushes only the
calling thread. Records attempted during a flush are counted as dropped to avoid
modifying the buffer being emitted.

Kernel buffers are per processor. Trace paths never flush them: doing so could hold
scheduler or memory locks while writing to the debug device. `traceFlushKernel`
drains them explicitly and reports overflow. Process names are collected at flush
time, outside scheduler context.

RPC spans are asynchronous and matched by identity because concurrent calls can
overlap without nesting. Generated requests supply names such as `Directory.open`;
manual callers can use the default `rpc call`. The report associates a call with
the span active when it started. Each call also carries its operation's
[flow](#flows) to the service that answers it.

Samples and images carry values after the name: a stack's addresses, or a
reservation's range. Each is the difference from the one before it, zigzag-encoded in
LEB128, since a stack's return addresses mostly differ in their low bits. That about
halves a sample, which matters on a console that moves a byte per register write: see
[Costs](#costs).

Transport lines contain base64 record fragments, process/thread identities and
sequence information. Each line is emitted in one `debugWrite` call and contains
whole records, so a lost line does not prevent decoding later lines.

## Flows

A flow follows one operation across threads and processes: a `Directory.open`, and what
VFS, the filesystem behind it and the block driver beneath that do to answer it. Every RPC
message's header carries a 64-bit flow ([envelope.h](../user-include/base/rpc/envelope.h)),
which costs eight bytes a message: a call carries its caller's, and a reply its call's.

Each thread has a current flow (`traceFlow` in [trace.h](../user-include/base/trace.h)), and
each coroutine one of its own, the thread's when its frame was made
([readylink.h](../user-include/base/readylink.h)). The [executor](executor.md) makes a
coroutine's flow the thread's whenever it resumes it, so coroutines interleaving on one thread
each keep theirs. The generated dispatcher makes a call's flow current while it creates the
method's handler (`rpc::Arrival` in [server.h](../user-include/base/rpc/server.h)), so the
handler serves that flow across all its awaits and the calls it makes carry it on.

- **Where flows start.** A call from a thread with no flow starts one when `rpc` is traced,
  and so does a service given a call that came without one, for the handler. With `rpc` off,
  flows are carried but not made, so a process tracing nothing still passes on those of the
  processes that are.
- **What else takes a flow.** A `Task` or `Async` takes the flow current where it is
  created, so work a handler spawns belongs to its call. So would a long-lived loop started
  while handling one, which would carry that flow into everything it does afterwards: create
  those under `TraceFlowScope(0)`. Posted work and stray packets run under the flow the thread
  had when `run` began.
- **A blocking client** stamps the calling thread's flow, and a thread can set its own with
  `traceSetFlow` or `TraceFlowScope`.

With `rpc` traced, each round trip records:

| Where | Records | Values |
|---|---|---|
| The caller, as the call leaves | `kAsyncBegin` and `kFlowOut`, at one timestamp | transaction, the caller's span |
| The callee, as its handler is dispatched | `kFlowIn` | transaction |
| The callee, as its answer leaves | `kFlowOut` | transaction |
| The caller, as the answer is taken | `kAsyncEnd` | |

A one-way message records `kFlowOut` and `kFlowIn` with no values. The callee's records are
new: each reads the clock, so a traced round trip costs two more clock reads than before,
both in the service. The report pairs a flow's records into round trips
(`link_flows` in [trace-report.py](../tools/trace-report.py)): a call leaving and the next
arrival of its name, transaction and flow, and the next record leaving the process it arrived
in as its answer. A transaction is unique only among one caller's outstanding calls, so two
callers using the same one in the same flow at the same moment could be crossed.
`trace.json` draws an arrow for each message, from where it left to where it arrived.

## Critical paths

`--critical <span>` explains the slowest span of that name end to end: the work of every
thread and process it waited on.

```sh
tools/run.py test aarch64 --headless --trace=rpc,sched --tests "useNamespace,useFileOperations,kernel tracing"
tools/trace-report.py out/aarch64/test/run.log --critical Directory.open
```

It prints:

- **Round trips of its flow**: the calls the span's [flows](#flows) made while it lasted, each
  under the call it was made to answer, with the round trip its caller saw, the time from the
  service dispatching it to its answer leaving, and how long it took to be dispatched.
- **Where its time went**: the span's critical path, the chain of work it waited on, summed by
  thread, state and what the thread was doing.
- **In order**: the same path as a timeline.
- With more than one instance, where the time of all of them went.

Only instances the scheduling records cover are explained. The kernel's records end at its
last flush, which the test suite makes as it finishes, while services go on tracing until the
machine stops, so later instances are left out and counted.

The scheduler's switch records say when each thread ran. With `sched` traced, a thread
starting after a wait also records what woke it, how long before, and the kind of object the
wake signalled: a thread, or an interrupt handler or deferred call, by its address
([trace_record.h](../common-include/desktop/trace_record.h)). The walk starts at the span's end
on its thread and goes back in time. Time the thread ran, or sat ready for a processor, is its
own. Time it was blocked belongs to what woke it, so the walk follows that thread back from the
wake to when the block began, and then carries on with the first thread from there. A wake from
an interrupt handler or deferred call ends that branch, named from the kernel's symbols as
samples are: `Interrupt::deliver` for a device, `processTimers` for a timer. Running time is
labelled with the call the thread was serving, preferring one of the span's flows, or else its
innermost span.

Noting a wake reads the clock once, and only while `sched` is traced. A switch record with a
wake carries three values, or four from an interrupt handler or deferred call. In the run
above on 2026-11-06 (aarch64 test build, HVF on an Apple M4 Mac mini), 19,357 of the 19,359
such records padded from 32 bytes to 40 and two to 48; 7,699 switches after preemption stayed
at 32.

Limitations:

- **Coroutines are not threads.** An executor's thread runs many handlers. The path says which
  call a thread was serving only when it was serving one, or one of the followed flows'; it
  cannot say which coroutine had the processor.
- **A wait the wake ended before it blocked** shows as time ready, with no waker: the wake
  arrived while the thread was still committing its wait, so it never slept.
- **Gaps mislead.** A switch record lost to a full buffer joins two runs or loses a wake;
  see [Capacity](#limitations). A thread asleep since before tracing began is blocked from the
  start of the trace.
- **Kernel spans name no thread**, so they cannot label one.

## Input to photon

The compositor measures how long input takes to show: from the interrupt that brought a key,
button or movement to the frame that shows it reaching the display. With `ui` traced, each is
a span named `input to photon`, recorded in the compositor's process.

1. **Drivers stamp each event** with when its interrupt arrived, which `interruptAck` returns
   ([drivers/README.md](../drivers/README.md#when-it-arrived)): `KeyEvent.time` and
   `PointerEvent.time`.
2. **The compositor passes the stamp on** with each event it delivers to a window
   (`InputEvent.time` in [window.capnp](../services/compositor/window.capnp)). Events it makes
   itself, such as focus changes, carry none.
3. **The window's next commit carries back** the newest stamp it has read. The window library
   sends it with every commit ([windows.md](../services/windows.md)).
4. **The first frame carrying a stamp** is the one that showed that input. When the frame
   reaches the display, the compositor records the span from the stamp to then, and answers
   the commit with the time.

```sh
tools/drive.py run aarch64 STEPS.json --command-line "trace=ui,rpc"
tools/trace-report.py out/aarch64/production/drive.log
```

On 2026-11-06, an aarch64 production build under HVF on an Apple M4 Mac mini, with a large
build loading the host, a step file that opened a terminal from the bar and typed eight lines
of 61 characters recorded 193 spans: a median of 530 µs from a key's interrupt to the terminal
frame that showed it reaching the display, 491 µs at the 10th percentile and 767 µs at the
90th. The longest, 687 ms, coincided with a `traceFlush` of the same length: tracing's own
writes to the console are what a traced run spends most on, so read the slowest spans with
the flushes beside them.

The span is recorded once the frame is shown, so its begin, in the past, carries when it was
recorded, and the report keeps it out of whatever span the compositor had open at that
moment. With `sched` traced and the kernel's records flushed, which the test suite does as it
finishes, `--critical "input to photon"` follows the slowest one back from the frame through
the window's drawing and its read of the event to the driver and the interrupt.

Limitations:

- **"Reached the display"** is when the compositor learns of it: the display driver's answer
  to its flush on the CPU path, or the GPU present completing. The scanout reading the pixels
  and the panel changing come later, and under QEMU so does the host's own refresh.
- **The newest stamp read is a guess** at what a frame shows. A window that reads input and
  then draws a frame that does not yet reflect it is credited with showing it, and several
  inputs a window draws in one frame are measured as one, from the newest.
- **Stamps that are not the interrupt.** The touchpad's frames are stamped by their driver on
  receipt, after the GPIO and I2C drivers' transfers, and repeats the USB keyboard driver
  makes when it makes them. Movement a touchpad flick keeps up after the finger lifts has no
  stamp.
- **Windows that do not use the window library.** The Vulkan surface API
  (`desktop_window_surface_commit`) sends no stamp, so a window drawn on the GPU through it is
  not measured. A hidden window's frames are answered with zero and measured nothing.
- **Production builds flush nothing on request.** A program's records reach the console when
  its 64 KiB buffer fills, and the kernel's only when something calls `traceFlushKernel`, which
  in a production build nothing does, so a drive run shows the spans but not their critical
  path.

## Sampling

Spans say which operation was slow; samples say which code inside it. With `sample`
traced, each processor running a thread takes a timer interrupt every millisecond and
records the thread, its process and its stack ([sampling.cpp](../kernel/kernel/sampling.cpp)).
An idle processor is not sampled, and its timer is not armed for sampling, so an idle
machine still sleeps. The sampling deadline joins the scheduler's on each processor's own
comparator, as the frequency governor's and the energy counters' do.

A sample's stack is the interrupted program counter, then each return address a walk of
the [frame records](#frame-records) finds, at most 64. A sample in the kernel walks the
thread's kernel stack, then, for a thread in a system call or fault, continues with the
program's frames from the state it entered the kernel with, so a slow system call shows
which code made it. The host tells the two apart by address.

The walk keeps to the stack it starts on: each record must lie above the last and below
the stack's top, and within a megabyte of the one before. Program memory is read through
the page tables and the direct map at timer level, without the address space's lock,
which cannot be taken there. A page another processor unmaps or a table it frees during
the walk can make a sample's frames wrong, but every physical address is checked against
the page database first, so the walk reads only memory, never a device.

### Naming addresses

Every labelled reservation is recorded as an image, with its label, range and the base its
offsets count from: when the reservation is labelled while `sample` is traced, and for
every live process when sampling starts and at each `traceFlushKernel`, which also names
the processes. The Loader labels each object it places with its name and load bias
([locating a fault](loader.md#locating-a-fault)), so an address in an object is the object's
own address less the base. Since each file sits at one base in every process
([address randomization](address-randomization.md)), an image any process recorded names
the address in a process whose own records were lost or never made.

The host tool reads each object's `.dbg` file from the build with `llvm-symbolizer`,
finding it by label as [tools/faults.py](../tools/faults.py) does, and the kernel's from
`build/<arch>/kernel/<mode>-Kernel.dbg`. Both default from a log in `out/<arch>/<mode>`;
`--symbols` and `--kernel` name them for a log elsewhere. Inlined functions become frames
of their own, and a return address is read one byte back, inside the call it returns
from. The Loader, which the kernel places unlabelled at its link address, is read at the
address itself. What cannot be named keeps its object and offset, or its address.

### Reading samples

- **The report** adds samples by process and a table of functions by the samples that
  had them innermost (self) and anywhere on the stack (total).
- **`--flame`** writes folded stacks, one line per distinct stack with its count, root
  first and starting with the process, for `flamegraph.pl`, `inferno-flamegraph` or
  [speedscope](https://www.speedscope.app). Kernel functions end in `_[k]`.
- **`--within <span>`** keeps only samples taken while their thread was inside a span of
  that name, for the report and `--flame`: the samples inside the slow operation.
- **`trace.json`** carries each thread's samples as a V8 CPU profile (`Profile` and
  `ProfileChunk` events), which Perfetto's JSON importer reads as stack samples on the
  thread's track, with a flame graph of a selection.

### Frame records

Every function the tree compiles keeps a frame record, the caller's frame pointer and then
the return address, with the frame pointer register pointing at it, which the
[crash reporter](../services/crashreporter.md#unwinding) walks too: `-fno-omit-frame-pointer`
and `-mno-omit-leaf-frame-pointer` in [meson.build](../meson.build)'s flags, which the
[SDK](sdk.md) passes to the ports ahead of their own. Clang's DesktopOS and bare-metal
drivers already keep records in every function on x86-64 and in all but leaf functions on
aarch64, where a leaf keeps its return address in the link register and a sample in it
would skip its caller; the flags make both ports the same and the walk independent of the
driver's defaults. Exceptions still use the unwind tables
([backtraces](README.md#the-c-library)).

### Limitations

- **The interrupt is maskable.** Code running at timer level or above, such as a
  spinlock's holder at a higher level, is sampled when it lowers the level, so its time
  lands on the code after it.
- **Function entry and exit.** For the first instructions of a function, before it stores
  its record, and the last, after it loads its caller's, the frame pointer is still the
  caller's, and the sample skips the caller.
- **Code without frame records** ends the walk or takes a wrong turn: hand-written
  assembly that uses the frame pointer register, a port built with
  `-fomit-frame-pointer` (its own flags win over the SDK's), and Rust, whose DesktopOS
  targets keep records only in aarch64's non-leaf functions unless a build passes
  `-C force-frame-pointers=yes` ([the Rust targets](../toolchain/README.md#the-rust-targets)).
  JIT code, such as V8's, has no image to name it.
- **Capacity.** Samples share the kernel's 1 MiB per-processor buffers, which drain only on
  `traceFlushKernel`. At the size measured below a buffer holds about fourteen thousand
  samples, fourteen seconds of a busy processor, so a trace started at boot of a long
  workload drops the later samples and says so. Trace the work alone where possible, with
  `traceControl` around it or `--tests`.

### Costs

Measured on 2026-10-30 on an Apple M4 Mac mini, aarch64 test builds under HVF with QEMU
11.1.2, four guest processors, running
`tools/run.py test aarch64 --headless --tests "launch benchmark,RPC benchmark,descriptor benchmark"`:

- **Frame records in leaf functions** changed nothing measurable. The launch benchmark's
  median was 807 µs before and 816 and 800 µs after; the 64-byte RPC round trip 15.9 µs
  before and 15.7 and 15.5 µs after.
- **Sampling** (`--trace=sample`) stayed within run-to-run noise: launch medians of 795 and
  801 µs, round trips of 15.9 and 15.8 µs, and four threads' memory copies at 7.9 and 8.3
  million a second against 8.4 and 8.7 million without.
- **Size.** The run took 2,504 samples averaging 9.8 frames and 74 bytes each, header
  included: about 4.3 bytes a frame rather than 8. Image records averaged 59 bytes.
- **Flushing** them is what costs: the end-of-run `traceFlushKernel` wrote the kernel's
  293 blocks, 213 KB, in 0.56 s of one processor, about 1.9 ms a block. Its samples came
  every 2 ms rather than every 1, since each waited for the console's lock to drop.

## Launch benchmark

The headless test suite reports repeated launches of a trivial program, including
waiting for each child to exit. It discards the first launch to exclude cold file
and library faults. The result is both a log line and a trace counter, so it remains
visible with tracing disabled and can be included in comparison reports.

The suite also reports an RPC round trip to the test service, with the system calls
each side makes; see [RPC cost](executor.md#rpc-cost).

There is no shared user-space clock page. Use spans to narrow a problem, then samples
to see the code inside it; tracing every small operation can distort the workload
substantially.
