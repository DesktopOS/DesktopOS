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
back, that a 20 ms sleep the kernel times takes at least 20 ms on it, and that the
real-time clock stays the same distance ahead. It logs what a read costs: 15 ns on
2026-11-10, aarch64 under Hypervisor.framework on an Apple M4 Mac mini.
