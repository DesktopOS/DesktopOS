# Scheduler design (proposal)

This is a design, not a description of the tree. What the scheduler does today, and the
wait handoff protocol every change here has to preserve, are in
[scheduling.md](scheduling.md).

The goal is low interactive latency and low idle power on desktop and laptop
machines, without giving foreground work disproportionate CPU bandwidth.

## Starting point

The properties the design below either keeps or replaces:

| Property | Today |
|---|---|
| Run queues | Global, one per priority level, one lock |
| Within a level | EEVDF: eligibility and earliest virtual deadline |
| Policy | Strict priority between levels, fair within one |
| Slice | 1 ms interactive, 3 ms normal, 9 ms background |
| Preemption timer | One per processor, armed by that processor |
| Tick | None; the timer is one-shot |
| Timer arming granularity | 1 µs on both |
| Timer queue | One for the machine, served by whichever processors are awake; slack by default, by latency tier ([time.md](time.md#timers)) |
| Topology | A local APIC or affinity number, and on a hybrid Intel processor each processor's kind and capacity, which choose the idle processor a thread wakes ([scheduling.md](scheduling.md#placement)) |
| Power management | Idle states from ACPI `_CST` ([idle.md](idle.md)) and, on x86-64, Intel's HWP or performance states from `_PSS` ([performance.md](performance.md)) |
| Priority from user space | `processSetPriority`, needing `SystemRights::kRaisePriority` above normal; `threadSetPriority` within the process's level and below ([scheduling.md](scheduling.md#priority)) |
| Latency class from user space | `threadSetLatency`, for the calling thread, which `threadGetLatency` reads back; interactive also runs at the fastest performance state, or under HWP at least the guaranteed one, and on a hybrid machine wakes a big processor |
| Yield | `threadYield` moves the caller's deadline a slice later and reschedules if a thread at its level or above is queued; lower levels never run because of it |
| Scheduling groups | None; processes are a flat set |

Two of these are advantages. User space sets priority only through two calls built
for this tree; Unix niceness is the C library's mapping onto their levels
([scheduling.md](scheduling.md#niceness)), not a weight the kernel has to preserve.
And the scheduler is already tickless, which is usually the hard part to retrofit.

## Separate concepts

Fixed priority conflates four questions. Keeping them apart is the organizing idea
of this design.

**Entitlement** is how much CPU an entity should receive over time relative to
others. It is a weight. Receiving keyboard focus should not change it.

**Latency preference** is how soon an entity should get a chance to run once it is
runnable. It is expressed as a requested slice length: a shorter request makes the EEVDF
class come back to that entity sooner without giving it more long-term bandwidth.
The three latency classes already do this within a level.

**Timing guarantee** is a reservation: this much runtime in each period. It belongs
to a small set of authorized workloads and requires admission control.

**Sponsorship** is whose entitlement the work is charged against. It is normally the
thread's own process, and for an authorized service handling a client request it may
temporarily be the client's.

## Work contexts

User space here is asynchronous. `portWait`, `futexWait`, `channelCall` and
`channelWriteWait` are the only system calls that block, and a service's executor blocks
only in `portWait` and `channelWriteWait`; everything else returns rather than waiting.
A logical request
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
authorization.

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
  `channelWriteWait` returns the same batch, so whatever is decided applies to it too.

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

Explicit adoption calls should wait until a worker pool exists. `Executor::post` only
hands work from another thread to the executor's own.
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

## Groups

[Fair scheduling](scheduling.md#fair-scheduling) divides a level equally among its
threads. Fairness should hold between applications, not between all threads, so that spawning
a hundred threads does not multiply an application's bandwidth. That needs a
scheduling group, and **no job or group object exists today** — processes are a flat
set with a priority. Creating one is a capability-system change: a kernel object
with handles, rights, and a place in the process tree. It is not scheduler
bookkeeping, and the same object is what per-job urgency caps and a user-facing
quality-of-service API would hang off.

Two levels, `root → group → threads`, is enough to start.

## Deadline scheduling

A reservation is runtime within a period, enforced with a budget — EDF plus a
constant bandwidth server. Admission control keeps admitted utilization below a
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
incremental energy, and a bonus for the previous CPU. [Placement](scheduling.md#placement)
is a first, narrower step: on a hybrid machine the thread's class chooses which idle
processor it wakes, but the queue is still global and nothing weighs energy. Energy-aware placement does not
mean always packing: it means paying to wake hardware when the latency benefit
justifies it. A background task stays on a busy CPU; an interactive task may be worth
waking a deeply idle one for.

Above that sits a preferred active CPU set, expanded aggressively and contracted
conservatively with a hysteresis period of tens to hundreds of milliseconds, so
bursty desktop work does not power cores up and down repeatedly.

All of this needs two things the kernel does not have.

**A topology model.** The processor control block has an APIC or affinity number
and, on a hybrid Intel processor, its kind and capacity, which the kernel reads from
CPUID and HWP itself ([placement](scheduling.md#placement)). It has no core, SMT
sibling, shared cache, cluster, frequency domain, package, or NUMA node.
Topology-ordered stealing and package idle states need those first. In a microkernel
the rest raises a boundary question this design does not settle: ACPI runs as a
**user-space service**, so either the kernel gains its own MADT, SRAT and CPPC
parsing, or the ACPI service pushes topology in at boot. That decision should be made
explicitly.

**A platform power layer.** A first one exists: the Acpi service gives the kernel each
processor's idle states ([idle.md](idle.md)) and, on x86-64, its performance states
([performance.md](performance.md)), and the kernel chooses among them per processor
from residency and busy time, or has an Intel processor choose its own frequency (HWP)
with a preference the Power service sets. There is no CPPC and no package-level
policy. Coming back from a halted processor costs about a millisecond of a
wakeup under QEMU against 8 µs of scheduling, so idle exit is the term worth measuring
first; see [wakeup latency](scheduling.md#wakeup-latency).

It should therefore be a separate project. The scheduler's part is to export
utilization — a decaying average plus a faster burst estimate, since a GUI thread
that sleeps 200 ms and then computes for 3 ms has low average utilization and should
not be assumed to need a few percent of a CPU immediately after waking. Power policy
consumes that. Note that any per-entity estimate updated on every scheduling event
adds work to `selectThread`, whose accounting is deliberately cheap today; it should
be measured against the existing cost. Placement keeps the decaying average alone,
only on a hybrid machine, and only for its own use; its cost per switch, a few
multiplications, has not been measured.

## Timers

Timer slack follows the latency model: tight for interactive work, loose for
background work, so that several maintenance wakeups become one
([time.md](time.md#slack)). With work contexts, the tier would come from the
context rather than from the arming thread.

A timer should not implicitly capture the work context active when it was created.
Timers routinely outlive the request that armed them, so capturing a request context
should be explicit.

## Sequencing

The dependency order below differs from the obvious one. Per-CPU queues, work
stealing, and hierarchical groups are engineered for hundreds of runnable threads.
This system's services and drivers are each mostly one thread with one executor,
with a few helper threads, so the runnable thread count is routinely in single
digits. Those changes would measure as close to nothing here while costing the
riskiest rework in the plan, which is why microsecond timers, wakeup preemption, idle
states and the fair class came first.

| Step | Work | Why here |
|---|---|---|
| 1 | Per-CPU queues and migration | Riskiest change, worth least at this scale; do it once EEVDF is trusted |
| 2 | Job object and hierarchical groups | Includes the capability-system work, not just scheduler state |
| 3 | Work contexts, latency only, ports first | Defers the channel question until port-carried context proves itself |
| 4 | Per-message channel context | The cost usually hidden inside the phase above |
| 5 | Topology, then utilization export, then power and DVFS | A separate project; build on measurement |
| 6 | Sponsorship, and a deadline class once a consumer exists | Both need a real consumer and an ABI story |

Step 1 is where [scheduling.md](scheduling.md) has to be re-read carefully. The
scheduler owns a thread's kernel stack until `completeSwitch` runs on the incoming
stack, a waker must not queue an outgoing thread before that handoff, and
`kWaitCommitted` is published as `kWaiting` by a compare-and-exchange racing a
signal's `kWaitAborted`. One global lock makes "which lock covers a thread in
transit" trivial; per-CPU queues make it a new invariant that has to be stated and
enforced. `enqueue` already panics on a double queue because the symptom otherwise is
a ready thread that never runs, arbitrarily far from the code that queued it twice.

Step 6 also changes an observability contract. `Thread::charge` credits both the
thread and its process, and the stats service reports CPU time per process. Under
sponsorship a process's reported time no longer equals the time its own threads ran,
so [stats](../services/stats.md) needs to report own and sponsored time separately.

## Invariants

Whatever the implementation, these should hold.

- More threads do not mean more entitlement for an application.
- A work context follows causal work, not a particular thread.
- Cross-process charging happens only where it is authorized.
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
the GPU driver, a distributed trace across services that tracing's
[flows](../library/trace.md#flows) provide only for work RPC messages carry.
