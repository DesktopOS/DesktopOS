# Coroutine execution

[Executor](../user-include/base/executor.h) runs on one thread. Its ready queue,
operation lifetimes and RPC state are not synchronized for concurrent use.
`ready`, `spawn`, `run`, `stop` and `drain` must be used on the owning thread. Separate
executors in separate threads or processes can run concurrently.

The executor drains ready continuations before waiting on its port. Queue overflow
resumes a continuation inline, so callers must allow reentrancy. `stop()` changes
the loop flag; it does not wake a thread blocked in `portWait`.

## Waiting on objects

`Awaitable` binds an object to the executor's port for one wait, with
`objectWaitAsync`, and cancels the binding when the await ends. `Watch` binds once
and keeps the binding until it is destroyed, so a loop that waits on the same
object again and again makes no binding calls per wait. The RPC client's reader
and the server's loop each hold one on their channel. Both resume with the
packet's status and keep its count. See
[object.h](../common-include/base/system/object.h) for what each kind of source
reports.

A binding's key is an `Operation` allocated apart from the waiting coroutine's
frame, since a packet naming it can arrive after the frame is gone. A packet that
arrives while no coroutine waits on its operation is kept, and the next await of
that `Watch` returns at once. Releasing a binding frees its operation at once if
the binding has already sent its last packet, or if `objectWaitCancel` removes it
before it reports again. Otherwise a packet is still on its way, either because one
was already queued or because the handle was closed and the binding's last packet
is queued; the operation is marked abandoned, and the executor frees it when that
packet arrives instead of resuming anything.

Closing or transferring a watched handle ends its binding with a final `kCanceled`
packet. An `Awaitable` returns it; a `Watch` returns it from that await and every
later one, without suspending. RPC readers rely on this: destroying a client or
server closes its channel, which wakes its reader to find its owner gone.

A counting source such as a channel reports while its count is nonzero, and the
kernel offers the binding again as it delivers a packet, before the reader has
read anything. A reader that drains the channel after one packet therefore usually
finds it empty after the next. Treat a wake as a reason to read until empty, not as
a message.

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

## RPC cost

The headless test suite's RPC benchmark (`benchmarkRpc` in
[testsuite.cpp](../apps/testsuite/testsuite.cpp)) echoes a payload to the test
service, a separate process, through the generated client. It logs the median
round trip over nine batches of 50, and the system calls each side's thread makes
per round trip, which `threadSystemCalls()` in
[thread.h](../user-include/base/thread.h) reads from the kernel's per-thread
count. Both appear in every headless test run, and the small echo's figures are
also trace counters:

```sh
tools/run.py test aarch64 --headless
grep "RPC benchmark" build-aarch64/run.log
tools/run.py test aarch64 --headless --trace=rpc
tools/trace-report.py build-aarch64/run.log
```

The client's count is exact. The service's comes from a call made before and after
the run, so it includes about one extra round trip spread over 200.

Measured 2026-10-08 with QEMU 11.1.1 (TCG, no hardware acceleration) on an Apple
M1 Pro, 4 processors and 1 GiB, test builds. Times are medians in microseconds;
calls are per round trip, client and service. Under TCG, three aarch64 boots of
builds that differed only outside this path measured 546, 411 and 359 microseconds
for the small echo, so compare the call counts, which repeat exactly, and treat
times as rough.

| Build | Architecture | 64-byte echo | 16 KiB echo | Calls, 64 bytes | Calls, 16 KiB |
|---|---|---|---|---|---|
| Per-wait binding, flat-array copy | aarch64 | 546 | 956 | 12.02, 7.00 | 13.00, 8.00 |
| Per-wait binding, flat-array copy | x86_64 | 262 | 612 | 7.00, 7.00 | 8.00, 8.00 |
| `Watch` per reader | aarch64 | 358 | 525 | 11.01, 6.00 | 12.00, 7.00 |
| `Watch` per reader | x86_64 | 229 | 530 | 6.00, 5.98 | 7.00, 7.00 |

A service's six calls are: the wait that returns the request's packet; reading the
request; writing the reply; reading the empty channel; the wait that returns the
binding's second packet; and reading the empty channel again. The second packet is
the level described under [waiting on objects](#waiting-on-objects). A client makes
the same calls with the write first. The 16 KiB echo adds one read on each side,
since the receive buffer starts at 1 KiB and a message that does not fit is read
again. The aarch64 client's extra five calls are made inside `Client::call` but
outside the channel write. mimalloc, whose clock reads and page releases are system
calls, is the likely source; that is unconfirmed.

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
