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
