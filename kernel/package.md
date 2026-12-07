# The processor package

Intel processors report how hot they are, how much power they may draw, what is
holding their speed back, and how long the whole package has spent asleep. The
kernel reads them when asked, in
[arch/x86_64/package.cpp](arch/x86_64/package.cpp); nothing samples them in
between. What the package has used is the energy counters' to say, in
[energy.md](energy.md).

Two calls ([system.h](../common-include/base/system/system.h)), both
unprivileged like the other statistics:

- `systemPackageInfo` reads the registers any processor can read for the whole
  package. It interrupts nobody, so it is cheap enough to ask once a second.
- `systemProcessorTemperatures` reads each processor's own sensor. Only the
  processor itself can, so the call interrupts every one of them with `ipiCall`,
  waking those idle.

Both answer `kNoCall` unless CPUID names an Intel processor and its leaf 6 the
sensor: EAX bit 6 for the package's, bit 0 for the processors'. Stats relays them
as `Stats.package` and, with the devices' sensors, `Stats.sensors`
([services/stats.md](../services/stats.md#sensors)).

## What is read

| Register | Holds |
|---|---|
| `0x1b1`, `0x19c` | The package's temperature and the reading processor's, bits 22:16, as degrees below the next register's |
| `0x1a2` | The temperature where the hardware slows the processor (bits 23:16) and how far below it that starts (bits 29:24) |
| `0x64f` | What limits the cores' speed: now in bits 15:0, and since the register was cleared in bits 31:16 |
| `0x606` | The units: power in bits 3:0, as 1/2^n W, and time in bits 19:16, as 1/2^n s |
| `0x610`, `0x65c` | The package's and the platform's power limits, the sustained one in the low half and the burst one in the high half |
| `0x601` | The most the package may draw for an instant |
| `0x614` | What the processor is built to sustain |
| `0x613` | How long the power limits have held the package back |
| `0x60d`, `0x3f8`-`0x3fa`, `0x630`-`0x632` | How long the package has been in C2, in C3, C6 and C7, and in C8, C9 and C10, at the time stamp counter's rate |

`0x1b1` and `0x19c` are architectural. The rest are particular to models, and CPUID
does not say which a processor has, so each is read with `readMsrSafe` and left out
where it faults. An idle state whose counter is still zero is left out too, since a
processor answers zero for a state it does not have. The limit reasons' second half
is never cleared here, so it covers everything since the processor was powered on,
the firmware's time included.

The decoding is checked when it is compiled, against what an XPS 13 DX13260's
registers held under Linux (2026-11-30) and what Linux made of them.

## Limitations

- Intel only. AMD's temperature is in the registers its GPU driver maps, which
  [reports it](../drivers/amdgpu/README.md#watching-the-gpu), and the limits its
  firmware keeps to are not read.
- On the XPS 13 DX13260 `sysctl package` shows the package's temperature, limits and idle
  states (2026-12-06); none has been compared with another tool's reading. No virtual
  machine here has the registers, so the suite checks only that both calls answer `kNoCall`
  and that Stats agrees.
- A single package is assumed, as for the [energy counters](energy.md#limitations).
- The power limits are the model-specific registers'. A processor can be given
  others through memory-mapped registers, and keeps to the lower: on the XPS 13
  Linux read 15 W here and 24 W there.
- Register `0x601` gives a power only on recent processors. Before Tiger Lake or so it
  held a current, which would be reported as watts.
- The idle states count from power on, so what the firmware spent in them is
  included, and suspending to RAM may start them again.
- Each core's own idle state counters are not read. What the kernel asked for is in
  [idle.md](idle.md#seeing-what-happened).
- Nothing acts on any of it. The hardware slows itself, and the thermal interrupt is
  not used.
