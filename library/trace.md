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

**They are QEMU's.** Both architectures run under TCG -- there is no accelerator, and an x86_64
guest on an Apple Silicon host cannot have one -- so a microsecond here is weighted by emulated
instruction count rather than by anything a processor would do. Instruction-heavy work is
overstated against work that waits. Use them to compare two runs and to rank the parts of one; do
not read them as performance.

**A flush is in the trace it interrupts.** Writing a buffer to the debug port costs tens of
milliseconds under emulation, and it happens inside whatever span was open at the time. That would
be an unexplained gap charged to the enclosing span, so the flush is recorded as a span of its own
and shows up as a child. It is measurement, not the thing being measured, and a reader subtracting
it is right to.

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
from there -- the kernel starts it and hands it no environment -- so it comes from `traceCategories`
in `Boot.json`, which the Loader applies to itself and then appends to every child's environment.
One key, every process.

`-Dtrace_categories=` writes that key. It is a build option rather than something settable at boot
because there is no kernel command line; see below.

## What is not here

Named so that their absence is a decision.

**A service.** Nothing in this asks anything, and the one thing a service would add -- a place to
turn categories on at run time -- is better served by the command line the system does not yet have
than by a channel every traced program would have to hold open.

**A cheap timestamp.** Every user-space record costs a `clockGet` trap, because there is no shared
time page and no vDSO. At the scale phase 1 measures -- spans of tens of microseconds and up -- the
trap is noise. It stops being noise the moment anything traces inside the RPC layer or at a system
call boundary, and that is the point at which a read-only page carrying the boot time and the tick
scale becomes necessary. It would make `clock_gettime` faster for everything else at the same time.

**A kernel command line.** There is none, so what is traced is baked into an image and changing it
is a rebuild. `user-include/base/log.h` already argues that the point of a level is letting somebody
who is not the author decide later and without rebuilding, and the trace mask wants the same thing
for the same reason. This is a real gap and it is not tracing's alone -- the log level has it too.

**Sampling.** Spans show where time is spent waiting; they say nothing about a loop. The pieces for
a sampling profiler are already in the tree -- a per-processor timer, libunwind for the panic
backtrace, and a `.dbg` file with full symbols beside every image -- and `llvm-symbolizer` on the
build machine is the whole of the host side.

## Phases

| | | |
|---|---|---|
| 1 | The record, the buffer, the transport, the host report, and the Loader's launch phases | done |
| 2 | Kernel tracing: scheduling, page faults, the pager | done |
| 3 | RPC spans, and flows linking a call to the far side of it | |
| 4 | Storage and filesystem spans, and a benchmark whose number can be compared across runs | |
| 5 | Read what it says about a launch, and fix what it names | |

### What phase 1 already says about a launch

Measured over the 140 launches a test run makes, with `-Dtrace_categories=loader`. A launch averages
about 20 milliseconds of emulated time, and it divides roughly:

| | |
|---|---|
| `fillLibraries` | 30% |
| `relocateObjects` | 26% |
| `walkToProgram` + `walkToLibraries` + `reachNamespace` | 25% |
| `resolveGraph` + `placeObjects` | 6% |
| the rest of `buildProcess`, not yet broken down | 6% |
| `mapProgram` | 2% |

Which confirms three things that were suspected and unmeasured: that opening and mapping all seven
shared objects in `/Desktop/Libraries` on every launch is the largest single item, that relocating
the same three system libraries from scratch every time is the second, and that a quarter of a
launch is spent walking two paths from the root at one round trip per component. None of those is
fixed yet. The point of phase 1 was to stop guessing which of them mattered.
