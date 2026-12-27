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
| Policy | Strict priority between levels, fair within one, with [a slice now and then for a starving thread](scheduling.md#starving-threads) and [lock owners raised to their waiters' level](scheduling.md#lock-owners) |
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

**Sponsorship** is whose entitlement the work is charged against. It is the
thread's own process. Nothing yet needs it to be a client's while a service handles that
client's request.

## Message levels

A message is served at its receiver's level, not its sender's. A process above normal
that calls a normal service, or whose page fault one serves, therefore waits behind
whatever else runs at normal. Usually that is short, since a service that is mostly idle
preempts on waking. It is not once the service has used more than its share of the
level: its callers then wait for the level's other threads to have theirs.

Measured 2026-12-27 on x86_64 under KVM with 4 processors, a production build, as the
time a normal program's `stat` of a desktopfs file took, called every millisecond for 2
or 3 s:

| Beside it | Median | p99 | Longest |
|---|---:|---:|---:|
| 12 spinning threads | 0.10 ms | 0.5-0.6 ms | 2-3 ms |
| 8 threads calling `stat` without a break | 0.33 ms | 0.6 ms | 0.7 ms |
| Both | 0.5 ms | 29-34 ms | 38-48 ms |

The second row is what the queue ahead of a call costs, which is about what a service
running above the spinners would give.

### The rule

The kernel records the sender's level with each message as it is queued, and the
faulting thread's with each page request. A service's thread runs at the highest of:

- its own level;
- the level of every message queued at a channel end bound to its port, and of every
  page request queued to it;
- the level of the message or request it took last, until it takes another or blocks.

So a service is raised as the message is sent, not when it gets to it, and serves what
is ahead of that message in the queue at the raised level too. It drops back at the next
message from a lower sender, so a stream of those cannot keep it raised.

No system call changes. A service is one thread with one executor on one port, so
whatever is queued to it has to pass through that thread, and the most urgent of it is
all the scheduler can act on. The level is a private field of the kernel's own message,
and what [`channelWrite`](../common-include/base/system/channel.h) and
[`PortPacket`](../common-include/base/system/port.h) carry stays as it is.

- **Chains.** A thread's level at the moment it writes is the one recorded, raised or
  not. A raised service's own calls carry the level on, and the reply that wakes it
  brings the level back, although it blocked in between and dropped it. This suits
  services whose requests are coroutines, where no thread stays blocked for one.
- **Edge bindings.** An executor's binding reports a channel once, however many messages
  follow, so the raise belongs to the write, which finds the port through the end's
  observers, and not to the packet.
- **Authority.** The kernel writes the level, and a program can only send at one it was
  given, so a client cannot raise a service above itself. A raised client can hold a
  normal service at its level for as long as it keeps calling, which is one more reason
  only trusted programs are [raised](scheduling.md#who-runs-above-normal). The kernel's
  own levels, 7 and 8, are recorded as 6.
- **Threads the kernel cannot see.** Work a service hands to a
  [`Worker`](../library/executor.md#workers) runs at the service's own level. An
  interrupt carries no level, so a driver finishing a raised request from one does it at
  its own.

### What it leaves out

- **Lowering.** A service answers a lowered client at its own level. A client that waits
  for each reply cannot run on a busy machine, so it limits itself: eight threads at
  niceness 19 calling DesktopFs without a break took about 1% from spinners at normal on
  three of four processors (same machine and date). Lowering the service would also
  leave whatever it holds to the [starvation rule](scheduling.md#starving-threads).
- **Latency classes.** An interactive caller does not make its service interactive. The
  class changes the processor's performance state, and changing it at the rate of input
  reports is enough to make the XPS 13's voltage regulator whine
  ([performance.md](performance.md#interactive-threads)).
- **Charging.** The service's time stays the service's. Charging it to the client needs
  [groups](#groups) to charge and a consumer that needs it.
- **Callers at one level.** A window and a compile both run at normal, so there is no
  difference to pass on. What they need is a fair share for each application rather than
  each thread, which is also what groups are for.

It should be built once a [trace](../library/trace.md) shows a raised process missing a
deadline behind a service it called or faulted into. The drivers the Compositor and
Audio call already run at or above them.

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

A reservation belongs to one thread, and does not cross to the services that thread calls. One
that did would have to be referenced rather than copied, so that execution in two
services consumed one budget, and serial, so that a request that fans out did not spend
it twice at once.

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
only on a hybrid machine, and only for its own use; it costs a few multiplications per
switch.

## Timers

Timer slack follows the latency model: tight for interactive work, loose for
background work, so that several maintenance wakeups become one
([time.md](time.md#slack)). The tier comes from the arming thread's class, and a timer
carries no level: timers routinely outlive the request that armed them.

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
| 3 | [Message levels](#message-levels) | Kernel only, and independent of the steps above; waits for a trace that shows the need |
| 4 | Topology, then utilization export, then power and DVFS | A separate project; build on measurement |
| 5 | Sponsorship, and a deadline class once a consumer exists | Both need a real consumer and an ABI story |

Step 1 is where [scheduling.md](scheduling.md) has to be re-read carefully. The
scheduler owns a thread's kernel stack until `completeSwitch` runs on the incoming
stack, a waker must not queue an outgoing thread before that handoff, and
`kWaitCommitted` is published as `kWaiting` by a compare-and-exchange racing a
signal's `kWaitAborted`. One global lock makes "which lock covers a thread in
transit" trivial; per-CPU queues make it a new invariant that has to be stated and
enforced. `enqueue` already panics on a double queue because the symptom otherwise is
a ready thread that never runs, arbitrarily far from the code that queued it twice.

Step 5 also changes an observability contract. `Thread::charge` credits both the
thread and its process, and the stats service reports CPU time per process. Under
sponsorship a process's reported time no longer equals the time its own threads ran,
so [stats](../services/stats.md) needs to report own and sponsored time separately.

## Invariants

Whatever the implementation, these should hold.

- More threads do not mean more entitlement for an application.
- Cross-process charging happens only where it is authorized.
- A reservation's budget is never duplicated.
- Energy policy may delay background work but must not silently change entitlement.
- Latency hints change placement and latency, not long-term CPU share.
- A client cannot have its message served at a level it does not run at.

## Observability

Scheduling decisions are hard to debug from outside. [Tracing](../library/trace.md)
should cover wakes, blocks, placement, migrations, virtual deadlines, raised levels and what
raised them, reservation activation and budget use, frequency requests and idle
transitions. Its [flows](../library/trace.md#flows) already follow one request through every
service that RPC messages take it to.
