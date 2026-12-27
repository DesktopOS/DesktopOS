# Clocks

The kernel keeps two clocks, in microseconds
([processor.h](include/kernel/processor.h)):

- **Monotonic**, `getMonotonicTicks`: time since boot, not counting time asleep. It is
  the machine's counter divided by its ticks in a microsecond: the time-stamp counter on
  x86-64, plus an offset that waking from sleep sets
  ([suspend.md](suspend.md)), and the generic timer's virtual counter on aarch64. Every
  timer and deadline uses it.
- **Real time**, `getRealtimeClock`: the monotonic clock plus an offset, which
  `clockSet` changes, as the Time service does from SNTP.

`clockGet` reads either in nanoseconds, at microsecond precision.

The counter is read once everything before the read has been done, with `rdtscp` on x86-64
and after an `isb` on aarch64. A processor may answer a plain `rdtsc` before the loads that
precede it, and a thread could then read a time earlier than one another thread had
already stored for it. The processors' time-stamp counters are taken to agree: the kernel
does not compare them.

## The clock page

Most of what programs ask the kernel is the time, so programs read it without a system
call. The kernel keeps one page, `ClockPage` in
[time.h](../common-include/base/system/time.h), holding which counter the clocks are
made of, its ticks in a microsecond and the two offsets
([clockpage.cpp](kernel/clockpage.cpp)). Each port fills them in `clockFigures`, in its
`time.cpp`. `clockPage` gives a program a read-only handle to it, which needs no
authority, and the page is made by the first program to ask.

The base library answers `clockGet` from it ([clock.cpp](../library/base/clock.cpp)):
the generator's `LibrarySystemCall` marker names the trap `__desktop_trap_clockGet` and
leaves the exported `__desktop_clockGet` to the library. On the first read it maps the
page; then it reads the counter itself, as the kernel does, and computes the same
microseconds, so a time a program reads and one the kernel gives it agree. Reading the
counter needs the port's permission: x86-64 never sets `CR4.TSD`, and aarch64 sets
`CNTKCTL_EL1.EL0VCTEN`. A page that names another counter, or none, sends the call to
the kernel.

The figures change when the time is set and when the machine wakes from sleep, which
call `clockPageChanged`. The kernel writes them as a sequence lock: the sequence is odd
while it does, and a reader reads it before and after the figures and the counter and
tries again if it was odd or changed.

`useClockPage` in the suite checks that the monotonic clock read this way never goes
back, on one thread or between two, that the kernel's own reading falls between two of
the program's, that a 20 ms sleep the kernel times takes at least 20 ms on it, and that
the real-time clock stays the same distance ahead. It logs what a read costs: 15 ns on
2026-11-10, aarch64 under Hypervisor.framework on an Apple M4 Mac mini.

# Timers

A [`Timer`](include/kernel/timer.h) is a waitable object signalled once its
deadline passes. Every wait with a deadline uses its thread's own timer, so sleeps,
futex deadlines and the deadlines of `portWait` and `channelCall` all go through one,
as does `timerSet` from user space
([base/system/timer.h](../common-include/base/system/timer.h)). The code is
[kernel/timer.cpp](kernel/timer.cpp).

A timer has a window rather than an instant: it fires once its deadline has passed
and no later than the deadline plus its slack. The window is what lets one
interrupt expire several timers. A timer is never answered early; it is late by up
to its slack, plus the microsecond the clock counts in, plus however long the
woken thread waits for a processor.

## Slack

A caller names a slack, or leaves it to the default: `kDefaultSlack` in
`timerSet`, `TimerRef::set` without one, and every wait's deadline, which has
nowhere to name one. Zero asks for none. The default, `defaultSlack`, is a share of
the time until the deadline, capped, by the arming thread's tier:

| Tier | Threads | Share | At most |
|---|---|---:|---:|
| Interactive | the interactive latency class, or a level above normal | 1/64 | 50 µs |
| Normal | the rest | 1/8 | 1 ms |
| Background | the background latency class, or a level below normal | 1/4 | 100 ms |

A thread that is both interactive and background by these tests is interactive. So
the Compositor, Audio and the input drivers, which run above normal
([scheduling.md](scheduling.md#who-runs-above-normal)), and window threads while they
draw, which ask for the interactive class then, wake almost exactly when they asked,
while a program started with `nice` may wake a quarter of its wait late, up to a
tenth of a second. The tier is read when the timer is armed, and the kernel's own
threads take it the same way.

The shares and caps are chosen rather than measured.

## The timer queue

Armed timers wait in one queue for the machine, ordered by both ends of their
windows. Every processor serves it, and none is special.

A processor's comparator can only be armed by that processor
([scheduling.md](scheduling.md#timers-and-preemption)), so serving the queue is a
matter of promises. `ProcessorControlBlock::timerQueueDue` is when a processor has
promised to look at the queue, and its comparator is armed for the earlier of that
and its scheduler deadline. The queue is covered while some processor has promised
to look by the time its earliest timer must fire, which is the end of that timer's
window:

- **Arming** a timer runs on a processor that is awake. If no processor will look
  by the end of the new timer's window, this one promises to and arms its own
  comparator, so no other processor is interrupted.
- **A look** expires every timer whose window has opened, then covers the rest:
  the processor withdraws its own promise if nothing queued still needs it, and
  promises the earliest end of a window if no other processor has.
- **The timer interrupt** of a processor whose promise has come due queues its look
  as a deferred call. Any processor's timer interrupt queues one too when a timer's
  window opened while it was awake anyway.
- **The idle loop**, before each wait, expires anything whose window has opened,
  since the processor is awake, and withdraws a promise nothing queued still needs,
  as when the timeout it was made for was cancelled because the wait it bounded
  ended first. Otherwise the processor would wake for nothing.

A thread woken by a processor that is idle runs there, rather than on another idle
processor that would have to be woken ([`Thread::schedule`](process/thread.cpp)).
That is the common case for a timer: the processor that expires it was asleep a
moment ago and is the one awake now.

A promise can only be withdrawn by the processor that made it. One made for a timer
that another processor then expired early, or that a thread on another processor
cancelled, still wakes its processor once, and that look covers whatever is left.
A processor that stops taking interrupts while it holds the earliest promise stops
every timer unless another processor is awake to look; see
[watchdog.md](watchdog.md#processors-that-stop-scheduling).

### Measured

On 2026-11-11, a production aarch64 build under HVF on the Apple M4 Mac mini, four
processors, booted with `tools/drive.py run aarch64 --size 1280x800 --fresh`,
and left on the desktop with a Terminal waiting in `sleep 120` between two
readings of `sysctl cpu`: the processors woke about 3.5 times a second between
them, from their idle threads' `state0.entries`, two runs. Timers made about half
of those wakes; [What wakes an idle machine](../library/trace.md#what-wakes-an-idle-machine)
says which. Earlier the same day, temporary counters in [timer.cpp](kernel/timer.cpp)
over a minute of a desktop whose programs then armed about 14 timers a second found
4 looks that expired nothing, so promises left behind by cancelled or early-expired
timers cost little.
