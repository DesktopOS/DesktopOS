# Scheduler design

**Mostly a proposal.** Sections marked **Done** describe the tree; everything else is
a design not yet built. For what the scheduler does today see
[thread.cpp](process/thread.cpp), and for the wait handoff protocol every change here
has to preserve see [scheduling.md](scheduling.md).

The goal is low interactive latency and low idle power on desktop and laptop
machines, without giving foreground work disproportionate CPU bandwidth.

## What exists today

[thread.cpp](process/thread.cpp) runs nine fixed priority levels. A thread's
absolute priority is its process's priority plus its own offset, clamped to 0-8.
Each level has one FIFO queue, all of them global and covered by one
`SchedulerLock`.

`selectThread` takes the front of the highest non-empty queue. There is no aging and
no decay, so a busy thread starves everything below it indefinitely. `schedule()`
makes a global decision: it prefers idle processors, then finds the lowest priority
thread running anywhere and preempts it.

A thread that outranks what is running takes the processor at once. Between threads of
one level it is the slices that decide, which is [the fair class](#fair-scheduling).

Relevant properties, because the design below either keeps or replaces each one:

| Property | Today |
|---|---|
| Run queues | Global, one per priority level, one lock |
| Within a level | EEVDF: eligibility and earliest virtual deadline |
| Policy | Strict priority between levels, fair within one |
| Slice | 1 ms interactive, 3 ms normal, 9 ms background |
| Preemption timer | One per processor, armed by that processor |
| Tick | None; the timer is one-shot |
| Timer arming granularity | 1 µs on both |
| Topology | None beyond a local APIC or affinity number |
| Power management | Idle states from ACPI `_CST` ([idle.md](idle.md)) and, on x86-64, performance states from `_PSS` ([performance.md](performance.md)) |
| Priority from user space | `processSetPriority`, needing `SystemRights::kRaisePriority` above normal; `threadSetPriority` within the process's level and below ([scheduling.md](scheduling.md#priority)) |
| Latency class from user space | `threadSetLatency`, for the calling thread; interactive also runs at the fastest performance state |
| Yield | `threadYield` moves the caller's deadline a slice later and reschedules if a thread at its level or above is queued; lower levels never run because of it |
| Scheduling groups | None; processes are a flat set |

Two of these are worth calling out as advantages. User space sets priority only
through two calls built for this tree, with no Unix `nice` semantics to preserve:
`setpriority` is not implemented. And the scheduler is already tickless, which is
usually the hard part to retrofit.

## Separate concepts

Fixed priority conflates four questions. Keeping them apart is the organising idea
of this design.

**Entitlement** is how much CPU an entity should receive over time relative to
others. It is a weight. Receiving keyboard focus should not change it.

**Latency preference** is how soon an entity should get a chance to run once it is
runnable. It is expressed as a requested slice length: a shorter request makes an
EEVDF-style scheduler come back to that entity sooner without giving it more
long-term bandwidth.

**Timing guarantee** is a reservation: this much runtime in each period. It belongs
to a small set of authorised workloads and requires admission control.

**Sponsorship** is whose entitlement the work is charged against. It is normally the
thread's own process, and for an authorised service handling a client request it may
temporarily be the client's.

A starting latency mapping, as policy rather than ABI:

| Class | Requested slice |
|---|---:|
| Interactive | 0.5-1 ms |
| Normal | 2-4 ms |
| Background | 6-12 ms |

These numbers are why the [prerequisites](#prerequisites) came first: none of them
can be expressed by a timer that arms in milliseconds.

A requested slice only buys latency in a scheduler that selects by deadline. Selection
today is priority then FIFO — `selectThread` takes the front of the highest non-empty
queue — so a slice length changes nothing about *who* runs next, only how long the
thread that is running keeps its processor. Shortening one thread's slice would raise
the switch rate and help that thread not at all. This is why requested slices belong
with the EEVDF work rather than ahead of it: there, the slice is what sets the virtual
deadline that selection reads.

## Work contexts

User space here is asynchronous. `portWait` and `futexWait` are the only system
calls that block; everything else returns rather than waiting. A logical request
crosses several processes without any thread staying blocked for it:

```text
application → filesystem service → block service → NVMe driver
```

Each hop is a message and an executor dispatch. No thread's lifetime corresponds to
the request, so there is no thread to donate a scheduling context to. This is why
seL4-style donation across synchronous IPC is not the right primitive for this
system, however clean it is in one.

The unit of propagation is therefore a kernel-managed **work context**: the
statement that the CPU work being done right now is causally part of some operation.
It carries a sponsor, a latency class, an optional soft deadline, an optional
reservation reference, and a propagation depth. It does not describe the user-mode
coroutine and does not expose scheduler internals.

Propagation rules matter as much as the mechanism. A receiving endpoint constrains
what it will inherit, so an untrusted process cannot obtain privileged scheduling by
sending a message to a service. Depth is bounded — 8 or 16 hops — because service
graphs contain cycles.

Soft latency propagates by default. Sponsorship and reservations require
authorisation.

### Where contexts attach

Two transports carry work, and they are not equally ready for this.

**Ports** are the good case. [`PortPacket`](../common-include/base/system/port.h)
already carries a `key` the kernel only relays, and its `Type` reserves arms for
kernel senders. Interrupts already arrive this way, through `objectWaitAsync`, so an
interrupt object is a natural place to configure a scheduling profile — input as
interactive, an audio period as a reservation.

Two problems have to be settled before writing the ABI:

- `PortPacket` is a fixed 48-byte layout whose union arms are tied together by a
  `static_assert`, and the `user` arm fills its 32 bytes. A context reference has to
  live outside the union, which grows the structure and touches every caller. It is
  much cheaper to reserve the field now than after more code depends on the layout.

- `portWait` returns a *batch* of packets, clamped to `Port::kMaxBatch`. The
  attractive claim that the common executor loop needs no extra system call assumes
  one packet per return. With several packets carrying several contexts, either the
  kernel installs none and the executor adopts per packet — which gives up the
  syscall-free fast path — or it installs the most urgent and the executor adopts as
  it dispatches. This choice shapes the ABI and should be made first.

**Channels** are the hard case, and the largest piece of work in this design.
[`channelWrite`/`channelRead`](../common-include/base/system/channel.h) have no
metadata slot, and a channel signals readiness only through `objectWaitAsync`, which
produces one `kSignal` packet naming the signals that fired and a count hint. There is no per-message packet at
all. Since Cap'n Proto over channels is the primary RPC transport, carried by
[`libbase-cpp`](../library/README.md), propagating context through real RPC means
either adding a per-message context slot to both calls, or accepting a
coarse aggregate hint — "this channel has interactive work" — used only for
placement and preemption until the message is read.

This is its own phase with its own cost. It should not be a bullet inside the
work-context phase.

### Executors

[library/executor.md](../library/executor.md) states that an `Executor` runs on one
thread, that its ready queue is not synchronized for concurrent use, and that
parallel execution is a proposal to be avoided until measurements demand it. The
few threads beside executors do one blocking job each: ACPICA's event handlers, the
Compositor's GPU present wait, the Logger's keeper, and the wireless layer's timeout
and task threads.

So the parts of an asynchronous scheduler design that assume worker pools do not
apply here yet:

- There is no work stealing between executor workers.
- A packet cannot wake sixteen threads and have fifteen lose the race; there is one
  thread per port.
- `sched_work_adopt`/`sched_work_clear` for user-space task switches only pay for
  themselves with pools. In a single-threaded executor the whole ready queue belongs
  to one thread, whose context is whatever packet it last received.

Explicit adoption calls should wait until `Executor::post` and a worker pool exist.
Until then a context installed by `portWait` covers the dispatch that follows it.

One smaller gap: separating service classes onto different queues is the usual
advice for keeping background traffic from queueing ahead of interactive traffic,
and ports here are strict FIFO by design, which is right. But `portWait` takes one
port handle and an executor waits on one port, so multiple lanes need either
multiple threads or a port-set concept that does not exist.

### Futexes

A thread in `futexWait` is still doing the same logical work, unlike an idle
executor in `portWait`, so its context is preserved across the wait rather than
cleared.

Priority inversion needs the kernel to know who is blocking progress, which an
ordinary futex does not say. A form carrying the owner's identity would let the owner
receive a temporary latency boost, released when the lock is. Urgency only, not
sponsorship: boosting latency avoids the inversion without double-charging anyone.

## Fair scheduling

**Done, within a level.** Each thread tracks a virtual runtime, a virtual deadline and
a requested slice. A thread that has had no more than its share of its level is
eligible; among eligible threads the level runs the one whose slice ends soonest.

### Inside a level, not across the machine

The hierarchy this design started from -- deadline, then one fair class, then idle --
cannot be applied here, because the kernel's own threads state strict priority as a
requirement. The reaper is "above everything that can produce work for it, so that the
memory a dead thread and a dead process are holding comes back before whatever asked
for their death runs again"; the reclaim sweep is below everything that runs because
somebody asked for something, because "a sweep that preempted a fault would be taking
the time of the thread it is trying to help". One flat fair class breaks both.

So strict priority still separates the nine levels, and the fair class is what happens
inside one. That is not a compromise worth apologising for: nearly every thread in the
system sits at `kNormal`, so the common case is entirely within a level, and it is the
10 ms floor on a same-level wakeup that this was for.

Each level keeps its own virtual clock, advanced by the service delivered divided by
the threads dividing it. **Virtual runtime is meaningless across levels**: a thread
arriving from a busier level brings a number measured on a faster clock, and would sit
ineligible -- which is to say starved -- until this level's clock caught up. A thread
joining a level it has no history at is placed at that level's clock.

### Lag, and why it is bounded rather than erased

A waking thread is placed at most one slice behind its level's clock.

Being a little behind is what makes a wakeup worth acting on. A thread already on a
processor was eligible when it was chosen, so its deadline is at most a slice past the
clock; a waking thread pinned exactly *to* the clock can therefore never be preferred
to it. Pinned there, nothing woken ever preempts anything and every reply waits for
the slice of whichever thread sent it -- which on one processor is every message in the
system arriving a slice late. Erasing lag looks like the safe choice and quietly
removes the whole latency benefit.

One slice and no more, because unbounded it is an entitlement machine: a thread that
sleeps while the clock runs on would come back arbitrarily far behind it and hold a
processor until the gap closed. A slice is what any thread gets in its turn, so a slice
is the most sleeping can be worth. Debt is kept either way, so a sleep/wake cycle
cannot clear one.

### What is deliberately not there yet

**Weights.** Every thread on a level divides it equally, which is the proportional-fair
answer when nothing can express a different entitlement -- and nothing can, because
entitlement belongs to the group work below. Adding a weight is two divisions once
there is something to set it.

**A tree.** Selection walks the level's list. The design calls for an augmented tree at
`O(log n)`, which is right for hundreds of runnable threads; this system runs single
digits, where the walk is faster and far easier to be sure of. The policy above it does
not change when the structure does.

### Traps it flushed out

Four of these were found only by the test, and each one left some thread holding a
processor while another had none of it.

- A running thread's virtual runtime is only brought up to date when it is switched
  *off* a processor. Asking whether it has spent its slice without adding the time
  since it was switched in asks whether it had spent the slice before it was given one:
  the answer is always no, so nothing is ever preempted.
- Preempting only for a nearer deadline starves a long slice by construction. Its
  deadline is far off, so threads that keep renewing theirs are always preferred. A
  victim that has already spent its slice has to be preempted whatever the deadlines
  say.
- Ranking victims by the latest deadline picks the thread most recently given a turn. A
  thread that has overrun still carries the deadline its slice began with, which is old
  and therefore early. Rank by service taken.
- `reschedule()` queued one deferred call for the whole machine, and a deferred call can
  be queued to one processor at a time. Once every processor armed its own slice timer,
  most expiries were refused and dropped. It is per processor now.
- Adding fields to `Thread` moved `returnCode_` past the ±255 byte reach of an aarch64
  load, which the assembly offsets use. The fair state sits at the end of the class.

### Measured

[fair_test.cpp](process/fair_test.cpp), run at boot so the level holds only its own
threads. Eight threads sharing one level for 200 ms, and a thread wanting a
1 ms slice waking behind threads holding 9 ms ones at the same level:

| | Even division | Interactive wake |
|---|---|---:|
| aarch64 | 95357-104572 µs | 483 µs |
| aarch64 `--hardware` | 92038-107367 µs | 1040 µs |
| x86_64 | 86930-109795 µs | 1058 µs |
| x86_64 `--hardware` | 96679-108718 µs | 671 µs |
| either, `smp=1` | 100309-100924 µs | 982 µs |

An even division would be 100 ms each. The wake figures are [the wake
path](#the-wake-path) rather than the scheduler, against a 10 ms floor before.

### Groups

Fairness should hold between applications, not between all threads, so that spawning
a hundred threads does not multiply an application's bandwidth. That needs a
scheduling group, and **no job or group object exists today** — processes are a flat
set with a priority. Creating one is a capability-system change: a kernel object
with handles, rights, and a place in the process tree. It is not scheduler
bookkeeping, and the same object is what per-job urgency caps and a user-facing
quality-of-service API would hang off.

Two levels, `root → group → threads`, is enough to start.

## Deadline scheduling

A reservation is runtime within a period, enforced with a budget — EDF plus a
constant bandwidth server. Admission control keeps admitted utilisation below a
fraction of capacity, somewhere near 70-80% initially, leaving room for fair work,
interrupts, and estimation error.

Two rules keep reservations from inflating as a request crosses services. A
reservation propagating through a work context is *referenced, not copied*, so
execution in two services consumes one budget. And a reservation is *serial*: if a
deadline operation fans out, only one strand may consume the reservation at a time
and the rest run as fair work. Parallel reservations need explicit multi-CPU
admission analysis and should not appear by accident.

On overrun the default should be to lose deadline eligibility and continue as fair
work until replenishment, rather than continuing at deadline priority, which would
destroy the isolation the class exists for.

The first implementation should admit against a single CPU or a tightly defined
domain, which avoids global EDF.

**This class has no consumer yet.** Audio, the workload the model is designed around,
runs in the fair class at high priority ([scheduling.md](scheduling.md#who-runs-above-normal)),
and nothing has measured it missing a period there. Building admission control and
budget propagation against a hypothetical need is how the details go quietly wrong. The compositor's display pipeline is the only plausible near-term
candidate, and its frame deadline should be *measured* with
[tracing](../library/trace.md) before concluding that a fair class with short slices
is not enough.

## Placement and power

When a thread becomes runnable the scheduler should choose a CPU rather than a global
queue, weighing predicted queue delay against migration cost, idle exit cost,
incremental energy, and a bonus for the previous CPU. Energy-aware placement does not
mean always packing: it means paying to wake hardware when the latency benefit
justifies it. A background task stays on a busy CPU; an interactive task may be worth
waking a deeply idle one for.

Above that sits a preferred active CPU set, expanded aggressively and contracted
conservatively with a hysteresis period of tens to hundreds of milliseconds, so
bursty desktop work does not power cores up and down repeatedly.

All of this needs two things the kernel does not have.

**A topology model.** The processor control block has an APIC or affinity number and
nothing else — no core, SMT sibling, shared cache, cluster, frequency domain,
package, or NUMA node. Capacity-normalised utilisation, topology-ordered stealing,
and package idle states all need this first. In a microkernel it raises a boundary
question this design does not settle: ACPI runs as a **user-space service**, so
either the kernel gains its own MADT, SRAT and CPPC parsing, or the ACPI service
pushes topology in at boot. That decision should be made explicitly.

**A platform power layer.** A first one exists: the Acpi service gives the kernel each
processor's idle states ([idle.md](idle.md)) and, on x86-64, its performance states
([performance.md](performance.md)), and the kernel chooses among them per processor
from residency and busy time. There is no CPPC or HWP, no package-level policy and no
power modes. Coming back from a halted processor costs about a millisecond of a
wakeup under QEMU against 8 µs of scheduling, so idle exit is the term worth measuring
first; see [the wake path](#the-wake-path).

It should therefore be a separate project. The scheduler's part is to export
utilisation — a decaying average plus a faster burst estimate, since a GUI thread
that sleeps 200 ms and then computes for 3 ms has low average utilisation and should
not be assumed to need a few percent of a CPU immediately after waking. Power policy
consumes that. Note that any per-entity estimate updated on every scheduling event
adds work to `selectThread`, whose accounting is deliberately cheap today; it should
be measured against the existing cost.

## Timers

The scheduler is already tickless, and [`Timer`](include/kernel/timer.h) already
takes a minimum and maximum expiration, which is exactly the primitive timer
coalescing needs. Slack should follow the same latency model as scheduling: tight for
interactive work, loose for background work, so that several maintenance wakeups
become one.

A timer should not implicitly capture the work context active when it was created.
Timers routinely outlive the request that armed them, so capturing a request context
should be explicit.

## Prerequisites

Two things have to be true before any of the above means anything, and neither is
usually listed as scheduler work. Both are now done.

### Microsecond timer arming

**Done.** [`setApicTimer`](arch/x86_64/apic.cpp) took milliseconds and
[`setTimer`](arch/x86_64/time.cpp) rounded up to the next one, so a 0.5 ms
interactive slice, ±50 µs of timer slack and a 600 µs audio budget were all
unrepresentable — a budget shorter than the timer enforcing it cannot be enforced at
all. The local APIC's initial count is in APIC cycles, so this was a software limit.
`setApicTimer` now takes microseconds and scales them by the calibrated cycles per
millisecond. aarch64 [already scaled to counter ticks](arch/aarch64/time.cpp) and did
not change.

A boot asks for sub-millisecond deadlines constantly, and every one of them used to
become a millisecond, so this is not only a scheduler concern.

The gain is not visible in end-to-end wake latency under emulation, where a 500 µs
deadline measured from user space is answered in roughly 1.4 ms either way. That is
emulation and not this code; see [the wake path](#the-wake-path). The arming itself was
confirmed directly, by logging the computed cycle counts.

### Per-CPU preemption deadlines

**Done.** `requestTimer` recorded one global `NextDueTime` and queued a DPC to
processor 0, which was the only processor that ever armed a comparator — the x86-64
handler asserted as much. A deadline for a thread running elsewhere was therefore
programmed on processor 0, which then sent an IPI.

The hardware was never the obstacle. Both architectures already configure a timer on
every processor: the local APIC's LVT entry is written wherever `initializeApic` runs,
and `CNTV_CTL_EL0`/`CNTV_TVAL_EL0` are per-processor registers whose interrupt is
private. Only the software funnelled through one processor.

Two deadlines are now distinguished, because they were conflated in `requestTimer`:

| | Owner | Armed by |
|---|---|---|
| `requestTimer` | the machine's timer queue | processor 0, through a DPC |
| `requestPreemption` | this processor's next scheduling decision | the calling processor, directly |

A processor's comparator is armed for the earlier of its own
`ProcessorControlBlock::schedulerDeadline` and, on processor 0 alone, the queue's
`NextDueTime`. Nothing else can reach another processor's registers, which is why
`schedule()` asks for its own re-examination on the processor it is already running on
rather than on the processor it intends to preempt.

The arming runs at timer level so that the handler cannot land between lowering a
deadline and arming for it, and `requestPreemption` only ever moves a deadline
sooner — a later one is already covered, and overwriting would drop whatever asked for
the earlier.

Confirmed by instrumenting the handler: all four processors now take their own timer
interrupts, where previously only processor 0 did.

## Wakeup preemption

**Done.** A thread that outranks everything running is given a processor at once. It used
to wait out a fixed minimum quantum first -- up to 10 ms, on every wakeup, whatever
either thread's priority was -- which is strict priority not being strict.

[wakeup_test.cpp](process/wakeup_test.cpp) measures it, and needs the critical level,
which user space cannot reach: one spinner below everything else, one fewer than the processor count
above it, and the sleeping thread at the top. That arrangement matters, because the delay
needed the *lowest* priority running anywhere to be on a processor it had only just been
given -- a machine with sustained low priority load everywhere is past the quantum and was
preempted either way, so a test that filled every processor with equals proved nothing.

Against the old rule it measured 9504 µs of lateness on a 2 ms deadline, which is the
remainder of the quantum and what arithmetic predicts. It now measures 576-1125 µs under
TCG and 7-8 µs on hardware; what is left is not the scheduler, but [the wake
path](#the-wake-path).

## The wake path

Measured 2026-09-20 on a ten-core Apple silicon host: four processors, 1 GB, a 2 ms
timer deadline taken sixteen times with the best round reported, three runs of each
configuration. Under HVF the guest's instructions and its generic timer run on the
hardware, so what it measures is this code; under TCG everything is interpreted and what
it measures is mostly QEMU.

    tools/run.py test aarch64 --headless
    # and that build's QEMU line with -M virt,gic-version=3,msi=gicv2m,accel=hvf and
    # -cpu host, which the qemu_hardware_acceleration option sets. The option changes
    # only the QEMU command, so the same build serves both.

Microseconds past the deadline, cumulative, as a temporary probe latched them at the
timer interrupt, at the point the timer is signalled, at the selection of the thread, and
on its return:

| | interrupt | signal | selected | running |
|---|---:|---:|---:|---:|
| HVF, a thread on every processor | 0 | 4-5 | 7-8 | **7-8** |
| HVF, machine idle | 878-1004 | 884-1009 | 888-1013 | **890-1014** |
| TCG, both architectures, every processor busy | 65-541 | 115-554 | 130-572 | **197-594** |

So the scheduler's share of a wakeup is **7-8 µs**: about 4 µs to get out of the timer
interrupt and into the deferred call that signals the timer, 3 µs through the wake, the
run queue and the inter-processor interrupt, and under 1 µs for the switch itself. The
generic timer is exact -- the interrupt lands at the deadline, not after it.

The TCG spread is the measurement to distrust. It varies by a factor of eight between
runs of the same build, the variation is all in the interrupt term, and the software
terms behind it stay near 40 µs throughout, which is what a host scheduling its own
threads looks like rather than a guest doing work.

Two conclusions follow.

**Requested slices of 0.5-1 ms are not near any floor.** The earlier reading of roughly
1 ms for a wakeup was TCG, and taking it for this code was wrong: it is over two orders
of magnitude above what the path costs. Nothing about the software argues for longer
slices than the latency classes ask for.

**Idle exit, not scheduling, is what a wakeup waits for.** A processor executing
anything takes the interrupt at the deadline; a halted one takes about a millisecond to
come back. QEMU's own wake path is most of that number and it does not predict a real
machine, where a C-state exit is tens to hundreds of microseconds rather than a
thousand. The shape holds either way, and it is the shape
[placement](#placement-and-power) is built around: the cost of waking a sleeping
processor is the term that dominates, which is why an interactive wakeup can be worth
sending to a processor that is already awake, and why measuring idle exit on real
hardware comes before tuning any of it.

## Sequencing

The dependency order below differs from the obvious one. Per-CPU queues, work
stealing, and hierarchical groups are engineered for hundreds of runnable threads.
This system's services and drivers are each mostly one thread with one executor,
with a few helper threads, so the runnable thread count is routinely in single
digits. Those changes would measure as close to nothing here
while costing the riskiest rework in the plan. The near-term wins for interactive
latency and battery life are microsecond timers, wakeup preemption, and idle states.

| Phase | Work | Why here |
|---|---|---|
| 0 | Microsecond arming, then per-CPU preemption deadlines | **Done.** Prerequisite for slices and deadlines both |
| 1 | Wakeup preemption on the existing priority scheduler | **Done.** Strict priority made strict, without touching the wait handoff |
| 2 | EEVDF fair class and requested slices, still one global queue | **Done.** Fixes starvation, and is where a requested slice starts to mean something |
| 3 | Per-CPU queues and migration | Riskiest change, worth least at this scale; do it once EEVDF is trusted |
| 4 | Job object and hierarchical groups | Includes the capability-system work, not just scheduler state |
| 5 | Work contexts, latency only, ports first | Defers the channel question until port-carried context proves itself |
| 6 | Per-message channel context | The cost usually hidden inside the phase above |
| 7 | Topology, then utilisation export, then power and DVFS | A separate project; build on measurement |
| 8 | Sponsorship, and a deadline class once a consumer exists | Both need a real consumer and an ABI story |

Phase 3 is where [scheduling.md](scheduling.md) has to be re-read carefully. The
scheduler owns a thread's kernel stack until `completeSwitch` runs on the incoming
stack, a waker must not queue an outgoing thread before that handoff, and
`kWaitCommitted` is published as `kWaiting` by a compare-and-exchange racing a
signal's `kWaitAborted`. One global lock makes "which lock covers a thread in
transit" trivial; per-CPU queues make it a new invariant that has to be stated and
enforced. `enqueue` already panics on a double queue because the symptom otherwise is
a ready thread that never runs, arbitrarily far from the code that queued it twice.

Phase 8 also changes an observability contract. `Thread::charge` credits both the
thread and its process, and the stats service reports CPU time per process. Under
sponsorship a process's reported time no longer equals the time its own threads ran,
so [stats](../services/stats.md) needs to report own and sponsored time separately.

## Invariants

Whatever the implementation, these should hold.

- More threads do not mean more entitlement for an application.
- A work context follows causal work, not a particular thread.
- Cross-process charging happens only where it is authorised.
- Propagating a reservation never duplicates its budget.
- Energy policy may delay background work but must not silently change entitlement.
- Latency hints change placement and latency, not long-term CPU share.
- A less privileged client cannot manufacture a more privileged context by sending
  a message.

## Observability

Scheduling decisions are hard to debug from outside. [Tracing](../library/trace.md)
should cover wakes, blocks, placement, migrations, virtual deadlines, reservation
activation and budget use, frequency requests and idle transitions, plus work context
identity and parentage.

Context identity is worth more than scheduler debugging: it makes one request
traceable from input through the window service, the application, the compositor and
the GPU driver, which is a distributed trace across services that nothing provides
today.
