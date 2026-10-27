# Object signals

Every kernel object's readiness is a 32-bit word of signal bits. Programs watch
it through a port with `objectWaitAsync`, naming the bits they care about and how
the binding reports; `objectSignals` reads it directly. The bits, options and
packet layout are the system call contract in
[object.h](../../common-include/base/system/object.h) and
[port.h](../../common-include/base/system/port.h). This page covers which objects
raise what, and how the kernel keeps signals, kernel thread waits and bindings in
agreement. The implementation is [object.h](../include/kernel/object.h),
[object.cpp](object.cpp) and [observer.cpp](observer.cpp).

## What each object raises

| Object | Signals | Packet count | Kernel thread wait |
|---|---|---|---|
| Channel end | `kSignalReady` while messages are queued at it; `kSignalWritable` while the far queue has room; `kSignalPeerClosed` once the far end is destroyed; the user bits (`kSignalUser`), which its holders set with `channelSignal` | messages queued | none; see [calls](#calls) |
| Port | `kSignalReady` while packets are unclaimed | unclaimed packets | counting |
| Interrupt | `kSignalReady` while arrivals are unacknowledged | arrivals | counting |
| Process | `kSignalReady` once ended | 0 | signaled |
| Thread | `kSignalReady` once ended; `kSignalSuspended` while it is stopped for a suspension or an exception (see [exceptions](../exceptions.md)) | 0 | signaled |
| Exception | `kSignalReady` once decided | 0 | signaled; the faulting thread waits on it |
| Timer | `kSignalReady` once its deadline passes, until `timerSet` arms it again | 0 | signaled |
| Event end | the user bits (`kSignalUser`); `kSignalPeerClosed` | 0 | none |
| Attention | `kSignalInterrupt`, `kSignalTerminate`, `kSignalHangUp`, `kSignalWindowChange`, `kSignalAlarm`, `kSignalChild`: the caught events not yet taken (see [attention](../attention.md)) | 0 | none |
| Pressure | one of `kSignalPressureNormal`, `Warning`, `Critical`: the current level | 0 | none |
| Pager-backed pageset | `kSignalUnused` while nothing but its pager holds it; see [holds](#pageset-holds) | 0 | none |
| Semaphore, pager request, seeded event | `kSignalReady` | — | counting or signaled; no handle names them |
| Address space, VMAR, other pagesets, pager, system, suspension | none, so `objectWaitAsync` refuses them | — | none |

The set an object can raise is fixed at construction (`Object::supportedSignals`).
`objectWaitAsync` refuses a mask with none of them, and ignores other bits, so one
mask such as the executor's `kAwaitSignals` serves every type.

## Kernel thread waits

`Object::wait` and `waitMultiple` are for kernel threads only; programs wait
through ports. Each object has a fixed `Wait` discipline:

- **Counting** (ports, interrupts, semaphores): a count of arrivals, each taken by
  one waiter, oldest first. A waiter takes its count when it registers, so a
  negative count is the number of blocked waiters. `kSignalReady` is derived:
  set exactly when the count left after waiters take their share is positive
  (`syncReadyLocked`). A watcher therefore never hears of an arrival a blocked
  thread already took, which is what lets `Port::claimPackets` and port bindings
  share a port.
- **Signaled** (processes, threads, timers): `kSignalReady` is the flag. Every
  waiter wakes and later waits do not block, until `unsignal` clears it.
- **None** (channels, events, pressure): no thread waits. Their signals change
  only through `changeSignals`, which refuses the `kSignalReady` of the other two
  disciplines so a count or flag and its signal cannot disagree. A thread in
  `channelCall` waits for its reply, not for the channel's signals; see
  [calls](#calls).

## Bindings

A binding is an `Observer` on its object's list, holding the one packet it can
have queued. `claim()` is the flag that makes a second report while a packet is
queued a no-op, so a binding never has more than one packet in flight however
often its object changes.

`objectWaitAsync` records a binding on its handle before registering it with
its object, so a call that fails because another thread closed the handle has
reported nothing, and the caller can release what it kept for the key. A close
that comes between the two cancels the binding as usual; `Object::observe` then
finds it released (`Observer::canceled`, set under the object's lock) and
registers nothing.

Every change to an object's signals ends in `notifyLocked(before)`, under the
object's lock, which offers each binding what it is owed:

- **Level** (no options): the binding's bits that are set. When its packet is
  delivered, `Observer::rearm` offers it again if any still is. This is what
  makes a reader that drains only part of a queue hear about the rest, and why a
  level binding on a bit nothing clears repeats until canceled.
- **Edge** (`kWaitEdge`): the binding's bits that rose, `signals & ~before`.
  Nothing at binding time and nothing on rearm. A rise while the packet is still
  queued adds nothing, since the reader has not looked yet; a rise after it is
  taken reports again. No state is shared between watchers, so one reader's
  reading cannot hide a change from another.
- **One-shot** (`kWaitOnce`, with either): the binding leaves the object's list
  with its first packet and is never offered again. It stays on its handle until
  canceled or the handle closes, which then sends the usual `kCanceled` packet
  unless `objectWaitCancel` removed it.

A packet records the bits that fired it, every bit the object had, and the count
(`Object::recordLocked`), all taken under the object's lock when the binding is
claimed. They can be stale by the time the packet is read.

Delivery never happens under an object's lock. Changes collect fired bindings in
a `Notifications` list and flush it after releasing the lock, because delivering
signals a port, and ports can be watched by bindings of their own.

## Channels

A channel's signals change under its core lock, with the queues they describe,
and either end's object lock nests inside it: `send` raises the far end's
`kSignalReady`, `receive` clears its own when the queue empties, `returnMessage`
raises it again, and `~Channel` raises the far end's `kSignalPeerClosed`. An end
being destroyed is reached only through the raw pointer in `ChannelSide`, which
the core lock keeps valid; see [channel.h](../include/kernel/channel.h).

The user bits are the exception: `channelSignal` changes them under the end's own
lock alone, since they describe nothing in the queues. The kernel never touches them,
and the far end is not told. A [local socket](../../services/local-sockets.md#connections)
records its shutdown there, so every holder of the end, in any process, sees it.

A read takes the head message under the core lock and claims nothing, so an empty
read cannot take a report from a racing write.

### Writable

`kSignalWritable` is set on an end while the far end exists and its queue has
room for a message of the largest size (`kMaxMessageSize` bytes, any handle
count) under both the message and byte limits (`Channel::hasRoom`). The margin is
what makes the signal useful: a writer refused with `kNotReady` waits for it, and
once woken a write of any size fits unless another writer took the room. Waking
it for room only a smaller message fits would let it find the queue full again
while the signal stays set, and a level binding would spin. A small write can
still succeed while the signal is clear.

The far queue changes under the same core lock as the near one, so `send` clears
the writer's bit when it fills the queue, `receive` sets the peer's when it frees
room, `returnMessage` clears it again if the returned message takes the room
back, and `~Channel` clears it with `kSignalPeerClosed`.

### Calls

`channelCall` is the one way a program's thread waits on a channel, and it waits
for one message rather than for a signal. Under the core lock, in the critical
section that queues the call, it registers a `ChannelCaller` on its own end: the
transaction ID (the call's first four bytes) and the thread's parking semaphore,
which futex waits share. Every message written to that end is matched against the
registered callers before it is queued. A match goes to the caller instead, its
semaphore is released after the lock, and nothing about the end changes: no
signal, no count, and the queue's limits do not apply, since nothing was queued.
Messages that match no caller are queued as usual, so an end can carry calls from
several threads and other traffic at once.

The caller waits on the semaphore and reads its state under the core lock, so a
wake left over from an earlier wait is ignored. If its deadline passes or its
thread is terminated first, it replaces its record with a heap copy marked
abandoned, and the reply is discarded when it arrives; if that allocation fails,
the reply is queued instead. `~Channel` sets `kPeerClosed` on the far end's
callers and releases their semaphores under the core lock, since a record can be
gone once its state is seen; the semaphore's lock nests inside the core lock as
an end's does. A caller holds a reference to its own end, so only abandoned
records can remain on an end being destroyed. See
[channel.cpp](channel.cpp) and the contract in
[channel.h](../../common-include/base/system/channel.h).

## Pageset holds

A pager-backed pageset counts what holds it: every handle that lacks
`PagesetRights::kPager`, and every reservation that has mapped it. `kSignalUnused`
is set while the count is zero, from creation until the pager hands out its first
handle and again whenever the last holder goes. The handle `pagerCreatePageset`
returns carries `kPager`, so the pager's own handle never holds; a duplicate the
pager narrows for a client does not carry it, since `kAll` leaves it out.

The handle table reports each handle's life through `Object::handleOpened` and
`handleClosed`: an install by a creating call or a duplicate, a close from a table,
and the close of a handle still in an unread message when the message is destroyed.
Moving a handle into a message and out again is neither, so a handle on its way to
another process still holds. `handleReplace` reports the new rights as an open and
the old as a close, after the entry changes, so a close racing it can be counted
first; the count is signed for that reason, and is right once both have arrived.

A reservation holds through its reverse-map entry, from its first mapping of the
pageset until it is destroyed or `vmarFree` frees the last span in it that shows the
pageset; a copy-on-write span counts, since it shows the pageset's pages until each
is copied. That second case matters because the C library maps every file into one
reservation per process, so without it a file a program had unmapped would stay held
until the program exited. Attaching happens under the address space's region lock;
it only ever clears the signal, which owes no watcher a packet. Detaching happens
when the entry is destroyed, after the region lock is released, so it can deliver.
See `Pageset::hold` in [pageset.cpp](../memory/pageset.cpp) and
`Vmar::forgetUnmapped` in [vmar.cpp](../memory/vmar.cpp).

## Memory pressure

The pressure object's signals are the level. `Pressure::moved` reads the level
under the object's lock before setting its bit, so two changes reported at once
cannot leave the older level set. A watcher of every change binds all three
level bits with `kWaitEdge`; see [memory.md](../memory/memory.md).
