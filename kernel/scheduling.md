# Wait handoff

The scheduler owns a thread's kernel stack until
[`Thread::completeSwitch`](process/thread.cpp) runs on the incoming stack. A waker
must not queue an outgoing thread before that handoff.

[`Object::waitMultiple`](object/object.cpp) registers its wait blocks in
`kWaitProcessing`, then changes to `kWaitCommitted` at dispatch level and requests
a scheduler interrupt. The interrupt request is asynchronous. After lowering
priority, the thread waits for its state to change before removing its wait
blocks. Interrupts remain enabled during this short handoff wait.

A signal or termination request can change `kWaitProcessing` or `kWaitCommitted`
to `kWaitAborted`. Neither transition queues the thread: it is still running or
owned by the scheduler. If it is switching away, `completeSwitch` queues the
aborted thread. Otherwise it can finish its wait on the current stack.

A termination request that finds the thread running only interrupts its processor,
and one that finds it ready leaves it queued. Either ends a thread in ring three
at its next trap return, but not one partway through a system call. So
the waiting thread reads `Thread::terminate_` after publishing `kWaitProcessing`
and aborts its own wait if the flag is set; `requestTerminate` sets the flag
before reading the state. Both sides are sequentially consistent, so at least one
of them sees the other and the wait cannot block. Without this, a process exiting
while one of its threads entered a system call that waits never finished exiting.

For a committed wait, `completeSwitch` uses compare-and-exchange to publish
`kWaiting`. If an abort wins, the switch queues the thread. If publication wins,
the waker changes `kWaiting` to `kReady` and queues it. This prevents both missed
wakeups and publishing a stack that is still in use.

A waker must not spin waiting for `kWaitCommitted` to change. A deferred procedure
call runs at dispatch level, which holds the scheduler interrupt it would be waiting
for ([interrupt levels](interrupt-levels.md)).

The debug boot self-test in [wait_test.cpp](process/wait_test.cpp) injects a signal
after commit and delays the initial scheduler request until a timeout can wake
the thread. These checks cover the handoff independently of device timing.

## Counting objects

A counting object's waits take its count when they register, so a negative count
is the number of wait blocks still queued on it, and a signal hands its count to
those first. Only what is left over raises the count and reports to bindings.

Every queued block must therefore be accounted for in the same critical section
that changes the count. `Thread::processWaitBlocks` returns an unsignalled block's
count under the lock that removes the block: if the removal and the return were
separate, a signal between them would hand its count to a waiter no longer queued,
and the count the return then raised would never be reported. A zero-timeout wait,
which is how `channelRead` checks for a message, takes this path on every empty
read. A signalled block that the wait does not acquire returns its count through
the signal path, which reports it. The suite's `raceEmptyReads` races empty reads
against writes on a channel with one binding kept throughout.

# Priority

