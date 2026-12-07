# Energy counters

AMD processors from family 17h (Zen) on and Intel processors with RAPL count the
energy they use. The battery's fuel gauge reports in coarse steps, so comparing
two configurations through it takes half an hour of sampling (see
[services/power.md](../services/power.md#measuring-power-draw)). The processor's
counters resolve the package's power within a second. The kernel reads them in
[arch/x86_64/energy.cpp](arch/x86_64/energy.cpp). The package's temperature and
power limits are in [package.md](package.md).

## What is read

### AMD

Three model-specific registers, which the kernel uses when CPUID leaf
`0x80000007` sets EDX bit 14 on an AMD or Hygon processor of family 17h or later:

| Register | Holds |
|---|---|
| `0xc0010299` | The energy unit: bits 12:8 give it as 1/2^n J, 15.3 µJ when n is 16 |
| `0xc001029a` | The energy the reading processor's core used, in units, 32 bits |
| `0xc001029b` | The energy the package used, in units, 32 bits |

A core's register is shared by its two threads. With CPUID's topology extensions
the kernel tells cores apart by the core ID in leaf `0x8000001e`. Without them it
treats each processor as its own core. The cores together are reported as the
sum of the cores' counters.

### Intel

Intel's RAPL counts the package and, on most processors, parts of it and of the
machine as a whole. Each is a 32-bit register any processor can read:

| Register | Domain | Holds |
|---|---|---|
| `0x606` | | The energy unit: bits 12:8, as AMD's. 61 µJ (n = 14) on the XPS 13 DX13260 |
| `0x611` | package | The processor package |
| `0x639` | cores | Every core together (Intel's PP0); cores are not counted one by one |
| `0x641` | graphics | The integrated GPU (PP1) |
| `0x619` | memory | The memory (DRAM) |
| `0x64d` | platform | The whole machine as its power supply sees it (PSys), where firmware sets it up |

CPUID does not say which of these a processor has, and a list of models would
need updating for every new processor. So on an Intel processor the boot
processor reads each with `readMsrSafe`, which returns failure instead of
faulting on a register the processor lacks (see
[exceptions.md](exceptions.md#what-raises-an-exception)). Every register that exists
is read from then on, and its domain reported once it has moved from zero: the
graphics domain's can still be zero at boot, before anything has used the GPU.
Without the unit register and a package register that has moved, nothing is counted.
A virtual machine faults on the unit register.

### Wrapping

Every counter wraps at 32 bits: about 65.5 kJ at AMD's usual unit, over an hour
at 15 W, and 262 kJ at Intel's 61 µJ. The kernel adds each reading's difference
from the last, modulo 2^32, to a 64-bit total, so it only needs to read each
counter at least once per wrap.

## When the counters are read

A processor folds its core's counter, on AMD, and the domains' into the totals
when it goes idle, when it wakes, and in its timer interrupt. It does this at most once
every 10 ms. The hardware updates the counters about once a millisecond, so
reading more often would mostly see the same value. A busy processor always takes
timer interrupts, so its counter is never close to wrapping between readings,
and the domains' counters are read by whichever processor gets there first.

`systemEnergyInfo` ([system.h](../common-include/base/system/system.h)) reads the
domains' counters during the call, and says which domains the processor counts. Core totals are as their processors last read
them. A busy core's is at most 10 ms old. An idle core's stops when it goes idle,
and what it uses while idle is counted when it wakes. The call is unprivileged,
like the other statistics; a fine-grained power reading is a side channel, and
[security.md](../security.md) leaves those out of scope. Stats relays it as
`Stats.energy` and `sysctl energy` (see
[services/stats.md](../services/stats.md)), and `battery --package` samples it,
with a column for each domain counted.

Waking from suspend can restart the counters. `resumeEnergyCounters` runs on
the boot processor before the others start, and each counter is counted again
from its next reading. Up to 10 ms of use before the suspend is lost.

## Tracing

With the `power` [trace category](../library/trace.md), each fold records the
power since the previous one, in milliwatts: `packagePower`, and
`coresPower`, `graphicsPower`, `memoryPower` and `platformPower` for the
domains counted, and on AMD `core<N>Power`, named by the core's
lowest-numbered processor. In Perfetto they are counter tracks beside the
scheduler's switches. At AMD's usual unit a 10 ms interval resolves about
1.5 mW, and at Intel's 61 µJ about 6 mW. A core's interval runs between its own
readings, so one spent idle is a single long, low sample.

```sh
tools/run.py production x86_64 --trace=power,sched
```

## Limitations

- AMD, Hygon and Intel only; aarch64 has no counters.
- The package is the processor alone. It leaves out the display, Wi-Fi,
  storage, memory and the rest of the board, which the fuel gauge's figures
  include; only Intel's platform domain covers them. Whether a Picasso APU, such as the Ryzen 5 3500U, counts its
  integrated GPU in the package has not been checked. Comparing package power
  with the GPU idle and then busy with work that leaves the cores idle would
  show it.
- A single package is assumed. The core ID comes from leaf `0x8000001e`, which
  repeats in a second socket, and Intel's registers are read from whichever
  processor is at hand.
- Intel's memory and platform domains are taken to use the unit register's
  unit. That holds for client processors; some server processors count them
  in units of their own, which Linux keeps a table of and this does not.
- No virtual machine here has the counters, so the suite checks only that the
  call answers `kNoCall` there and that Stats agrees; on x86_64 that also takes
  Intel's probe through the fault it recovers from. On the HP laptop they are
  read with `battery --package`, as the
  [video engine's measurements](../drivers/amdgpu/README.md#the-video-engine) were
  on 2026-11-09. Intel's were read on the XPS 13 DX13260 with an x86_64
  production build on battery (2026-12-01): `battery --package --sample 60` at
  idle gave the package 0.57 W, the cores under 0.01 W, the memory 0.02 W and the
  platform 0.29 W, against Linux's 0.46 W package, 0.07 W memory and 1.75 W
  platform ([drivers/xps13-proposal.md](../drivers/xps13-proposal.md#processor-power)).
  With six threads busy, the package drew 14.1 W, the cores 12.1 W, the memory
  0.34 W and the platform 18.6 W.
- On the XPS 13 the platform read below the package at idle, which it includes,
  and above it under load. Why has not been found.
- Asleep in package C10 on the XPS 13 (2026-12-07), the platform's counter did not move,
  and the package's, read as soon as the machine woke, moved as by 62 mW in two sleeps
  and not at all in two. It may be updated only some time after waking.
- The XPS 13's graphics domain, whose register is zero at boot, has not been read
  there since a domain could start counting later.

## Proposal: an energy view

The counters say how much power the processor draws, not what made it draw it.
Next would be per-process counts of what wakes processors: timer expiries,
interrupt-driven calls (`ipiCall`) and device interrupts, attributed to the
process that asked for them. GPU time per context would complete the picture.
With both, a power change could be checked by reading which process's wakeups
moved, rather than by sampling the battery.
