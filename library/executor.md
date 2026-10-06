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

A single thread does not protect a critical section that spans an `await`: a
suspended coroutine releases the executor, which runs the next one. Use
`AsyncMutex` from the same header for such sections. `lock()` is awaited and
returns a guard that unlocks at end of scope, so the critical section lasts as
long as the guard.

Unlocking hands ownership directly to the longest-waiting coroutine, so a
coroutine that calls `lock()` between the waiter's queueing and its resumption
cannot take the lock first. The mutex is neither recursive nor thread-safe; it
belongs to one executor.

## Waiting for a change

[Waiters](../user-include/base/waiters.h) holds the coroutines on one executor
waiting for one kind of change: a link coming up, a ring retiring work, a count
reaching zero. A coroutine awaits it directly and rechecks its condition when
woken, `while (!condition) co_await waiters;`, and whatever makes the change
calls `notify()`, which queues every coroutine waiting at that moment. It takes
the list before queueing any, because a full ready queue resumes inline and the
resumed coroutine may wait again; that wait belongs to the next `notify()`.

## Waking an executor from another thread

`portSend` in [port.h](../common-include/base/system/port.h) queues a `kUser`
packet to any port from any thread or process, and `run` takes a `stray` handler
for packets that do not belong to a binding. The port queue is bounded, so a full
port returns `kNotReady`: send one idempotent "work pending" packet guarded by a
flag rather than one packet per item, and have the handler drain all pending work.

The ACPI service uses threads because ACPICA's event handlers run on the interrupt
thread and block. Event delivery runs on its own threads and the executor handles
only RPC. See [services/acpi/acpi.md](../services/acpi/acpi.md).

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
