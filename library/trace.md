# Tracing

Tracing records user-space operations, scheduler switches, page faults and I/O,
samples which code busy processors are running, and records a program's RPC messages.
Records travel through the debug port into `run.log`; the host tool produces text
reports, Chrome trace JSON, folded stacks and decoded messages.

```sh
tools/run.py test aarch64 --headless --trace=loader,rpc
tools/trace-report.py out/aarch64/test/run.log
tools/trace-report.py out/aarch64/test/run.log --tree startFromNamespace
tools/trace-report.py out/aarch64/test/run.log --mode compare --against /tmp/baseline.log
tools/trace-report.py out/aarch64/test/run.log --flame --within startFromNamespace > stacks.folded
tools/trace-report.py out/aarch64/test/run.log --messages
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
| `power` | Package, core, GPU, memory and platform power from the processor's [energy counters](../kernel/energy.md#tracing) |
| `sample` | What each busy processor is running, with its stack, a thousand times a second of running time; see [Sampling](#sampling) |
| `messages` | Permits recording RPC messages with their payloads, for the flows of a program traced for them; see [Messages](#messages) |
| `device` | The Device Manager starting, suspending and resuming each device, a span apiece; see [Starting devices](../drivers/README.md#starting-devices) |
| `audio` | The [Audio service](../services/audio.md#interruptions) mixing each period, how long the last one takes to be heard, and each time sound was cut short |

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

Kernel buffers are per processor. A kernel span's records name the thread that ran it,
so the report pairs them by thread: a span that blocks, as a fault waiting for its pager
does, can end on another processor. Trace paths never flush them: doing so could hold
scheduler or memory locks while writing to the debug device. `traceFlushKernel`
drains them explicitly to the debug port and reports overflow, and `traceReadKernel`
drains them to its caller instead ([sampling a running
system](#sampling-a-running-system)). Process names, and the names of threads that have one
(`threadSetName`), are collected at drain time, outside scheduler context, so a process or
thread that started and ended between two drains is shown by number. Each processor has a
spare buffer as well, made by the first drain: a drain has every processor swap its two,
at IPI level, which an append's protection
excludes, and then reads the spares, which nothing appends to, so recording goes on
undisturbed while it does ([trace.cpp](../kernel/kernel/trace.cpp)). Drains take turns,
and each swaps once, so it ends with what was recorded before it started.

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
whole records, so a lost line does not prevent decoding later lines. The kernel puts a
call of up to 2 KB on the port whole, under one hold of its lock
([debug.cpp](../kernel/syscall/debug.cpp)), and a processor waiting for the lock keeps
waiting while the holder is still writing, so lines from processors flushing at once
do not interleave.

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
  processes that are. A program [traced for its messages](#messages) starts them whether or
  not `rpc` is traced.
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

## Messages

An `strace` for channels: a program traced for its messages has every RPC it makes and
answers recorded with its payload, and so does every service its calls reach, for those calls
and the calls each makes to answer them. The report shows each call's method, decoded
parameters and results or status, handles and duration, with the calls services made on its
behalf beneath it.

```sh
tools/run.py test aarch64 --headless --trace=messages --tests "useNamespace,message tracing"
tools/trace-report.py out/aarch64/test/run.log --messages
```

On the desktop, boot with the category and start the program from a terminal with the
variable set. A step file that opens a terminal from the bar at 1280x800 and runs one:
`[{"wait": "Desktop shell is ready"}, {"click": [148, 14]}, {"sleep": 6},
{"type": "DESKTOP_TRACE_MESSAGES=1 ls /User\n"}, {"sleep": 5}]`.

```sh
tools/drive.py run aarch64 STEPS.json --size 1280x800 --command-line "trace=messages"
tools/trace-report.py out/aarch64/production/drive.log --messages
```

Part of what that recorded on 2026-12-08 (aarch64 production build, HVF on an Apple M4 Mac
mini), lines shortened: `ls` opening the system volume through VFS, with the mount VFS made to
answer it beneath, then opening the user volume the same way and listing it, which VFS passes on to
the file system since it leaves the key store out of what is below.

```
ls (process 20472): 43 messages
+   11.793  Vfs.root() = (root = channel #20489, device = 1)  0.022 ms (served 0.006 ms)
+   14.357  Directory.openDirectory(name = "Desktop") = (directory = channel #20493, device = 2)  0.059 ms (served 0.047 ms)
+   14.371    Vfs: FileSystem.mount(source = "volume/1", readOnly = true, …) = (root = channel #20493, label = "DESKTOPOS", …)  0.032 ms (served 0.012 ms)
+   18.921  Directory.open(name = "locale-archive") = (file = channel #20497, device = 0, stream = false, …)  0.025 ms (served 0.006 ms)
+   21.391  File.map() = (pages = pageset #20498, offset = 0, size = 529064, …)  0.013 ms (served 0.002 ms)
+   23.792  Directory.openDirectory(name = "User") = (directory = channel #20502, device = 3)  0.036 ms (served 0.024 ms)
+   23.801    Vfs: FileSystem.mount(source = "volume/0", readOnly = false, …) = (root = channel #20500, label = "Data", …)  0.017 ms (served 0.003 ms)
+   37.468  Directory.list(cursor = 0) = (entries = [(name = "Home", size = 4096, kind = directory, …), …])  0.042 ms (served 0.027 ms)
+   37.473    Vfs: Directory.list(cursor = 0) = (entries = [(name = "Home", size = 4096, kind = directory, …), …])  0.017 ms (served 0.003 ms)
```

Each line is a round trip, at its time from the program's first, in Cap'n Proto's text format;
the gaps between a program's calls include writing out its own records (see
[Getting records out](#getting-records-out)). A one-way message has no `=` and no time. A
call the program received rather than made starts `<-` and its caller. A handle shows as its
object type and kernel object ID, the same in every process, so a channel returned in one reply
can be recognized where later messages cross it. The first time is the round trip its caller
saw, the second how long the service took from reading the call to writing its answer; both
leave out time the thread spent flushing trace records. `--process NAME` keeps one program's.

### Opting in

- **`messages` in the boot's categories** (`trace=messages`) permits a process to record. On
  its own it records nothing: a process records the messages of flows a traced program marked.
- **`DESKTOP_TRACE_MESSAGES=1` in a program's environment** traces it for its messages: it
  records every message it writes or reads, and grants its own process the `messages` category,
  since they are its own. Children inherit the variable with the environment, as `strace -f`
  follows them. `traceSetCapturing` ([trace.h](../user-include/base/trace.h)) does the same
  from inside a program, as the test does.
- **The mark.** A traced program sets the top bit of every flow it starts, and of every flow
  it adopts from a call it is answering (`kTraceFlowCaptured` in
  [trace_record.h](../common-include/desktop/trace_record.h)). Flows travel in every message's
  header, so each service the call reaches, and each call it makes to answer, carries the mark
  without being told. A process with `messages` records each message whose flow is marked.

### Where decoding happens

On the host. The guest records each message as it crosses the channel, at the one place every
message passes with its header filled in: where [message.cpp](base-rpc/message.cpp) writes and
reads them, beneath generated and hand-written callers alike. The target's Cap'n Proto runtime
is built with `CAPNP_LITE`, which has no reflection, and the image holds no schemas, so the
guest could not decode them without carrying both. The build writes
`build/<arch>/rpc-schemas.json` describing every interface, struct and enum
(`capnpc-desktop.py --describe`), built with each mode's system, and the report reads that by
default for a log in `out/<arch>/<mode>`, or the one `--schemas` names.

[rpc_messages.py](../tools/rpc_messages.py) reads the wire format itself rather than through
Cap'n Proto, since a payload is often cut short: it shows what the record held and `…` for what
it did not. It pairs a call with its reply and with the other end's records of both by the two
channel ends' object IDs and the transaction, and puts each call a service wrote under the
latest call of the same flow it had read and not yet answered.

Each message is a `kMessage` record in the `messages` category, with its flow as the argument
and no name. Its data is bytes rather than values: a `TraceMessage`, then the message's 32-byte
header, then a `TraceMessageHandle` for each of the first eight handles it carried, then as much
of the payload as the largest record a block holds has room for, about 640 bytes.

| Part | Bytes | |
|---|---|---|
| `TraceMessage` | 32 | The channel end's object ID and its peer's, the payload's whole length, the write's status, whether written or read, whether withheld, and the handles carried and described |
| Header | 32 | As on the wire ([envelope.h](../user-include/base/rpc/envelope.h)): transaction, interface, flow, ordinal, kind, flags, status |
| Handles | 16 each | Object ID, type and rights, as `objectInfo` reports them |
| Payload | the rest | Cap'n Proto's framing and the start of its segments |

A message written is stamped before the write, so its caller's round trip starts before the far
end can read it, and recorded after it with the write's status: one the channel refused is shown
as not written. One an outbox keeps for a full channel is recorded when it is written.

### Getting records out

A program's buffer flushes when it fills, which for a quiet service could be never. An executor
whose thread recorded a message since it last flushed waits for work only until it has been
quiet for 20 ms, and then flushes (`traceQuietDeadline`), so a service's part of a flow
reaches the console soon after, but not while a call it made is being answered, which would
count the flush in the round trip. A traced program writes each message out as it records it,
as `strace` prints each call, so one that leaves through `_exit`, as toybox's commands do, or
crashes keeps them all; the report leaves those flushes out of its round trips.

### Costs

- **Not recording** costs each message written or read a copy of its header and a test of
  the category mask, and of its flow's mark where the category is on.
- **Recording** costs a clock read, an `objectInfo` for each handle carried (and for the channel
  end, the first time a thread uses it), and a copy into the thread's buffer.
- **The console** costs most, as for every category: about 3 ms a kilobyte of records under
  HVF, where the port moves a byte per register write. Measured on 2026-11-06, aarch64 under HVF
  on an Apple M4 Mac mini:
  - `tools/run.py test aarch64 --headless --trace=messages --tests "useFlows,useNamespace,message tracing,kernel tracing"`
    recorded 81 messages from the suite and the services it reached. Records had a median of 136
    bytes and a mean of 172, holding 76 bytes of payload on average; the largest, the 2,048-byte
    echo, was 736. Two flushes wrote 5.6 KB of the suite's records in 17.6 ms. Single captured
    round trips to the test service took 29 and 31 µs.
  - The RPC benchmark's 64-byte echo on an executor (`--tests "RPC benchmark"`, two runs each)
    had a median round trip of 17.3 and 17.0 µs without tracing and 17.2 and 17.1 µs with
    `messages` permitted and no program traced.
  - The `ls /User` above wrote its 79 messages with a flush each, 1.5 to 2.2 ms apart, so they
    spanned 0.12 s. The services following it recorded 176 more, written once each went quiet.

### Privacy

- **Secrets are never recorded.** The `$secret` annotation in
  [desktop.capnp](../user-include/base/rpc/desktop.capnp), on a method or an interface, makes
  generated code mark its calls and replies `MessageFlags::kSecret`, and a reply takes the flag
  from its call. A message so marked is recorded with its header, length and handles, but no
  payload, by whichever end records it, and shows as `<secret>`. `Keys`, `WirelessNetworks.join`,
  `Wireless.join`, `WirelessSim.addAccessPoint`, `Bluetooth.bonds`, `Bluetooth.restore`,
  `Bluetooth.prompts`, `Policy.pairDevice` and `BarItem.submit` are marked. A hand-written
  caller that leaves the flag off sends its own secret unmarked.
- **The boot grants following.** Without `messages` in the boot's categories no service records
  anything, whatever a program marks, so a program cannot make services write out what they do
  for it. An install traces no categories unless its `system.boot.traceCategories` says so.
- **Where records go.** To the debug port, as every trace record does, and so into the kernel's
  log ring, which programs given `logger:read` can read, and into a [kept log](../services/output.md#kept-logs)
  when `keeplog=` names one.

### Limitations

- **A prefix, not the message.** A payload is cut at about 640 bytes, less with handles, and
  decoding shows what was kept: large data and long listings are cut.
- **Flows wander.** A long-lived task started while answering a marked call carries the mark
  into everything it does afterwards (see [what else takes a flow](#flows)).
- **Unflushed records are lost**: those of service threads that block outside an executor,
  which flush only when their buffers fill, and of any service when the machine stops first.
- **Half exchanges.** An end that recorded nothing, or whose records were lost, leaves half an
  exchange: a call whose reply was not recorded shows `= <no reply>`, and a reply whose call
  was not, as one made before its program was traced, shows `(?)` for the parameters.
- **Only RPC.** Channels that do not carry the RPC library's framing, and shared-memory pipes,
  are not seen.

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
innermost span, a kernel span such as a fault counting as inside any of the thread's own.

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
   reaches the display, the compositor records the span from the stamp to then. It may have
   answered the commit already, once it drew the frame
   ([windows.md](../services/windows.md#backends)).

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
  its 64 KB buffer fills, and the kernel's only when something calls `traceFlushKernel`, which
  in a production build nothing does, so a drive run shows the spans but not their critical
  path.

## Sampling

Spans say which operation was slow; samples say which code inside it. With `sample`
traced, each processor running a thread takes a timer interrupt every millisecond and
records the thread, its process and its stack ([sampling.cpp](../kernel/kernel/sampling.cpp)).
An idle processor is not sampled, and its timer is not armed for sampling, so an idle
machine still sleeps. The millisecond is of busy time: what was left of it when the
processor went idle carries over to when it is next busy, so a service that runs for 50 µs
and sleeps is sampled once in every twenty runs rather than never. The sampling deadline
joins the scheduler's on each processor's own comparator, as the frequency governor's and
the energy counters' do.

A sample belongs to the thread running when it came due. When its interrupt has not
arrived by the time that thread gives up the processor, the switch takes it for that
thread, with the stack of the switch itself, rather than leaving it to land on the next
thread or be lost to idle. On hardware that covers a deadline passing in the masked path
into a wait. Under emulation it matters more: an x86_64 guest under TCG (QEMU 11.1.3 on an
Apple M4, `tools/run.py test x86_64 --headless --tests useNamespace,sample`, 2026-11-24) took
1,119 of 1,436 sampling interrupts 0.5 to 1 ms late, and up to 1.5 ms. There a thread that
runs for less than that is sampled mostly at its switches, so its samples count its time but
show where it stopped rather than what it was doing; the suite's thread running for 100 µs
at a time, 69 ms of it by its own count, was sampled 11 times before samples were taken at
the switch and 98 after, against the 122 ms the kernel charged it, which adds its time in
the kernel waking and sleeping and covers more than the two seconds recorded.

A sample's stack is the interrupted program counter, then each return address a walk of
the [frame records](#frame-records) finds, at most 64. A sample in the kernel walks the
thread's kernel stack, then, for a thread in a system call or fault, continues with the
program's frames from the state it entered the kernel with, so a slow system call shows
which code made it. The host tells the two apart by address. A sample taken at a switch
has no interrupted program counter: its stack starts with the return address into the
scheduler that is switching.

The walk keeps to the stack it starts on: each record must lie above the last and below
the stack's top, and within a megabyte of the one before. Program memory is read through
the page tables and the direct map at timer level, without the address space's lock,
which cannot be taken there. A page another processor unmaps or a table it frees during
the walk can make a sample's frames wrong, but every physical address is checked against
the page database first, so the walk reads only memory, never a device.

### Naming addresses

Every labelled reservation is recorded as an image, with its label, range and the base its
offsets count from: when the reservation is labelled while `sample` is traced, and for
every live process when sampling starts and at each drain, which also names the
processes. The Loader labels each object it places with its name and load bias
([locating a fault](loader.md#locating-a-fault)), so an address in an object is the object's
own address less the base. Since each file sits at one base in every process
([address randomization](address-randomization.md)), an image any process recorded names
the address in a process whose own records were lost or never made.

The host tool reads each object's `.dbg` file from the build with `llvm-symbolizer`,
finding it by label as [tools/faults.py](../tools/faults.py) does, and the kernel's from
`build/<arch>/kernel/<mode>-Kernel.dbg`. The kernel records its own frames, and the
functions in its wake records, at the addresses the image was linked at rather than
where boot moved it ([kernel/layout.md](../kernel/layout.md#debugging)), so they read
against that file as they are. Both default from a log in `out/<arch>/<mode>`;
`--symbols` and `--kernel` name them for a log elsewhere. `--symbols` can be given more than
once, and is searched in order: a directory, or `LABEL=FILE` for the unstripped file of the
objects labelled `LABEL`, such as a port's program built in its own checkout:
`--symbols Chromium=../DesktopOS-Ports/build/gclient/chromium/src/out/chromium-x86_64/chrome`.
Inlined functions become frames of their own, and a return address is read one byte back,
inside the call it returns from. The Loader, which the kernel places unlabelled at its link address, is read at the
address itself. What cannot be named keeps its object and offset, or its address.

### Reading samples

- **The report** adds samples by process and by thread, and a table of functions by the
  samples that had them innermost (self) and anywhere on the stack (total).
- **`--flame`** writes folded stacks, one line per distinct stack with its count, root
  first and starting with the process, then the thread's name if it has one, for
  `flamegraph.pl`, `inferno-flamegraph` or [speedscope](https://www.speedscope.app). Kernel
  functions end in `_[k]`.
- **`--within <span>`** keeps only samples taken while their thread was inside a span of
  that name, for the report and `--flame`: the samples inside the slow operation.
- **`trace.json`** carries each thread's samples as a V8 CPU profile (`Profile` and
  `ProfileChunk` events), which Perfetto's JSON importer reads as stack samples on the
  thread's track, named where the thread has a name, with a flame graph of a selection.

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
  spinlock's holder at a higher level, is sampled when it lowers the level, or at the
  switch if it gives up the processor first, so its time lands on the code after it.
- **Function entry and exit.** For the first instructions of a function, before it stores
  its record, and the last, after it loads its caller's, the frame pointer is still the
  caller's, and the sample skips the caller.
- **Code without frame records** ends the walk or takes a wrong turn: hand-written
  assembly that uses the frame pointer register, a port built with
  `-fomit-frame-pointer` (its own flags win over the SDK's), and Rust, whose DesktopOS
  targets keep records only in aarch64's non-leaf functions unless a build passes
  `-C force-frame-pointers=yes` ([the Rust targets](../toolchain/README.md#the-rust-targets)).
  JIT code, such as V8's, has no image to name it.
- **Capacity.** Samples share the kernel's 1 MB per-processor buffers, which drain only on
  request. At the size measured below a buffer holds about fourteen thousand samples,
  fourteen seconds of a busy processor, and less with `sched` recorded as well, so a trace
  started at boot of a long workload drops the later records and counts them. Trace the
  work alone where possible, with `traceControl` around it, `--tests`, or `sample`, which
  reads the buffers as it records.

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

### Sampling a running system

`sample` ([sample.cpp](../apps/sample/sample.cpp)) samples a machine already running,
production included, where nothing was traced at boot and the log is no place for
megabytes of records:

```sh
sample -t 5 -o busy.trace
```

It switches the kernel's `sample` category on with `traceControl` for that many seconds,
ten at most, then back to what it was. It reads what the buffers hold through the
Logger's `readTrace`, which asks the kernel with `traceReadKernel` and needs the right to
read the log (`sample` declares `logger:read`), each second while recording, so that no
processor's buffer fills, and once more at the end. It holds what it reads in memory and
writes the file only once recording has stopped, so the capture's own writes do not load
the filesystem it is measuring. The first read and the last record the
name of every live process and named thread, and the objects each process has placed, as
`traceFlushKernel` does, so a thread that lived only between them is shown by number.
Records already buffered when it starts, from a boot that traced, are read and dropped
first.
`-c` names other kernel categories, `sched` among them; what programs record themselves
never reaches the kernel's buffers, so is not captured. The file is the `TRACE` lines a
flush would have written, which the build machine reports on as on any log, naming
addresses from that build:

```sh
tools/trace-report.py busy.trace --symbols build/x86_64 --kernel build/x86_64/kernel/production-Kernel.dbg
```

The suite's `sample` test runs it for two seconds while one thread spins and another runs
for 100 µs at a time, and checks the file holds at least a hundred samples, names the
spinning thread, and samples the other at least once for every four milliseconds it ran.

### What wakes an idle machine

An idle processor waits until something wakes it: a timer, a device's interrupt, or
another processor making a thread ready for it. Each wake costs power, so a machine
left alone should take few. The `sched` category records each wake with what made
it, and `--wakes` counts them:

```sh
sample -t 10 -c sched -o idle.trace      # on the machine, left alone
tools/trace-report.py idle.trace --wakes --symbols build/aarch64 --kernel build/aarch64/kernel/production-Kernel.dbg
```

It reports wakes a second by what made them, and how many started a processor that
was idle, then the threads timers woke, by process and thread number, with how long
each had slept. A thread that rearms a timer each time it wakes sleeps about the
timer's period, which usually says what armed it. Under QEMU's user network the
guest reaches the host's loopback at 10.0.2.2, so `curl -T idle.trace` to a server
there that accepts uploads brings the file over.

On 2026-11-11, an aarch64 production build under HVF on the Apple M4 Mac mini, booted
with `tools/drive.py run aarch64 --size 1280x800`, left on the desktop with a Terminal
open and captured twice for ten seconds, timers woke idle processors 1.7 times a
second: the Network service's lwIP timers once a second
([network.md](../services/network.md#the-network-service)), and DesktopFs, the
Compositor, the lockup watchdog, Power, the Terminal and the capture itself 0.7 times a
second between them.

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