There are nine levels, 0 to 8, strict between one another: a ready thread at a
higher level always runs before any at a lower one. Threads at one level share it by [fair
scheduling](#fair-scheduling). A thread's level is its process's
priority plus its own offset, clamped to 0-8
([`Thread::getAbsolutePriority`](process/thread.cpp)), or the level it is raised to for
the moment if that is higher, as a [starving thread](#starving-threads) and a
[lock's owner](#lock-owners) are.

The kernel's own threads belong to the system process, at level 4. The reaper runs at
7, so the memory a dead process held is returned before whatever ended it runs again;
the reclaim sweep runs at 1, below the faults it is trying to help; and the
[watchdog](watchdog.md#processors-that-stop-scheduling) thread runs at 8, so only a
processor that cannot schedule keeps it from running. The idle threads are at 0 but
are never queued.

## Changing a priority

`Thread::setPriority` and `Process::setPriority` take effect at once. Under the
scheduler lock, `Thread::relevel` moves a thread that is competing at a level its
priority no longer gives:

- A queued thread leaves its old level's queue and count, and joins the new one.
- A running thread, or one between `selectThread` and `completeSwitch`, changes only
  the level it is counted against, which `completeSwitch` reads when it requeues it.
- A waiting or suspended thread is not competing, and joins its new level when it
  next becomes ready.

`schedule()` then runs, so a raised thread takes a processor from a lower one, and a
lowered running thread gives its processor to a queued thread that now outranks it.
`schedule()` ranks running threads by the level they are counted against, the queue
they will return to, rather than by their priority.

The thread joins its new level at that level's clock: its virtual runtime was
measured on the old level's, which runs at a different rate. The quantum in progress
when the change lands is charged to the new level when it ends, which slightly
misstates both clocks.

`Process::setPriority` stores the new value under the scheduler lock, then relevels
each thread of a snapshot of the process's threads. A thread joining a level
concurrently computes its level under the same lock, so it either reads the new value
or joined before the store and is in the snapshot. Relevelling a thread already at
the right level does nothing.

The debug boot self-test in [priority_test.cpp](process/priority_test.cpp) leaves a
thread starving below spinners on every processor and checks that each kind of change
lets it run: raising it while queued, lowering the running spinners below it, and
raising its process.

## From user space

[`processSetPriority`](../common-include/base/system/process.h) sets a process's
level and [`threadSetPriority`](../common-include/base/system/thread.h) a thread's
offset below it. Both move threads as above.

| `ProcessPriority` | Level |
|---|---:|
| `kIdle` | 0 |
| `kLow` | 2 |
| `kNormal` | 4 |
| `kAboveNormal` | 5 |
| `kHigh` | 6 |

The kernel's `kCritical` (8) is not exposed, so the reaper at 7 stays above all of
user space. A thread's `ThreadPriority` is `kNormal` (its process's level), `kLow`
(three below) or `kIdle` (eight below, so level 0 from any process). Nothing places
a thread above its process: the process's level is what authority granted, and a
thread moves only within it.

Who may change a level:

- `processSetPriority` needs `ProcessRights::kTerminate`, since lowering a process is
  less than ending it.
- Raising a process above `kNormal` also needs `SystemRights::kRaisePriority`. A
  process right cannot gate it: every launcher holds its child with every right, and
  any program can create a process.
- So does any raise a process makes to itself, as with `processSetLimit`, so a
  lowered process cannot undo it.
- `threadSetPriority` needs `ThreadRights::kSetPriority`, which `kCurrentThread`
  always has.

No program is given `kRaisePriority`; only the kernel's all-rights System handle,
which the Loader holds, carries it. The Loader uses it for the manifest key below.
`objectInfo` reports a process's level (`ProcessInfo::priority`).

A launch can start a program below normal: `Loader.launch`'s `priority` is `low` or
`idle`, which the Loader sets before the program's first thread runs, lowering a
manifest's level to it. `base::spawn`, which zsh starts its commands with, asks for its
own process's level when it is below normal (`childPriority` in
[spawn.h](../user-include/base/spawn.h)), so a lowered program's children start where
it is, as a Unix child inherits its parent's niceness. That is the launcher's choice
rather than something enforced: any program may start one at normal.

### Niceness

The C library's `getpriority`, `setpriority` and `nice` map Unix niceness onto the
levels, and `ps -o nice` reports a process's level the same way
([niceness.h](../user-include/base/niceness.h)):

| Niceness | Level | Reported as |
|---|---|---:|
| -20 to -16 | `kHigh` | -20 |
| -15 to -6 | `kAboveNormal` | -10 |
| -5 to 5 | `kNormal` | 0 |
| 6 to 14 | `kLow` | 10 |
| 15 to 19 | `kIdle` | 19 |

A value means the level whose own value is nearest, ties going toward normal, and a
level reports its own value, so `nice(1)` changes nothing and `nice(10)` returns 10.
Unlike Unix niceness, which weights a share of the processor, each level is strictly
above the ones below it, so a positive niceness runs when nothing at normal can, and
otherwise only for the slices that keep it from [starving](#starving-threads).

- They reach this process, and the children it started and has not collected. Each
  process is its own process group, so `PRIO_PGRP` names the same ones. Any other
  process ID, and `PRIO_USER`, is `ESRCH`.
- Raising this process at all, or a child above normal, needs `kRaisePriority`:
  `setpriority` fails with `EACCES` and `nice` with `EPERM`. A child lowered by its
  parent may be put back to normal.
- toybox's `nice` lowers itself and starts its command, which starts at the lowered
  level. `renice` is not built, since the process IDs it is given name processes it
  cannot reach.

## Who runs above normal

A service's manifest can carry `"priority"`, one of `idle`, `low`, `normal`,
`above-normal` or `high` ([Declared use](../library/loader.md#declared-use)). The
Loader sets it with its own System handle after creating the process and before its
first thread starts, so the service never runs at another level. Applications cannot
declare it. Everything without the key runs at normal.

| Level | Programs | Why |
|---|---|---|
| `high` (6) | Audio, and the audio and input drivers: HDA, IntelAudio, VirtioSound, i8042, the PS/2 keyboard and mouse, xHCI, USB HID, I2C HID, LPSS I2C, the AMD MP2, the AMD and Intel GPIO, the HID keyboard, pointer, touchpad and touchscreen, the virtio keyboard and pointer, Bluetooth | A missed audio period is audible and a late key or pointer event is felt, and both are short bursts of work |
| `above-normal` (5) | The Compositor and the display drivers: AmdGpu, IntelGpu, VirtioGpu, FirmwareFb | A frame should not wait behind a compile, but input that drives it should not wait behind a frame |
| `normal` (4) | Everything else, storage and network included | Throughput work that is fair-shared with programs |

The manifests are the authority; this table only says why. xHCI moves USB storage's
transfers as well as input's, so those are handled at high in xHCI while UsbStorage
itself runs at normal.

A busy raised level starves every level below it, as strict priority always does
([fair scheduling](#fair-scheduling) applies only within a
level). That is why only trusted programs whose work comes in short bursts are
raised, and why the levels are set by manifest rather than requested by programs.

## Starving threads

A thread below normal can hold something a thread above it waits for: a lock within its
process, or one in memory it shares with another, as the two ends of a
[pipe](../services/files.md#pipes) or a
[terminal](../services/terminal.md#pseudoterminals) share theirs. If the levels between
keep every processor busy, the holder never runs, and the wait lasts as long as they do.

So a user thread below the normal level that has been queued for 100 ms without running
is raised to the normal level for one slice of at most 3 ms, where it competes like any
other thread, and then goes back. The longest-queued thread goes first, and slices start
at least 20 ms apart whichever threads they go to, so any number of lowered threads take
at most 15% of one processor from the rest. A thread that blocks before its slice is
over goes back then. One preempted by a higher level keeps its place until it has had
the slice.

`schedule()` makes the look (`Thread::rescueStarving`), and each processor that leaves
such a thread queued asks its own timer for the next one (`Thread::armRescue`). A
processor going idle withdraws the request once no such thread is queued, so an idle
machine is not woken for it.

The kernel's own threads are left out: the reclaim sweep runs below normal so that it
cannot slow the faults it is there to help. Levels above normal are too, so a busy
raised level still starves normal ones.

The suite's `useStarvingThreads` runs eight lowered threads beneath spinners on every
processor and checks that each runs and what they take together.

## Lock owners

A thread that waits for a lock another holds is held up by whatever holds that one up.
So [`futexWait`](../common-include/base/system/futex.h) takes the ID of the thread
holding the lock, and while the caller waits, the owner runs at the caller's level if
its own is lower (`Thread::Donation`). If the owner is itself waiting this way, its new
level reaches the thread it waits for, and so on for up to 16 owners. A wait that ends,
however it ends, takes back what it gave, and an owner that is waited for by several
threads keeps the highest level left. Raising an owner changes no more than its level
and its slice, which is at most a normal one meanwhile: `threadList` still reports its
own priority, beside the level it runs at.

The C library names the owner for every mutex, its own locks and `pthread_mutex_t`,
whose word holds the owner's thread ID while anyone waits
([sysdeps.cpp](../library/base/mlibc/sysdeps.cpp)). Only a contended lock makes the
call. Unlocking wakes every waiter, so none is left naming an owner that has let go.

The owner has to be a thread of the caller's own process, so no program can raise
another's threads. These have no owner a wait can raise, and rely on the [rule
above](#starving-threads):

- locks in memory shared between processes, as pipes and terminals have;
- read-write locks, semaphores and condition variables;
- locks whose word does not say who holds them, as the Go runtime's and Mesa's do not.

The suite's `useLockOwners` reads a lowered owner's level while a normal thread waits
for it, after the wait times out, and at the end of a chain of two.

## Inversions left

A message is served at its receiver's level, not its sender's; [message
levels](scheduling-design.md#message-levels) are the proposal for passing the sender's
along. Raising whole paths together keeps the hot ones free of inversion: the drivers
the Compositor and Audio wait on run at or above them. The inversions left are bounded:

- A raised process waiting on a normal service, such as a file pager for its own code
  pages, Settings, or the Loader, is delayed by fair sharing with everything else at
  level 4, such as a compile, but not starved by it. While the service is itself busy
  that can be [tens of milliseconds](scheduling-design.md#message-levels).
- A lowered thread holding something with no owner to name can delay a thread above it
  by the 100 ms and more it takes to be given a [slice](#starving-threads), for each
  slice the work needs.

# Fair scheduling

Within a level, threads share the processor by EEVDF. Each thread tracks a virtual
runtime, a virtual deadline and a slice set by its latency class
([`Thread::Latency`](include/kernel/process.h), set from user space by
`threadSetLatency`): 1 ms interactive, 3 ms normal, 9 ms background. A thread that has
had no more than its share of its level is eligible; among eligible threads the level
runs the one whose slice ends soonest. A shorter slice puts the deadline nearer, so the
thread is chosen sooner and more often without receiving more time overall.
`threadYield` moves the caller's deadline a slice later and reschedules if a thread at
its level or above is queued.

Fairness is per level, not across the machine, because the reaper and the reclaim
sweep need strict priority (see [Priority](#priority)). Nearly every thread runs at
normal, so the common case is entirely within one level.

Each level keeps its own virtual clock, advanced by the service delivered divided by
the threads competing for it. Virtual runtime means nothing across levels: a thread
arriving from a busier level would bring a number measured on a faster clock and sit
ineligible, starved, until this level caught up. So a thread joining a level it has no
history at is placed at that level's clock.

A waking thread is placed at most one slice behind its level's clock. Some lag is what
makes a wakeup preempt: a running thread was eligible when chosen, so its deadline is
at most a slice past the clock, and a waker placed exactly at the clock could never be
preferred to it; every reply would wait for its sender's slice. More than one slice
would let sleeping build an arbitrarily large claim. Debt is kept either way.

Every thread on a level divides it equally: there are no weights, because nothing yet
expresses a different entitlement ([groups](scheduling-design.md#groups) would).
Selection walks the level's list rather than a tree, which is faster at the single
digits of runnable threads this system has.

Implementation points in [thread.cpp](process/thread.cpp) that are easy to get wrong:

- A running thread's virtual runtime is only brought up to date when it is switched
  off, so whether it has spent its slice must add the time since it was switched in.
  Without that nothing is ever preempted.
- A victim that has spent its slice is preempted whatever the deadlines say;
  preempting only for a nearer deadline starves long slices.
- Victims are ranked by service taken, not by latest deadline: a thread that has
  overrun still carries the early deadline its slice began with.
- `schedule()` passes over a processor it has interrupted that has not switched yet
  (`switchAsked`). Every slice has one timer, which the switch it leads to replaces. Where
  slices on two processors end together and both choose the same victim, one switch
  answers both timers, and each one lost lets some thread run further past its slice.
- `reschedule()` queues a deferred call per processor. A deferred call can be queued
  to one processor at a time, so a single shared one drops most slice expiries.
- The fair state sits at the end of `Thread`: fields added earlier move
  `returnCode_` past the ±255 byte reach of an aarch64 load the assembly offsets use.

The debug boot self-test [fair_test.cpp](process/fair_test.cpp) runs at boot, so the
level holds only its own threads. It shares one level among two threads for each
processor for 200 ms, and wakes a thread with a 1 ms slice behind threads holding 9 ms
ones. It measures per-thread service across a window rather than totals, since threads
start staggered; equal spinners on every processor would pass whether or not slices were
enforced.

# Handing a processor over

A thread that wakes another and blocks straight after, as a call does, would otherwise
interrupt an idle processor for the woken thread, then leave its own processor to go
idle a moment later. [`Thread::Handoff`](include/kernel/process.h) tells the scheduler
that the running thread is about to block. While one is in force, `schedule()` plans
for the queue less the thread this processor will take when the switch comes: the
best one queued, as selection will choose it. No other processor is interrupted on
its account, idle or preempted.

- The processor is free for whoever is best when the switch happens, so a thread woken
  by anything during the window counts the same, including one woken from an interrupt
  on this processor, and the declaration can only ever discount one thread.
- A wait that commits ends the declaration, since the scheduler interrupt it requests
  takes the queue's best. One that does not block, because what it waits for has
  already happened or it has a zero timeout, leaves the declaration in force, and the
  `Handoff`'s destructor runs `schedule()` for whatever it left queued.
- A thread preempted between the wake and the wait gives its processor up early, which
  takes the queued thread just the same.

`channelCall` and `channelWriteWait` hold one from before their write until their wait.
A plain `channelWrite` does not: nothing says what its thread does next. An executor
leaves its replies and its calls without handles for its next wait, so they go out through
`channelWriteWait` ([replying and waiting](../library/executor.md#replying-and-waiting)).
The [RPC benchmark](../library/executor.md#rpc-cost) measures the result.

# Placement

On a machine with two kinds of processor, such as Intel's hybrid processors with
performance and efficient cores, `schedule()` chooses which idle processor a queued
thread wakes by the thread's class. Elsewhere it wakes its own processor if that one is
idle, then the lowest-numbered idle ones, one per queued thread. The code is in
[placement.cpp](process/placement.cpp), and in `schedule()` and `selectThread()` in
[thread.cpp](process/thread.cpp).

## Kinds and capacities

Each x86-64 processor reads its own kind as it starts
([performance.cpp](arch/x86_64/performance.cpp)): CPUID leaf 7 sets EDX bit 15 on a
hybrid processor, and leaf `0x1A` gives the core type, Intel Core for a big processor
and Intel Atom for a little one. Its capacity is its highest performance from
`IA32_HWP_CAPABILITIES`, since Intel scales the levels to compare across the kinds,
read once the processor has turned HWP on: Intel allows reading that register only
then, so with `hwp=0` no processor has a capacity and placement stays off. On the XPS
13 DX13260 the performance cores read 50 and 52, the second being the favored core,
and the efficient cores 34.

On aarch64 they come from the devicetree
([performance.cpp](arch/aarch64/performance.cpp)). `capacity-dmips-mhz` says how much work
each processor does per cycle against the others. Where it differs, those with the most are
big and the rest little. A processor's capacity is that times its
[highest frequency](performance.md#clusters), scaled to 1024 for the largest: on an M1 Pro,
1024 for the fast processors and 456 for the efficient ones.

Once every processor has started, the machine is taken as hybrid if both kinds are
present and every processor's kind and capacity are known. The kernel then logs
`Placement: threads are placed by class across processors P50 P52 E34 E34 E34 E34.`
Where a processor gave its kind but the machine is not taken as hybrid, the kernel
logs the first processor whose kind or capacity is unknown instead. `hybrid=0` on the
boot command line leaves placement off, for measuring against.
`sysctl` reports each processor's
`cpu.N.kind` and `cpu.N.capacity` ([services/stats.md](../services/stats.md)).

Capacity alone could not tell the kinds apart: an Intel processor of one kind can have
favored cores a level or two above the rest.

## Classes

| Placement | Threads | Wakes |
|---|---|---|
| big | Interactive latency class, and normal threads that are [busy](#busy-threads) unless the processors favor efficiency | An idle big processor, largest capacity first, or an idle little one if no big one is idle |
| normal | Normal latency class, at the normal level or above | An idle little processor, or an idle big one if no little one is idle |
| little | Background latency class, and every thread below the normal level | Only an idle little processor |

Within a kind, the processor running `schedule()` comes first when it is idle, since it
is awake already. A little thread finds no processor while only big ones are idle, so
it waits: for a little processor to finish what it runs, or for its turn on a running
processor by the [preemption](#fair-scheduling) any queued thread gets. That can be a
big one, as can a big processor that is already awake and selects it while no little
processor is idle, but a little thread never wakes one, and a big processor running one
gives it up once a little processor is idle ([below](#busy-threads)).

Raised levels, such as the input drivers and the Compositor, are placed by latency class
like everything else. Their work comes in short bursts, and the Compositor and every
window's thread ask for the interactive class themselves (`threadSetLatency`) while they
draw a frame ([performance.md](performance.md#interactive-threads)).

## Waking

`schedule()` goes through the queued threads from the highest level down and gives each
the idle processor its placement prefers, recording on that processor what it was woken
for (`ProcessorPlacement::wokenFor`).

Selection (`pickPlaced`) then looks, at the highest level with a thread queued, only at
the threads that suit the selecting processor: those that prefer its kind, and those
that prefer the other kind while no processor of that kind is idle. Among them it takes
the eligible thread placed as the processor was woken for with the earliest deadline,
or else what EEVDF would choose. If none suits, it takes nothing, and keeps running what
it ran or goes idle, leaving the level's threads to the idle processors woken for them.

- Without that, a thread that wakes another and then blocks, as one starting a worker
  does, gives its own processor the woken thread before the processor woken for it gets
  there.
- Without the preference for what the processor was woken for, processors woken
  together race for the queue: an efficient core woken for a normal thread could take
  the interactive thread queued beside it, whose short slice gives it the earlier
  deadline.
- Selection never looks below the highest level with a thread queued, so strict
  priority holds.

A thread [handing off](#handing-a-processor-over) gives its processor the best thread
queued, as `schedule()` planned when it woke no other processor for it: the woken thread
runs where its caller ran, whatever its placement.

## Busy threads

A normal thread that keeps a little processor busy moves to a big one. Its utilization
is a decaying average of the time it spends running, with a half life of 32 ms, each
microsecond weighted by the capacity of the processor it ran on over the largest. So a
thread running without a break on one of the XPS 13's efficient cores tends to 34/52 of
the most it could have. It becomes busy once its utilization passes four fifths of the
largest little processor's weight, and stays busy until it falls below three fifths, so
a thread near the line does not move at every wake.

While the processors' preference is `kEfficiency` (`system.power.performance` set to
`efficiency`; see [services/power.md](../services/power.md#the-processors-preference)),
busy threads stay on the little processors. On the XPS 13 such a thread does about half
as much work on an efficient core, for about two thirds of the energy per byte
([below](#placement-on-the-xps-13)), and the setting asks for battery life over speed.
Interactive threads still wake big processors, and a normal thread still takes an idle
big processor while no little one is idle.

- Utilization is brought up to date when a thread is switched off a processor, and
  decayed to the moment when a queued thread is placed. It is kept whatever the
  preference, so a change of preference takes effect at the next placement.
- A little processor running a normal thread looks at it every 10 ms
  (`kPlacementLook`), except while the preference is `kEfficiency`. Its timer interrupt
  asks for the scheduler, since it cannot take the scheduler's lock, and the selection
  works out the thread's utilization through the quantum it is in. If the thread is
  busy and a big processor is idle, the processor gives the thread up: it takes another
  queued thread or goes idle, and `completeSwitch` queues the thread again and places
  it, on the idle big processor.
- From nothing, a thread running without a break on a little processor becomes busy
  after about 75 ms, and moves within the next look.
- A big processor looks the same way at a thread that never moves to one, which it took
  while no little processor was idle: a little thread, or any normal one while the
  preference is `kEfficiency`. Once a little processor is idle, it gives the thread up
  to be placed there. A normal thread on a big processor otherwise stays, since it would
  become busy there and move straight back.
- A busy thread on a big processor does not move back while it runs, unless the
  preference turns to `kEfficiency`. It is placed normally at a later wake once its
  utilization has fallen below the lower line.

On a machine with one kind none of this is kept: utilization is not updated and no
processor looks.

## Testing placement

Every virtual machine here has one kind. The debug boot self-test
[placement_test.cpp](process/placement_test.cpp) checks the decay, the threshold, the
topology and each choice with the XPS 13's processors. It then has the scheduler place
threads on the machine's own processors by a made-up topology, the lower-numbered half
big and the rest little, and checks that a background spinner ran on the little half,
that a normal spinner ran on the big half once it had run for 150 ms but stayed on the
little half while the preference was `kEfficiency`, and that an interactive thread woke
on the big half, each at least nine times in ten. The `kEfficiency` spinner can start
on a big processor if no little one is idle as it starts, as it has on x86_64, and then
passes only if the big processor's look moves it; nothing makes it start there.

## Placement on the XPS 13

Measured 2026-12-01 on the XPS 13 DX13260, on battery with the processors favoring
battery life with balance and the display at half brightness: `battery --package
--sample 60` at an idle desktop, and `battery --package --sample 20` with each job
running, on one boot with placement and one with `hybrid=0`.

| Load | Placement | `hybrid=0` |
|---|---|---|
| Idle | 0.58 W | 0.57 W |
| `nice -n 19 yes \| nice -n 19 wc -c` | 5.40 W; CPUs 0-1 idle | 6.11 W; CPU 3 busy, CPU 0 about 14% |
| `yes \| wc -c` | 15.88 W; CPU 1 busy | 6.18 W on CPU 3, 16.13 W on a P-core |

Package power, the mean over the sample. The background job saves 0.7 W by keeping off
the P-cores. Without placement the busy thread of the normal job landed on an E-core on
one run and a P-core on the next. With placement it moved to CPU 1, the favored core,
where the package drew about 17.4 W for 7 s and then 14.96 W, held at the firmware's
15 W PL1 ([drivers/xps13-proposal.md](../drivers/xps13-proposal.md#processor-power)):
one P-core at its highest performance needs more than the package's sustained limit.

What the P-core buys, from `timeout 20 yes | wc -c` and the same job with
`nice -n 19` on each command, run one after the other on the placement boot with
`battery --package --sample 20`, a minute apart:

| `yes \| wc -c` on | Bytes in 20 s | Package | Bytes per joule |
|---|---|---|---|
| A P-core (normal) | 2,631,073,792 | 14.92 W | 8.8 MB |
| An E-core (background) | 1,405,259,776 | 5.22 W | 13.5 MB |

The P-core did 1.87 times the work for 2.86 times the power, so each byte cost 1.53
times the energy it did on an E-core. The P-core's run started at the PL1, so it ran
below its highest performance for most of it. The job is mostly pipe writes and reads,
not a measure of computation in general.

## Placement's limits

- Kind and capacity decide, not energy. Nothing estimates what running a thread on
  either kind costs; above, a busy normal thread's work cost 1.53 times the energy on a
  P-core that it did on an E-core. Only `kEfficiency` keeps such a thread off the big
  processors, and no preference caps what a big processor draws once it has one.
- Utilization is weighted by capacity, not by the frequency a processor ran at, so a
  thread on a processor HWP has slowed counts as busy as one at full speed.
- Device interrupts go where their drivers asked, as before, so one can still wake a
  big processor.
- Cache topology (CPUID leaves 4 and `0x1F`) is not read. Processors with two kinds of
  efficient core, such as Meteor Lake's, which tell them apart only by their caches,
  have both taken as little.
- Thread Director's hardware classification is not used; see
  [drivers/xps13-proposal.md](../drivers/xps13-proposal.md#processor-power).

# Timers and preemption

Both architectures arm their timers in microseconds:
[`setApicTimer`](arch/x86_64/apic.cpp) scales by the APIC timer's rate, and aarch64
[scales to counter ticks](arch/aarch64/time.cpp), both rounding up
([time.md](time.md#the-counters-rate)). The scheduler has no periodic tick; each timer is one-shot.

Two deadlines are kept apart, both per processor:

| | Owner | Armed by |
|---|---|---|
| `ProcessorControlBlock::timerQueueDue` | this processor's promise to look at the machine's timer queue ([time.md](time.md#the-timer-queue)) | the processor making the promise, directly |
| `requestPreemption` | this processor's next scheduling decision (`ProcessorControlBlock::schedulerDeadline`) | the calling processor, directly |

A processor's comparator is armed for the earlier of the two
(`nextLocalDeadline`). Nothing reaches another processor's timer registers, which
is why `schedule()` asks for its own re-examination on the processor it is running
on rather than on the one it intends to preempt, and why the timer queue is served by
promises. Arming runs at timer
level so the handler cannot land between lowering a deadline and arming for it, and
`requestPreemption` only moves a deadline sooner: a later one is already covered.
`withdrawPreemption` takes back a deadline that is still the one armed, so a processor
going idle can sleep past it.

Work that must look in on a busy processor shares its scheduler deadline: the x86-64
frequency governor ([performance.md](performance.md)), the energy counters
([energy.md](energy.md)), the lockup watchdog's checks
([watchdog.md](watchdog.md#processors-that-stop-scheduling)) and the
[sampling profiler](../library/trace.md#sampling). Each
requests a deadline when the processor leaves its idle thread, withdraws it when the
processor returns there, and from the timer interrupt says when it next wants one.

A thread that outranks everything running takes a processor at once, with no minimum
quantum for the preempted thread. The debug boot self-test
[wakeup_test.cpp](process/wakeup_test.cpp) checks this at the critical level, which
user space cannot reach: one spinner below everything, one fewer than the processor
count above it, and the sleeping thread at the top. The arrangement matters, because
the delay it guards against needs the lowest-priority running thread to be one that
has only just been given its processor.

## Wakeup latency

Measured 2026-09-20 on a ten-core Apple silicon host: four guest processors, 1 GB, a
2 ms timer deadline taken sixteen times with the best round reported, three runs of
each configuration. Under HVF the guest's instructions and generic timer run on the
hardware, so it measures this code; under TCG it mostly measures QEMU.

    tools/run.py test aarch64 --headless
    # and that build's QEMU line with -M virt,gic-version=3,msi=gicv2m,accel=hvf and
    # -cpu host, which the qemu_hardware_acceleration option sets. The option changes
    # only the QEMU command, so the same build serves both.

Microseconds past the deadline, cumulative, as a temporary probe latched them at the
timer interrupt, when the timer is signalled, when the thread is selected, and on its
return:

| | interrupt | signal | selected | running |
|---|---:|---:|---:|---:|
| HVF, a thread on every processor | 0 | 4-5 | 7-8 | **7-8** |
| HVF, machine idle | 878-1004 | 884-1009 | 888-1013 | **890-1014** |
| TCG, both architectures, every processor busy | 65-541 | 115-554 | 130-572 | **197-594** |

With `sched` traced, every switch to a woken thread records how long after its wake it was
selected, and which thread or interrupt woke it, so the delay from signal to selected above can
be read from any traced run without a probe; see
[critical paths](../library/trace.md#critical-paths). On 2026-11-06, an aarch64 test build
under HVF on an Apple M4 Mac mini, with a large build loading the host, running
`tools/run.py test aarch64 --headless --trace=rpc,sched --tests "useNamespace,useFileOperations,kernel tracing"`,
19,359 wakes were selected a median 6 µs after the wake, 23 µs at the 99th percentile and
2.5 ms at most.

So the scheduler's share of a wakeup is about 8 µs: 4 µs to leave the timer interrupt
and reach the deferred call that signals the timer, 3 µs through the wake, run queue
and inter-processor interrupt, and under 1 µs for the switch. The TCG spread varies
eightfold between runs of the same build, all of it in the interrupt term, so TCG
latency figures say little about this code.

Idle exit, not scheduling, dominates: a halted processor took about a millisecond to
come back. A longer deadline on an idle machine comes back later still: on 2026-11-11,
under HVF on the same Mac mini, 20 ms deadlines with no slack were answered 0-10 ms
late, spread evenly, with the comparator's interrupt itself arriving that late. The
same probe, a temporary loop in `useTimers` run with `--tests useTimers`, gave the
same spread whichever processors served the timer queue, so it is the host's: QEMU
sleeps a vCPU waiting in `WFI` until its timer is due, and the sleep evidently runs
long. That is mostly QEMU's own wake path and does not predict real hardware,
where a C-state exit is tens to hundreds of microseconds, but it is why the proposed
[placement](scheduling-design.md#placement-and-power) weighs waking a sleeping
processor.
