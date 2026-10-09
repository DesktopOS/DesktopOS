# Performance states

A processor running work can run at one of several frequencies. A slower one
takes a lower voltage and less power, at the cost of finishing later. Until it is
told otherwise, a processor runs at whatever frequency firmware left it at. Boost
(AMD's core performance boost) is left as firmware set it; only the base
performance states are chosen here.

## Who decides what

As with [idle states](idle.md), the firmware describes the states and only the
[Acpi service](../services/acpi/acpi.md#processor-performance-states) can read
the description. For each processor it reads three objects:

- `_PCT`: the control register.
- `_PSS`: the states, fastest first.
- `_PPC`: the fastest state the platform currently allows.

It then calls `systemPerformanceStates`
([common-include/base/system/system.h](../common-include/base/system/system.h)),
which needs the `processor-power` manifest right. With `pstates=0` on the boot
command line it gives none, and every processor stays at the frequency firmware
left it at.

The kernel writes only the vendor's performance control register: AMD's P-state
control MSR (`0xc0010062`, family 10h and later) with an index no higher than
the hardware's highest P-state and naming an enabled P-state definition, or
Intel's `IA32_PERF_CTL` (`0x199`) on a processor with Enhanced SpeedStep.
Anything else is refused with `kInvalid`, since writing a model-specific
register a processor lacks faults.

The table is installed by IPI on the target processor, which starts at the
fastest allowed state. Giving the same table again with a new limit moves a
processor that is faster than the limit down to it.

## Choosing a state

The kernel decides, in [arch/x86_64/performance.cpp](arch/x86_64/performance.cpp),
from how much of a recent window the processor spent busy, meaning not in its
idle thread. The scheduler reports each switch between idle and busy
(`performanceSwitch`), so busy time is exact.

- A window is judged when the processor goes idle, if it is at least 5 ms long.
  While the processor stays busy, a timer judges it every 20 ms. The timer is
  armed only while busy and withdrawn when the processor goes idle, so an idle
  processor is not woken for it.
- If the processor was busy for more than 80% of the window, it gets the fastest
  allowed state. Otherwise it gets the slowest state at which the window's work
  would have kept it busy for at most 80%.
- A wake that follows a window older than 20 ms starts a new window. Otherwise
  the idle time before the wake would make new work look light.

Those numbers follow Linux's `ondemand` governor in spirit and have not been
tuned against measurements here. The frequency matters only while the processor
runs: in C2 the core is powered down whatever its state.

## Interactive threads

Busy share cannot tell work with a deadline from work without one. A thread that
draws a frame for every refresh and is busy for half of each looks like light load,
and the governor slows its processor until the frame takes most of the refresh. On
the HP laptop that made `ui-demo`'s frame take 9.5 ms against the compositor's 10.7 ms,
and any extra load dropped it to every other refresh.

So a thread can say its work has a deadline: `threadSetLatency` with
`ThreadLatency::kInteractive` ([thread.h](../common-include/base/system/thread.h)), the
class that also gives it [short slices](scheduling-design.md#separate-concepts).
While an interactive thread runs, its processor is at the fastest allowed state;
when it blocks or another thread takes over, the governor's choice applies again. The
scheduler checks at every switch, and the call applies the class at once to the
thread making it. The window library marks a thread the first time it acquires a
frame, and the Compositor marks its own thread. Busy time at the faster state counts
toward the window as the work it did, so it does not make the governor choose faster
states for other threads.

On the laptop (x86_64 test build, kept logs of 2026-10-01), `ui-demo`'s paint took
5.6-5.9 ms with interactive threads, as it did with `pstates=0`, and it drew every
refresh while the pointer moved. Before, it took 9.5 ms, and 11 ms while the pointer
moved, which halved its frame rate.

## Platform limits

The Acpi service watches each processor for notification `0x80`, which means
`_PPC` changed. On a worker thread it then reads `_PPC` again and gives the
table again with the new limit, logging the new fastest frequency at info. On
the HP EliteBook 745 G6, the embedded controller's `_Q04` query sets every
processor's limit (`RPPC`) and notifies each of them. It reads an
over-temperature level first (`OTLL = GTST ()`), so it is presumably how the
firmware slows a hot machine. `_Q06`, raised when the AC adapter changes,
notifies the first processor.

## Seeing what happened

`systemProcessorInfo` reports each processor's current state and, per state, the
microseconds it was busy there since boot. Through Stats these are
`sysctl cpu.N.pstate` and `cpu.N.pstateK.time`.

## Limitations

- x86-64 only. Neither aarch64 board's devicetree describes operating points.
- `_PSD` (which processors share a frequency) is not read. On the HP laptop it
  puts processors 0 and 1, 2 and 3, and so on in domains of two coordinated by
  hardware (`HW_ALL`), which runs the core at the faster of the pair's two
  requests. So nothing is lost by each asking for its own.
- QEMU has no `_PSS`, so the suite only checks that the kernel refuses a table
  it would not write. On the HP laptop, `sysctl cpu.0.pstate` read the slowest state
at idle and the fastest under load (2026-10-01).
