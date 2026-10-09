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
