# Lock order checking

A kernel built with `DBG`, which is the test build, checks the order spinlocks are taken in and
stops the machine the first time it sees an order that could deadlock, without waiting for a timing
that makes it happen. A production kernel has none of this: no checks, no extra lock state, and none
of the classes' names. The code is [sync/lockorder.cpp](sync/lockorder.cpp), called from
[sync/spinlock.cpp](sync/spinlock.cpp).

## Classes

Every `Spinlock` names its class when it is declared, and locks with the same name are one class
wherever they are, so every channel's lock counts as one lock:

```cpp
Spinlock lock_{"handle table"};
Spinlock WatchdogLock("watchdog", Irql::kHigh);
```

The order that matters is between kinds of lock: a path that takes one channel's lock and then a
handle table's says the same thing about any other channel and table. A name rather than the
place a lock is declared because the language can only say where a member lock is constructed, not
where it is declared, and a constructor initializing two member locks would have made them one
class.

Locks in an array share a class. `InterruptLineLock` is a `Spinlock` for that case, whose default
constructor names the class, since array elements have no initializers to name one in.

## What it reports

Each report panics, so a test run that hits one fails. The panic message names the classes involved
and what the processor holds, followed by the panic's own stack trace.

- **An inversion.** The first time a class is held while another of the same level is taken, the
  order is recorded. If the order the graph already knows runs the other way, directly or through
  other classes, that is a cycle, and the report gives each order in it with the return addresses
  of where it was first seen.
- **Recursion.** Taking a lock this processor already holds would spin forever. Readers do not
  exclude one another and the lock does not hold back a reader for a waiting writer, so a shared
  hold taken twice is not reported.
- **Two locks of one class.** Nothing says which of the two comes first, so two paths can take them
  in opposite orders. Nothing nests locks of one class today, and there is no way to say that a
  particular nesting is ordered; a place that needs it would add one.
- **A level the lock cannot protect against.** A lock taken above its own level leaves it held by
  code an interrupt at that higher level can interrupt, and the interrupt would wait for it forever.
  `InterruptProtection::raise` panics on this in every build; `DBG` names the lock first.
- **A release that drops the level.** Releasing a lock restores the level from before it was taken.
  If that is below a lock still held, which happens when locks are released out of order, the other
  lock's protection is gone.
- **Releasing a lock this processor does not hold.**

Shared and exclusive acquisitions count alike in the graph, so two classes only ever taken shared,
in opposite orders, would be called an inversion though they cannot deadlock. No such pair exists:
the kernel's only shared acquisitions are of `InterruptLineLock`, and they do not nest.

## Why only the same level

The graph holds only orders between locks of one level. The level only rises as locks are taken, so
holding a higher-level lock and taking a lower one already panics, and an order across levels can
never be half of a cycle. The same fact deals with interrupts: an interrupt only lands above
everything it interrupts, so the locks it takes are above everything already held, and none of it
is related. Most code holds one or two locks at a level, and most processors are at one level, so
this leaves about fifty orders in the whole graph.

## How it works

Each processor keeps the locks it holds, oldest first, in its control block (`HeldLocks`). They are
per processor rather than per thread because a thread holding a spinlock is above the level that
would let it move or be switched out.

Acquiring walks that list from the newest down while the level matches, and tests a bit for each
pair. A known order needs nothing more, and that is the whole cost in the common case. A new order
takes the checker's own lock, searches the graph from the new class back to the held one, and adds
the order. That lock is taken at `kHigh` and is not a `Spinlock`: the checker runs inside every
acquisition at every level.

The check runs before the lock is waited for, so a deadlock the order would cause is reported
rather than hung in.

An interrupt can land while the code it interrupted is changing `HeldLocks`, which never needs a
lock because only the interrupted processor touches it. The list stays readable by writing each new
entry on both sides of raising the count and zeroing a slot on the way out, so a slot at or past the
count is zero or the entry being added. An interrupt's walk stops at the first entry of a lower
level, and zero is one.

Classes and orders live in fixed tables, since the checker cannot use the heap, which uses
spinlocks. Filling either panics with the limit's name.

## Testing

`lockOrderSelfTest` runs at every `DBG` boot, on locks of its own, with reports counted instead of
stopping the machine: a consistent order, a chain, a direct inversion reported once, an inversion
through a chain, two locks of one class, an order across levels that must be ignored, and a release
that drops the level.
