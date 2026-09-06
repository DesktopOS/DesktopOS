# Where the time went

`services/stats.md` answers what the machine is doing now. It cannot answer where a period of time
went, because every number it reports is a total since boot with no structure inside it: it can say
that the Loader spent four seconds and not what the four seconds were.

This is the other question. A program says what it is doing and when, the kernel says which thread
each processor is running, and a tool on the build machine puts the two together and prints what
cost the most.

```
  DESKTOP_TRACE_SCOPE(kLoader, "fillLibraries")     library/base/trace.cpp
        │
        ▼
  a buffer, one per thread ──flush──► debugWrite ──► the debug port
                                                          │
                                                          ▼
                                                   <builddir>/run.log
                                                          │
                                                          ▼
                                              tools/trace-report.py
```

## The reader is usually a program

This is the constraint the rest of the design answers to, and it is worth stating first because it
is not the usual one. A tracing system normally ends at a timeline somebody looks at. This one
mostly ends at an agent reading text, so:

- **The default output is a ranked table, not a trace file.** What a reader wants first is which
  spans cost the most and what one of them is made of, and that is three screens of text rather
  than a picture that has to be navigated.
- **The ordering is stable and the numbers are the only thing that varies**, so two reports can be
  compared with `diff`, and `--mode compare` does it properly.
- **A measurement is one command that exits with a code.** `tools/run.py test x86_64 --headless
  --trace` reconfigures, builds, boots, extracts and reports.
- Chrome JSON comes out beside the report, for `ui.perfetto.dev`, on the occasions somebody does
  want the timeline. Nothing depends on it.

## What the numbers do not mean

**They are QEMU's.** Both architectures run under TCG by default -- an x86_64 guest on an Apple
Silicon host cannot have an accelerator, and the aarch64 one is faster without the accelerator it
could have -- so a microsecond here is weighted by emulated instruction count rather than by
anything a processor would do. Instruction-heavy work is overstated against work that waits. Use
them to compare two runs and to rank the parts of one; do not read them as performance.

`-Dqemu_hardware_acceleration=true` changes what a microsecond means rather than making it mean
more: guest code stops being weighted by instruction count and device work starts being weighted by
the cost of leaving the guest. Two reports are comparable only if both runs were built the same
way.

**A flush is in the trace it interrupts.** Writing a buffer to the debug port costs tens of
milliseconds under emulation, and it happens inside whatever span was open at the time. That would
be an unexplained gap charged to the enclosing span, so the flush is recorded as a span of its own
and shows up as a child. It is measurement, not the thing being measured, and a reader subtracting
it is right to.

**A flush inflates whatever span contained it.** It appears as a child, so it can be subtracted,
but the enclosing span's total includes it. Tracing `rpc` across a whole test run costs about a
third of the run in flushes, which is the transport being a text console under emulation. Scope
tracing to what is being measured.

**The tail of a run is missing.** A thread's records reach the port when its buffer fills, so
whatever a thread had buffered when the machine stopped never left it. The report says how many
spans never ended rather than quietly closing them.

## The record

`common-include/desktop/trace_record.h`, shared by the kernel, the base library and -- mirrored by
hand, the way `tools/lz4.py` mirrors the compressor -- the host tool.

**Names are copied in rather than interned.** A table of strings would be smaller on the wire and
would cost three things: a second structure to keep right, a protocol for handing it to a reader,
and a failure mode where a block arrives before the table that explains it. Copying a string
literal is a few nanoseconds and the format stays self-describing.

**A span is a begin and an end rather than one record carrying a duration.** The duration would be
half the records and would need no pairing. It was rejected because a span that never ends is a
hang, which is exactly the thing worth seeing, and a format that can only describe finished work
cannot describe one. Both ends carry the name, so a lost end can be recovered from by unwinding to
the matching one instead of mis-attributing everything after it.

**Thread identities are full width.** They are drawn from the same counter as processes and have
gaps in them, so the low half is not a safe name for one.

## One buffer per thread

**A profiler that takes a lock is measuring itself**, and the contention would land on exactly the
paths worth measuring. So a thread has its own buffer, is the only writer, and drains it itself.
Nothing here is atomic except the category mask.

The buffer is allocated on the thread's first record and only when tracing is on, so a thread that
never traces costs one predictable branch and no memory. What is thread-local is a pointer, not the
64 KiB, which is why turning tracing on does not change every thread's TLS block.

The consequence is that **nothing can flush another thread's buffer.** That is the price of not
locking, and it is why `traceFlush` is worth calling by hand at the end of something measured
rather than left to the high-water mark.

**A record produced during a flush is counted, not written.** The flush goes through the system call
layer, which the RPC category traces, and a record appended to the buffer being read would corrupt
it. The count is emitted as a record of its own at the next opportunity, because a trace with a hole
in it has to say so or the hole reads as a quiet period.

