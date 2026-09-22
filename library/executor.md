# Coroutine execution

[Executor](../user-include/base/executor.h) runs on one thread. Its ready queue,
operation lifetimes and RPC state are not synchronized for concurrent use.
`ready`, `spawn`, `run`, `stop` and `drain` must be used on the owning thread. Separate
executors in separate threads or processes can run concurrently.

The executor drains ready continuations before waiting on its port. Queue overflow
resumes a continuation inline, so callers must allow reentrancy. `stop()` changes
the loop flag; it does not wake a thread blocked in `portWait`.

## Shutdown

Stopping an RPC client, transport or window completes its pending calls with
`kCanceled` by queueing their waiters, not by resuming them. `drain()` runs the
ready queue until it is empty, including anything those waiters queue while they
unwind, without waiting on the port. The order is stop, drain, then destroy:

```cpp
executor.run();
application.stop();
executor.drain();
application.close();
```

A coroutine still suspended on the port after `drain()` returns was not resumed by
any stop, and its frame outlives what it references.

Coroutines overlap asynchronous I/O but do not parallelize CPU work. A long
continuation delays other work on that executor.

## Mutual exclusion

One thread does not make a critical section safe when it spans an `await`: the
coroutine that suspends releases the executor, which then runs the next one.
`AsyncMutex` in the same header is what a section like that is held across. Its
`lock()` is awaited and yields a guard that releases at end of scope, so the
critical section is the guard's lifetime and not the statement.

Unlocking hands ownership to the longest-waiting coroutine rather than clearing
the flag, so a coroutine that asks between the queueing and the resumption cannot
take the lock the waiter was woken for. It is not recursive and not thread safe;
it belongs to one executor, like everything else here.

## Waking an executor from another thread

`portSend` in [port.h](../common-include/base/system/port.h) queues a `kUser`
packet to any port from any thread or process, and `run` takes a `stray` handler
for packets that are not a binding's. That is the wake path, and it needs no new
mechanism. The queue is bounded, so a full port answers `kNotReady`: send one
idempotent "work pending" packet behind a flag rather than one packet per item,
and let the handler drain whatever is there.

The ACPI service is the one service with threads today. ACPICA's event model is
not a coroutine one -- a handler runs on the interrupt thread and blocks -- so
event delivery is on threads of its own and the executor is left to RPC. See
[services/acpi/acpi.md](../services/acpi/acpi.md).

## Possible parallel execution

This is a proposal, not an implemented API. Preserve serial executors unless
measurements show that a service needs parallel CPU work. The compositor's pixel
composition is one candidate; [tracing](trace.md) can help identify others.

A possible extension is an `Executor::post` wrapping the above, plus a bounded
worker pool for isolated or immutable jobs. Completion would resume on the
originating executor. Shared service state and RPC clients would remain on that
executor.

Before adding this, measure uninterrupted continuation time and request latency.
Tests would need to cover concurrent posting, wakeups, queue saturation,
cancellation, shutdown and coroutine lifetime. A compositor implementation should
also compare its pixels against serial composition under resize and window removal.
