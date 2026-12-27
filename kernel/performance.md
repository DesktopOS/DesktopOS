# Performance states

A processor running work can run at one of several frequencies. A slower one
takes a lower voltage and less power, at the cost of finishing later. Until it is
told otherwise, a processor runs at whatever frequency firmware left it at.

Intel processors with hardware-controlled performance (HWP) choose their own
frequency, within limits and with a preference the kernel gives them; see
[Hardware-controlled performance](#hardware-controlled-performance). Elsewhere
on x86-64 the kernel chooses from the states firmware describes, as the rest of
this page explains until that section. Boost (AMD's core performance boost) is
left as firmware set it; only the base performance states are chosen.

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

Those numbers follow Linux's `ondemand` governor in spirit. The frequency matters only while the processor
runs: in C2 the core is powered down whatever its state.

## Interactive threads

Busy share cannot tell work with a deadline from work without one. A thread that
draws a frame for every refresh and is busy for half of each looks like light load,
and the governor slows its processor until the frame takes most of the refresh. On
the HP laptop that made `ui-demo`'s frame take 9.5 ms against the compositor's 10.7 ms,
and any extra load dropped it to every other refresh.

So a thread can say its work has a deadline: `threadSetLatency` with
`ThreadLatency::kInteractive` ([thread.h](../common-include/base/system/thread.h)), the
class that also gives it [short slices](scheduling.md#fair-scheduling).
While an interactive thread runs, its processor is at the fastest allowed state;
when it blocks or another thread takes over, the governor's choice applies again. The
scheduler checks at every switch, and the call applies the class at once to the
thread making it; `threadGetLatency` reads it back. Busy time at the faster state
counts toward the window as the work it did, so it does not make the governor choose
faster states for other threads.

A thread is interactive only while it does the work with the deadline, since every
change of class on a hybrid or HWP processor is a change of voltage. The Compositor's
thread is interactive while it draws a pass, and normal while it routes input and
answers clients ([services/windows.md](../services/windows.md#backends)). The window
library raises a client's thread from the time it acquires a frame until it commits
or drops it, and then puts back the class it found, which may be one the program set
([Client frames](../services/windows.md#client-frames)). A thread switching class at
every touchpad report, 143 times a second on the XPS 13, was enough to make its
voltage regulator whine.

On the laptop (x86_64 test build, kept logs of 2026-10-01), `ui-demo`'s paint took
5.6-5.9 ms with interactive threads, as it did with `pstates=0`, and it drew every
refresh while the pointer moved. Without them it took 9.5 ms, and 11 ms while the pointer
moved, which halved its frame rate.

## Hardware-controlled performance

On an Intel processor whose CPUID leaf 6 offers HWP with its energy/performance
preference, the boot processor turns HWP on (`IA32_PM_ENABLE`) and each
processor writes its own `IA32_HWP_REQUEST` as it starts, in
[arch/x86_64/performance.cpp](arch/x86_64/performance.cpp). Once on, HWP stays
on until the next reset, and `IA32_PERF_CTL` no longer sets the frequency, so
the kernel answers `systemPerformanceStates` with `kNoCall` and the Acpi service
gives it no table. `hwp=0` on the boot command line leaves HWP off, and the
governor above runs on `_PSS` instead.

The request lets the processor run anywhere from the lowest performance level
its `IA32_HWP_CAPABILITIES` names to the highest, turbo included, and leaves the
level and the window it averages over to the processor. What steers it is the
energy/performance preference, from 0 (performance) to 255 (energy), which
`systemPerformancePreference` sets for every processor
([system.h](../common-include/base/system/system.h)):

| Preference | Value | Linux's name |
|---|---|---|
| `kPerformance` | 0x00 | `performance` |
| `kBalancedPerformance` | 0x80 | `balance_performance` |
| `kBalancedEfficiency` | 0xc0 | `balance_power` |
| `kEfficiency` | 0xff | `power` |

The kernel starts at `kBalancedPerformance`. The Power service sets the
preference from the `system.power.performance` setting and the AC adapter: its
balanced setting is `kBalancedPerformance` plugged in and `kBalancedEfficiency`
on battery, as Linux's power-profiles-daemon chose on the XPS 13 DX13260
([services/power.md](../services/power.md#the-processors-preference)).

While an [interactive thread](#interactive-threads) runs, its processor asks for
nothing below its guaranteed performance, the base frequency, with preference 0,
and goes back to the shared request when another thread runs. Leaving that state
waits for the next thread, as with the governor, so an idle processor can still report
an interactive thread's request. A wake from suspend writes each processor's request
again.

Where the kernel chooses from `_PSS` instead, `kPerformance` keeps every processor
at its fastest allowed state and the other preferences leave the choice to the
governor.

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
`sysctl cpu.N.pstate` and `cpu.N.pstateK.time`. Under HWP it reports the low 32
bits of each processor's request instead, as `cpu.N.hwp.minimum`,
`cpu.N.hwp.maximum` and `cpu.N.hwp.preference`.

`systemPerformanceLevels` reads what each processor offers now from its
`IA32_HWP_CAPABILITIES`: the highest level and the guaranteed one, as
`cpu.N.hwp.highest` and `cpu.N.hwp.guaranteed`. Heat and power limits can move
both, and `cpu.N.capacity` and the request keep the levels read at boot, so a
difference between them is a processor held back. `cpu.N.hwp.highest.changed` and
`cpu.N.hwp.guaranteed.changed` are 1 once the processor has set that level's bit in
`IA32_HWP_STATUS`, which the kernel clears only as the processor starts, so they
also show a change that came and went between two readings. Only the processor
itself can read these registers, so the call interrupts every one of them, and
`sysctl` makes it only for `cpu` names.

Where CPUID leaf 6 offers the APERF and MPERF counters, a processor also reads
them as it starts and stops being busy, and reports what they advanced since
boot: `activeCycles` at the frequency it ran, `referenceCycles` at
`referenceMegahertz`, the time stamp counter's rate. Both count only while it
runs, so over an interval, `referenceMegahertz` times the active cycles over the
reference cycles is the average frequency it ran at while busy. `top` shows that
for each processor over its interval, and `sysctl` lists the totals as
`cpu.N.cycles.active` and `cpu.N.cycles.reference`. A processor that stays busy
without a switch reports its counts as of its last one.

## Limitations

- x86-64 only. Neither aarch64 board's devicetree describes operating points.
- HWP has run on one machine, the XPS 13 DX13260, with an x86_64 production build
  on battery (2026-12-01). `sysctl cpu` read each request as described: minimum 1,
  maximum 50 and 52 on the performance cores and 34 on the efficient ones,
  preference 192. Under load from busy threads `top` showed the performance cores
  at about 4450 MHz and the efficient cores at about 3394 MHz, their highest.
- A processor's highest and guaranteed performance can change at run time, which it
  reports by an interrupt the kernel does not take, so an interactive thread's floor
  is the guaranteed level read at boot, and placement's capacities are the highest
  levels read then. On the XPS 13 DX13260 neither moved (2026-12-27): `sysctl cpu`
  and `sysctl package.limited`, read 50 times about 2 s apart while six `timeout 120
  yes > /dev/null` ran, gave highest levels of 50, 52 and 34 and guaranteed ones of 17
  and 14 every time. The sustained power limit held the package back in one of those
  readings and the highest turbo in 45. An earlier minute of the same load reached
  74 °C.
- HWP is not offered without its energy/performance preference, which every
  processor with HWP since Skylake has; `IA32_ENERGY_PERF_BIAS` is not used.
- `_PSD` (which processors share a frequency) is not read. On the HP laptop it
  puts processors 0 and 1, 2 and 3, and so on in domains of two coordinated by
  hardware (`HW_ALL`), which runs the core at the faster of the pair's two
  requests. So nothing is lost by each asking for its own.
- QEMU has no `_PSS`, so the suite only checks that the kernel refuses a table
  it would not write. On the HP laptop, `sysctl cpu.0.pstate` read the slowest
  state at idle and the fastest under load (2026-10-01).