## What the kernel adds

Two things no program can say about itself, in `kernel/kernel/trace.cpp`.

**Which thread each processor is running.** This is what turns a set of spans into a picture: a span
waiting on another process and a span computing look identical until something says the thread was
not on a processor. The record rides the clock read `Thread::selectThread` was already making to
start the next quantum -- the same trade the processor time beside it makes -- so it costs an append
to this processor's buffer and nothing else.

**What a page fault cost.** That one does pay for a clock read at each end, which is why it is in a
category of its own rather than left on.

The buffers are per processor, and **nothing on a trace path flushes them.** A flush takes the debug
port's lock and writes kilobytes through an emulated device; doing that from inside the scheduler
would hold the scheduler's lock across it and distort the thing being measured. So the buffers are a
megabyte each, they drain when `traceFlushKernel` asks, and what did not fit is counted and
reported. A whole boot traced end to end will drop records and will say so; scoping tracing to what
is being measured is what avoids it.

**Names are attached at the flush, not at the switch.** A scheduling record carries an identity,
because the scheduler has no business copying a name on every switch. The flush walks the live list
first -- it is at passive level with nothing held, so it may -- and emits a name for each process.
It drains before it does that, because a name appended to a buffer that is already full is a name
that is dropped, which is exactly what happened the first time. A process that starts and ends
between two flushes is the one case that goes unnamed, and the report says `process <id>` for it
rather than inventing something.

**The kernel's mask answers to the same key.** It has no environment to read, so `traceControl` sets
it, and the Loader calls that with what `Boot.json` said. "Trace scheduling" should not mean asking
two things in two places.

## Round trips, and why they are not ordinary spans

In a system where walking a path is one call per component, RPC is the category that makes any
cross-service delay legible. `base::rpc::Client::call` opens a span before the write, so it covers
encoding, the channel write and the wait, and `release` closes it -- the one point every call
reaches, since a client that stops resumes its waiters with an error so they arrive there too.

**They are asynchronous spans, matched by identity rather than by position on a stack.** Two calls
issued from one executor are both outstanding at once and do not contain each other, so a
begin-and-end pair read as a stack closes the wrong one. The host still parents each call to
whatever span was open on the thread when it started, which is what lets a round trip count towards
the phase that issued it, and it clamps self time at zero because a call issued at the end of a
phase can outlive it.

**The name is spelled by the generated request.** `Directory.open` is the only name worth having,
and the only place both halves of it are known at compile time is the generated `send()`: the
transport has the interface and the caller has the method, and neither has the other. So
`capnpc-desktop.py` passes a literal, and a hand-written caller that does not gets `rpc call`.

**A watch is an outstanding call by design.** `DeviceRegistry.watch` reports minutes, and that is
correct rather than a cost: nothing is wrong with a call that is waiting to be told something.

### No flow records on the wire

The plan had the client stamp an identity the server would echo, so a reader could follow one
operation across a process boundary. It is not here, and the reason is the header: `MessageHeader`
is exactly 24 bytes with no spare field, so carrying one means growing every message by eight bytes
and bumping the wire revision -- a permanent cost on every call in the system, to draw arrows in a
viewer this is deliberately not optimized for. What the arrows would have shown is already
readable: the client span says how long the round trip took, and the scheduling records say which
process was on a processor while it waited.

If a timeline view ever becomes the point, the header has room to grow and the magic already exists
to say so.

## The transport is the debug port

Not the Logger. `services/output.md` splits what the system says about itself from what a program
prints, and a trace block is a third thing: it is neither a sentence nor output, it is measurement
in transit. The argument that keeps `debugWrite` reachable from every program without a right --
that the Logger is not always there -- applies to it exactly, and the Loader, which is the process
this most needs to see inside, is one of the programs that cannot reach a Logger.

Base64 rather than hex, because the port is a text stream and hex would double a transport that is
already the expensive part.

**One `debugWrite` per line, and lines rather than one big call.** The port's lock is what stops one
processor's line interleaving with another's, so a line split across two calls could not be put back
together; and the lock is a spinlock at high interrupt level, so a single call carrying a whole
64 KiB buffer would hold it far too long. A line is about a kilobyte.

A thread's blocks are one byte stream cut at a fixed length, so a record may straddle two of them.
The line carries the thread as well as the process because two threads flushing at once interleave
their lines, and a sequence space shared between them could not be reassembled.

## Turning it on

`DESKTOP_TRACE` in the environment, holding category names separated by commas, or `all`.

Categories rather than a level, because these are not ordered: somebody investigating storage wants
blocks and page faults and nothing else, and no threshold expresses that. An unrecognised name is
ignored rather than refused, so a category added later does not stop an older program from starting.

