# Coroutine execution

[Executor](../user-include/base/executor.h) runs on one thread. Its ready queue,
operation lifetimes and RPC state are not synchronized for concurrent use.
`ready`, `spawn`, `run` and `drain` must be used on the owning thread; `post` and `stop` may be
called from any (see [other threads](#other-threads)). Separate executors in separate threads or
processes can run concurrently.

The executor drains ready continuations before waiting on its port. `ready` only
queues: it never resumes a coroutine inside the call, so its caller need not allow
for reentrancy. The queue is linked through the coroutines' own frames, by a
[`ReadyLink`](../user-include/base/readylink.h) that every promise type here
(`Task`, `Async` and the RPC server's `Handled`) derives from first, so it has no
bound and queueing allocates nothing. Reaching that link from a type-erased handle
relies on Clang's frame layout, which a mark checked by `ready` guards; a new
coroutine type an executor resumes must derive from it too. Readying a coroutine
that is already queued ends the program, since the second resumption would run it
past whatever it waits on next. A frame destroyed while queued leaves the queue,
and an executor destroyed with coroutines queued lets them go unresumed.

Readying a coroutine that has finished also ends the program, in `ready` rather
than at whatever crash its resumption would cause later. A `Task` or `Handled`
frame destroys itself as it finishes, and destroying a frame overwrites its
link's mark, which `ready` checks for. That works until the freed memory is
reused, since a new frame there looks like the old one. An `Async` kept after
finishing is caught by `done()`. Only wakes through `ready` are checked, so a
coroutine another thread wakes is handed back with a `Delivery` or `post` (see
[other threads](#other-threads)), not resumed from a packet's key by a `stray`
handler.
`useExecutorQueue` in the test suite readies a destroyed `Task` and a finished
`Async`, each in a child, and expects both children to end with `SIGABRT`.

## Other threads

`post` queues a function from any thread, under a lock, and wakes the executor's wait with a
`kUser` packet naming the executor, which `run` answers itself rather than handing to its `stray`
callback. Only one such packet is on its way at a time, so posting cannot fill the port; were the
port full anyway, its other packets wake the wait, and `run` runs posted work after every wait.
Posted functions run on the executor's thread, inside `run`, in the order each thread posted
them. Work posted after the last `run` ends is destroyed with the executor without running.

`stop` sets the loop's flag and wakes the wait the same way, so a thread blocked in `run` returns.
`run` sets the flag afresh as it starts, so a stop made before it is forgotten.

A [`Delivery`](../user-include/base/delivery.h) carries one value from another thread to a
coroutine: the coroutine awaits it, and the other thread calls a `Sender` with the value, which
posts the coroutine's resumption. The await gives nothing once every copy of the sender is gone
without delivering, so a worker that fails cannot leave the coroutine waiting forever. A
coroutine destroyed while it waits is not resumed. A sender reaches the executor itself, so
every copy must be gone before the executor is. The ACPI service's command and interrupt
threads, the Logger's keeper, the compositor's present thread and the wireless layer's threads
each hand a waiting coroutine back this way, with a `Delivery<bool>` whose value only marks that
it was delivered. With a window host's
[`perform`](ui/README.md#window-host), work done on another thread is drawn when it finishes.
`useExecutorThreads` in the test suite posts from two threads, stops a waiting run from another, and
delivers another thread's result.

### Workers

The executor starts no threads of its own, and there is no pool of them. A
[`Worker`](../user-include/base/worker.h) is one thread for work that would hold up everything else
on an executor's: reading and writing files, decoding, copying much memory.
`co_await worker.run(function)` runs the function there and gives what it returns, or throws what it
threw, and the executor goes on with other coroutines meanwhile.

- Functions run one at a time in the order they were given, so two writes of one file land in order.
  Work that should not wait for other work has a worker of its own.
- A function owns what it uses, by value or shared pointer, since it runs to its end even where the
  coroutine awaiting it is destroyed. What it captured is destroyed on the worker's thread before
  the await ends.
- A coroutine that has awaited one is in the position of any that has awaited: what it looked at
  before may have changed or gone.
- The thread starts with the first function, at the process's priority, and the destructor waits for
  every function given. Where no thread can be started the functions run on the executor's.

The priority is the process's because a lower one would let an ordinary program's work keep a
function from finishing while it holds a lock the executor's thread wants, such as the allocator's.

The compositor's workers are described in [Work beside
composition](../services/windows.md#work-beside-composition). The
[application catalog's](../apps/shell/launcher.md#application-catalog) watcher reads on one.

## Flows

Each coroutine keeps the [flow](trace.md#flows) that was the thread's when its frame was
made, in its `ReadyLink`, and the executor makes it the thread's again each time it takes the
coroutine from the ready queue. The RPC calls a coroutine makes therefore carry its own flow,
whichever coroutine ran before it. `run` and `drain` put back the flow the thread had when
they began once the queue is empty, so posted work and stray packets run under it. An
`Async` hands control straight to its awaiter as it finishes; the two share a flow, since an
`Async` is awaited where it is made.

## Waiting on objects

`Awaitable` binds an object to the executor's port for one wait, with a one-shot
`objectWaitAsync` binding (`kWaitOnce`), and cancels it when the await ends.
`Watch` binds once and keeps the binding until it is destroyed, so a loop that
waits on the same object again and again makes no binding calls per wait. The RPC
client's reader and the server's loop each hold one on their channel. Both watch
`kAwaitSignals` (`kSignalReady | kSignalPeerClosed`) unless given a mask, and
resume with the packet's status; `trigger()`, `observed()` and `count()` return
what it reported. See [object.h](../common-include/base/system/object.h) for the
signals and options, and [signals.md](../kernel/object/signals.md) for what each
object raises.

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

A `Watch` with no options is level-triggered: it reports while a watched signal
is set, and the kernel offers the binding again as it delivers a packet, before
the reader has read anything. A reader that drains the channel after one packet
therefore usually finds it empty after the next. Treat a wake as a reason to read
until empty, not as a message. A level `Watch` on a signal nothing clears, such as
`kSignalPeerClosed`, reports after every await, so a reader stops awaiting once it
sees one.

The RPC client's reader and server's loop use `kWaitEdge` instead. Each reads
until the channel is empty before awaiting, so the next message raises
`kSignalReady` again and is reported; nothing is reported for messages already
queued, so there is no second packet per message. `channelReceive` reports the end's
signals as the read left them, so the read that takes the last message is the last
read: with neither `kSignalReady` nor `kSignalPeerClosed` set, the reader awaits at
once. A closing peer has to be part of that test, since a close that lands while a
packet is on its way raises no packet of its own, and reading on is what finds it. A
server that stops reading
while its outbox is full (see [full channels](#full-channels)) leaves calls
queued, which a level binding would report after every packet.

## Full channels

An RPC client or server writes through an `Outbox` (see
[message.h](../user-include/base/rpc/message.h)). A message the channel refuses
for room is kept, with its handles, and later messages are kept behind it so they
arrive in the order sent. A writer coroutine waits for the channel's
`kSignalWritable` and writes what was kept. A kept message counts as written: the
call's `sent()` is true, its handles belong to the outbox, and the caller waits
for the reply as usual. A kept message the channel later refuses for another
reason closes its handles and fails the call it carried; one discarded because the
peer closed is reported by the reader finding the channel closed. If the writer
cannot wait for room, because the binding is refused (`kNoMemory` when the kernel
is short of memory or the process is at its
[kernel memory limit](../kernel/memory/memory.md#kernel-memory-charges)), every
message kept fails the same way, with that status, rather than waiting for a wake
that will never come. The next message kept starts a new writer, which tries
waiting again.

Calls and replies are kept without limit, since each already has a caller waiting
on it. A one-way message is kept only up to the channel's own limits (256 messages
or 1 MB), past which `notify` returns `kNotReady`, so a sender that never waits
cannot grow its memory without bound.

A server reads no more calls while it has replies kept. A caller that does not
read its replies therefore stops being served once its channel is full, and its
later calls wait in its own outbox and channel rather than in the service. The
server resumes reading when the caller catches up. A reply
[left for the wait](#replying-and-waiting) is not known to be refused until it is
written, so the server reads one more call before it stops.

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

## Blocking calls

An RPC client made without an executor is blocking: each call is one
`channelCall` (see [channel.h](../common-include/base/system/channel.h)) on the
calling thread, which waits there for its reply. The kernel hands each reply to
the thread whose call it answers, so any number of threads may call through one
blocking client at once, and the client keeps no state but its channel and a
transaction counter. `call()` returns an `Awaiter` that is already complete;
generated requests read it with `send().wait()`, and `co_await` on it never
suspends. `Async::wait()` in [async.h](../user-include/base/async.h) takes the
value of a coroutine that finished without suspending, which is how
`vfs::openPath` and `vfs::openParent` share one walk between an executor and
their blocking overloads.

A blocking client has no reader, so messages that answer no call are never
read, and nothing is kept for a full channel: a call refused for room waits on
its own thread for `kSignalWritable` and is made again, and a one-way message
is refused with `kNotReady`. A reply that fails validation fails the call with
`kUnexpected`, where a reader would drop it and leave its caller waiting.
`start()` and `stop()` do nothing, and `finished()` becomes true once a call
finds the far end gone.

Use one where a caller cannot run an executor or must not share one with other
threads, as the C library's descriptor table does. A service with many
concurrent clients still wants an executor, since a blocking call holds its
thread for the round trip.

## Replying and waiting

A server's reply is usually the last thing a handler does before the loop goes back to
waiting, and a call is usually awaited as soon as it is made, so
[`Outbox::reply`](../user-include/base/rpc/message.h) and `Outbox::call`, which
`Client::call` uses, leave the message for the thread's next wait
(`Executor::writeAtWait`). `channelWriteWait`
([channel.h](../common-include/base/system/channel.h)) then writes it and waits on the
port in one system call, and the thread the write wakes takes this processor when the
wait blocks ([handing a processor over](../kernel/scheduling.md#handing-a-processor-over)).
A request passed along a chain of services, as a block read goes from a filesystem through
the Volumes service to the disk driver, then runs each hop on the processor the last one
leaves, rather than interrupting an idle one for each.

The message is written earlier when anything else this thread does could overtake it:
before another coroutine is resumed; before any other RPC write or blocking call on this
thread, and before any outbox is abandoned; and when `run` or `drain` ends. So a handler
that replies and then keeps working delays its reply only until it suspends or returns.
Blocking some other way after replying, on a futex or a raw `portWait`, holds the reply
back until that returns; such code calls `Executor::flushWrites` first.

A reply left for the wait counts as written, as a [kept](#full-channels) one does:
`reply()` returns `kSuccess`, and reports only a message too large to send. If the
channel is full when it is written it is kept and written later; refused for another
reason, its handles are closed and it is reported to `onFailure`, except when the peer
has closed.

A call that carries handles is written at once, so a refused write leaves them with the
caller, as `Client::Awaiter::sent` promises. One left for the wait counts as sent: a refusal
there for anything but room fails the call through the outbox's `onFailure`, a closed peer
included. Work a coroutine does between making a call and awaiting it delays the call, as
work after a reply delays the reply, until the coroutine suspends.

The batch `channelWriteWait` returns is whatever the port holds, as `portWait` returns.
Delivering the woken message itself, seL4's reply-and-receive, would need the kernel to
pick which of the packets to read, which is the question
[work contexts](../kernel/scheduling-design.md#where-contexts-attach) leaves open.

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
calls `notify()`, which queues every coroutine waiting at that moment. A woken
coroutine that waits again waits for the next `notify()`.

## Background work

A coroutine that `co_await executor.idle()` goes on only once nothing else is ready and the
port holds nothing that would make anything ready: before resuming one, `run` looks at the port
without waiting, and anything there runs first. Idle coroutines resume one at a time, in the
order they asked, with the port looked at again before each, so work that arrives while one
runs waits only for that one to suspend. `drain` never resumes them. A file system's
`File.prefetch` waits for idle time before each piece it reads and supplies, so the page faults
it serves alongside go first ([services/files.md](../services/files.md#reading-ahead)).

## Packets from elsewhere

Work from another thread of the same process is best handed over with
[`post` or a `Delivery`](#other-threads). Underneath, `portSend` in
[port.h](../common-include/base/system/port.h) queues a `kUser` packet to any port
from any thread or process, and `run` takes a `stray` handler for packets that do not
belong to a binding. The port queue is bounded, so a full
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
count. Both appear in every headless test run, and are also `app` trace counters.
With `rpc` too, each call is a span named for its method. Tracing every process's
calls slows the suite past the default timeout:

```sh
tools/run.py test aarch64 --headless
grep "RPC benchmark" out/aarch64/test/run.log
tools/run.py test aarch64 --headless --trace=app,rpc --timeout 900
tools/trace-report.py out/aarch64/test/run.log
```

The client's count is exact. The service's comes from a call made before and after
the run, so it includes about one extra round trip spread over 200. With `rpc`
tracing on, each call's span adds two clock reads to the client's count.

Measured 2026-11-21 under HVF with QEMU 11.1.3 on an Apple M4 Mac mini, 4 processors
and 2 GB, a test build, three runs of `tools/run.py test aarch64 --headless --tests
"RPC benchmark"` with nothing else running. Times are the range of the three medians in
microseconds; calls are per round trip, client and service. TCG timings of this path vary
widely between boots, so under TCG compare the call counts, which repeat exactly.

| Client | 64-byte echo | 16 KB echo | Calls, 64 bytes | Calls, 16 KB |
|---|---|---|---|---|
| Edge-triggered reader, outbox | 8.2-9.1 | 18.4-19.2 | 1.99, 1.99 | 2.00-2.02, 1.99 |
| Blocking client (`channelCall`) | 8.8-9.4 | 18.2-18.9 | 0.99-1.00, 1.99-2.00 | 0.99, 1.99-2.00 |

A service's side of a round trip makes two calls: the wait, which writes the reply it
left and returns the next message's packet, and reading the message. An executor client's
makes two as well: the wait, which writes the call it left, and reading the reply. A [blocking client](#blocking-calls) makes
one, `channelCall`. A level binding would cost a second wait and an empty read on each
side; see [waiting on objects](#waiting-on-objects).

Allocation in this path makes no system calls in steady state, as the counts show.
On aarch64, allocating a call record, a flat copy of the message and a buffer to frame
it in for each call cost five calls per round trip, likely mimalloc's clock reads and
page releases, so the path avoids them. A call is built in an `rpc::Builder`, whose
1 KB first segment is part of the object; `send()` copies the header, segment table
and segments once into a buffer its thread reuses; and the client reuses its call records. A receive takes a buffer a
message destroyed earlier on the same thread left behind, so a message no larger
than one read before, up to 32 KB, is read in one call. What each call still
allocates is the request's builder and the reply's reader, and on the service the
handler's coroutine frame and the reply's builder. See
[message.h](../user-include/base/rpc/message.h).

### Proposed system call change

This is a proposal, not implemented.

- A gathering `channelWrite`, taking the header and each segment as separate
  ranges, would remove the one copy `send()` makes. That copy is one pass over the
  message among about five per direction (zeroing a new segment, building into it,
  this copy, and the kernel's copies in and out), and nothing for a small call, so
  it is not proposed until a measurement shows large messages matter.

## Possible parallel execution

This is a proposal, not an implemented API. Preserve serial executors unless
measurements show that a service needs parallel CPU work. The compositor's pixel
composition is one candidate; [tracing](trace.md) can help identify others.

A possible extension is a bounded worker pool for isolated or immutable jobs,
whose completion resumes the originating executor through
[`post` and `Delivery`](#other-threads). Shared service state and RPC clients would
remain on that executor.

Before adding this, measure uninterrupted continuation time and request latency.
Tests would need to cover concurrent posting, wakeups, queue saturation,
cancellation, shutdown and coroutine lifetime. A compositor implementation should
also compare its pixels against serial composition under resize and window removal.
