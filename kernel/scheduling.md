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

A waker must not spin waiting for `kWaitCommitted` to change. On x86, a deferred
signal and the scheduler use the same APIC priority class, so the signal would
block the interrupt it was waiting for.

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
higher level always runs before any at a lower one, however long that starves the
lower one. Threads at one level share it by [fair
scheduling](scheduling-design.md#fair-scheduling). A thread's level is its process's
priority plus its own offset, clamped to 0-8
([`Thread::getAbsolutePriority`](process/thread.cpp)).

The kernel's own threads belong to the system process, at level 4. The reaper runs at
7, so the memory a dead process held is returned before whatever ended it runs again;
the reclaim sweep runs at 1, below the faults it is trying to help. The idle threads
are at 0 but are never queued.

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
which the Loader holds, carries it. The Loader uses it for the manifest key below. `nice` and `setpriority` fail with `ENOSYS`,
and `getpriority` always reports 0
([sysdeps.cpp](../library/base/mlibc/sysdeps.cpp)): mapping Unix nice values onto
these levels is not done.

## Who runs above normal

A service's manifest can carry `"priority"`, one of `idle`, `low`, `normal`,
`above-normal` or `high` ([Declared use](../library/loader.md#declared-use)). The
Loader sets it with its own System handle after creating the process and before its
first thread starts, so the service never runs at another level. Applications cannot
declare it. Everything without the key runs at normal.

| Level | Programs | Why |
|---|---|---|
| `high` (6) | Audio, and the audio and input drivers: HDA, VirtioSound, i8042, the PS/2 keyboard and mouse, xHCI, the USB keyboard and pointer, I2C HID, the AMD MP2 and GPIO, the HID touchpad, the virtio keyboard and pointer | A missed audio period is audible and a late key or pointer event is felt, and both are short bursts of work |
| `above-normal` (5) | The Compositor and the display drivers: AmdGpu, VirtioGpu, FirmwareFb | A frame should not wait behind a compile, but input that drives it should not wait behind a frame |
| `normal` (4) | Everything else, storage and network included | Throughput work that is fair-shared with programs |

The manifests are the authority; this table only says why. xHCI moves USB storage's
transfers as well as input's, so those are handled at high in xHCI while UsbStorage
itself runs at normal.

A busy raised level starves every level below it, as strict priority always does
([fair scheduling](scheduling-design.md#fair-scheduling) applies only within a
level). That is why only trusted programs whose work comes in short bursts are
raised, and why the levels are set by manifest rather than requested by programs.

### Inversions left

Nothing passes a priority along with a request yet: a message is served at the
receiver's level, not the sender's. [Work contexts](scheduling-design.md#work-contexts)
are the proposal for that. Raising whole paths together keeps the hot ones free of
inversion: the drivers the Compositor and Audio wait on run at or above them. The
inversions left are bounded:

- A raised process waiting on a normal service, such as a file pager for its own code
  pages, Settings, or the Loader, is delayed by fair sharing with everything else at
  level 4, such as a compile, but not starved by it.
- A thread lowered within its own process can hold a lock its process's other threads
  need, and be starved by work between the two levels. A futex owner boost would fix
  that; there is none.