The environment is the mechanism because the Loader already passes one to every process it builds,
so nothing new had to exist for a request to reach everything. The Loader's own copy cannot come
from there -- the kernel starts it and hands it no environment -- so it comes from the kernel
command line's `trace=`, or from `traceCategories` in `Boot.json` when the line says nothing. Either
way the Loader applies it to itself, to the kernel through `traceControl`, and to every child's
environment. One request, every process.

**The command line wins, and an empty value is an answer.** `trace=` on its own turns off an install
whose `Boot.json` traces, because the line is what somebody asked for this once and the file is what
the install does every time. `library/commandline.md` says how the line reaches the Loader.

`tools/run.py --trace=<categories>` writes that word and costs no rebuild.
`-Dtrace_categories=` still writes the `Boot.json` key, for an install that should trace wherever it
boots.

## The benchmark

`tools/run.py test <arch> --headless` prints one line:

```
Launch benchmark: 10 runs, min 55070 us, median 56007 us, max 56638 us, mean 55784 us.
```

Ten launches of a trivial program through the Loader, waited for until each has exited -- the call
answering is not the launch finishing, since the first thread has been started and has not run. The
first launch is discarded: it faults the program and its libraries in cold, through a compressed
volume and a block device, and averaging that in makes the benchmark answer a different question
depending on what ran before it. What is left is repeatable to about one per cent.

It is a log line rather than a trace record because it has to be readable whether or not anything
is being traced. It is *also* a counter, so `--mode compare` puts two runs' numbers side by side --
which is the loop this exists for: measure, change, measure.

## What is not here

Named so that their absence is a decision.

**A service.** Nothing in this asks anything, and the one thing a service would add -- a place to
turn categories on while the machine is running -- is not what the command line gives, which is a
decision made once per boot. It is still not worth a channel every traced program would have to hold
open.

**A cheap timestamp.** Every user-space record costs a `clockGet` trap, because there is no shared
time page and no vDSO. At the scale phase 1 measures -- spans of tens of microseconds and up -- the
trap is noise. It stops being noise the moment anything traces inside the RPC layer or at a system
call boundary, and that is the point at which a read-only page carrying the boot time and the tick
scale becomes necessary. It would make `clock_gettime` faster for everything else at the same time.

**Sampling.** Spans show where time is spent waiting; they say nothing about a loop. The pieces for
a sampling profiler are already in the tree -- a per-processor timer, libunwind for the panic
backtrace, and a `.dbg` file with full symbols beside every image -- and `llvm-symbolizer` on the
build machine is the whole of the host side.

## Phases

| | | |
|---|---|---|
| 1 | The record, the buffer, the transport, the host report, and the Loader's launch phases | done |
| 2 | Kernel tracing: scheduling, page faults, the pager | done |
| 3 | RPC spans, named by the generated request | done |
| 4 | Storage and filesystem spans, and a benchmark whose number can be compared across runs | done |
| 5 | Fix what the numbers name | |

### What is measured

`app` is what a program says about its own work, and the rest are places in the system:
`loader` the phases of a launch and dynamic linking, `rpc` every round trip, `sched` which thread a
processor is running, `pager` faults and pager requests, `block` transfers to and from a device,
and `fs` filling a page of a file and what a format does underneath it. There is no category that
nothing emits: one was declared for the allocators, nothing ever produced a record in it, and a
request for it would have been silence with no explanation, so it was removed rather than left.

### What it says about a launch

`tools/run.py test x86_64 --headless --trace=loader,rpc`, then `--tree startFromNamespace`. Over the
149 launches a test run makes, a launch divides roughly:

| | | |
|---|---|---|
| `startWith` | 34% | relocation and placement, no round trips at all |
| `fillLibraries` | 34% | 7 `Directory.open` and 7 `File.map` per launch, plus a `Directory.list` |
| `walkToProgram` | 17% | about 4 round trips |
| `walkToLibraries` | 6% | 3 round trips |
| `reachNamespace` | 3% | `Provider.connect` and `Vfs.root` |
| `mapProgram` | 2% | one `File.map` |

Which is about **24 round trips per launch**, and confirms three things that were suspected and
unmeasured:

- Opening and mapping **all seven** shared objects in `/Desktop/Libraries` on every launch, and
  tearing them down again, is the largest single item. A toybox command uses three of them, so
  eight of those fourteen calls are for libraries the program never loads.
- Relocating the same three system libraries from scratch every time is the same size again, and
  costs no round trips -- it is pure work being repeated.
- A quarter of a launch is walking two paths from the root at one call per component, twice over
  the same `/Desktop` prefix.

None of it is fixed yet. The point was to stop guessing which of them mattered.
