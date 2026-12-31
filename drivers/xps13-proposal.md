# Proposal: the Dell XPS 13 DX13260

This proposal plans bringing DesktopOS up on a Dell XPS 13 DX13260 with what the HP
EliteBook 745 G6 has: processor power management, GPU acceleration, panel control
(blanking, brightness, variable refresh), Wi-Fi, Bluetooth, hardware video decode, the
touchpad, sound and suspend. Booting, the power button and refusing S3 work on the
laptop, and so do the touchpad (T0-T3), G1's brightness and blanking, the display
driver's own modeset and variable refresh (G2, G4), USB Ethernet, Wi-Fi, RAPL, HWP and
hybrid placement (P2-P4), G5a-G6, the GTs set up with their GuCs managing power and
running the driver's jobs, in VMs of their own, Vulkan through ANV with the compositor on
the GPU (G7), video decoding through Intel's media driver (G8), the speakers through the
audio DSP (A1-A5), suspend to idle (S1, S2a), Bluetooth (B1-B3) and the touchscreen. P1, P5,
monitors on USB-C (G3) and their sound (A6) are built; the rest is a plan.

It rests on three rounds of captures from Linux 7.2.15 (Omarchy) taken on 2026-11-29 and
2026-11-30 with
[capture-laptop-linux.sh](../tools/capture-laptop-linux.sh),
[capture-intel-gpu-linux.sh](../tools/capture-intel-gpu-linux.sh),
[capture-wifi-linux.sh](../tools/capture-wifi-linux.sh) and
[capture-bluetooth-linux.sh](../tools/capture-bluetooth-linux.sh), kept outside the
repository because they hold serial numbers and session keys. Statements marked
*inferred* are deductions the captures do not show directly.

## The machine

| Part | What it is | Linux driver |
|---|---|---|
| Processor | Intel Core 5 320 (Wildcat Lake, family 6 model 0xD5): CPUs 0-1 are P-cores (4.6 and 4.8 GHz, 3 MB L2 each, 6 MB L3), CPUs 2-5 are LP E-cores (3.4 GHz, one shared 4 MB L2, no L3). No SMT. HWP, EPP, HFI and Thread Director. TSC 2496 MHz from CPUID 0x15 | intel_pstate, intel_idle (from `_CST`) |
| Interrupts | Firmware leaves the local APIC in x2APIC mode; the MADT lists processors only as x2APIC entries, APIC IDs 0, 8, 0x40-0x46 | |
| GPU | Xe3 (8086:fd80): graphics IP 30.03, media 30.02, display 30.02. 2 Xe cores, 16 EUs; render, copy and compute engines on the main GT, one decode and one enhancement engine on the media GT. No VRAM; 56 MB stolen memory | xe |
| Panel | Sharp LQ134Z1, 13.4-inch LCD, 2560x1600 at 120 Hz, 10 bits per component, adaptive sync 30-120 Hz. eDP 1.5 at up to 5.4 Gbps on 4 lanes; PSR2 and Panel Replay capable; brightness by PWM only | xe display |
| External displays | Two USB-C ports with DisplayPort alternate mode (Type-C ports D and E). No HDMI | xe display, UCSI |
| Wi-Fi | Intel Wi-Fi 7 BE213 (CNVi, 8086:4d40): Bz MAC with Wh radio, 2x2, up to 160 MHz, 2.4/5/6 GHz. Firmware `iwlwifi-bz-b0-wh-b0-c109.ucode` | iwlwifi, op mode iwlmld |
| Bluetooth | BlazarIW on PCIe (CNVi, 8086:4d76), Bluetooth 6.0. Firmware `intel/ibt-1190-01a1-{iml,pci}.sfi` and `-pci.ddc` | btintel_pcie |
| Touchpad | Goodix 27C6:0D4C precision touchpad (`\_SB_.PC00.I2C5.TPD0`, HID GXTP7863) on LPSS I2C at PCI 00:19.1, interrupt on GPIO pad GPP_F_18 | intel-lpss, i2c-designware, pinctrl-intel, i2c-hid, hid-multitouch |
| Touchscreen | LXT2021 29BD:3102 on LPSS I2C at 00:19.0 | the same |
| Keyboard | PS/2 through an 8042 (`MSFT0001`, `_CID PNP0303`); the AUX port is disabled | i8042, atkbd |
| Sound | Intel audio DSP (8086:4d28) with SOF firmware over IPC4; a Cirrus CS42L43 on SoundWire link 2, two CS35L56 amplifiers on its SPI bus; microphones on the CS42L43. HDMI/DP through the display's HDA codec (8086:2823). No headphone jack | SOF, SoundWire, cs42l43, cs35l56 |
| Storage | Kioxia EG6 NVMe (DRAM-less, asks for a 64 MB host memory buffer) behind root port 00:1c.0. No VMD | nvme |
| USB | Two xHCI 1.2 controllers: 00:0d.0 (USB-C SuperSpeed) and 00:14.0 (USB 2 lanes, webcam) | xhci |
| TPM | Intel PTT over the Command Response Buffer interface (`INTC7002`, `_CID MSFT0101`, 0xFED40000) | tpm_crb |
| IOMMU | Intel VT-d, three units, no RMRRs | intel-iommu (interrupt remapping only) |
| Sleep | FADT sets Low Power S0 Idle; `\_SB.PEPD` (`INT33A1`) is the LPS0 device | s2idle |
| Other | ISH (00:12.0), NPU (00:0b.0), CSME (00:13.0, 00:16.0), processor thermal (00:04.0), PMC telemetry (00:0a.0, 00:14.2). No Ethernet, no Thunderbolt | |

## What carries over

Most of the system above the drivers does: the Device Manager, PciBus, the Acpi
service (ACPICA, the EC handler, batteries, the lid, ACPI video brightness
notifications), the NVMe and xHCI drivers, the 8042 and PS/2 keyboard drivers, I2cHid,
HidTouchpad and the compositor's gestures, the Gpu and Display interfaces and libgpu,
the Mesa and libva ports' DesktopOS pieces, FFmpeg and Chromium's VA-API path, the
wireless and Bluetooth services, net80211's station mode, the Bluetooth host stack and
HOGP, and the S3 suspend machinery.

None of the HP's device drivers for the processor's own devices apply: the AMD GPU,
MP2, AMD GPIO, HDA analog codec, iwm and the USB Bluetooth transport all have Intel
counterparts to write.

## Booting

Four things kept the kernel from booting on this machine, and are handled now
([kernel/boot.md](../kernel/boot.md)). The test build boots to the end of its suite since
2026-11-30, failing only `usePointer`, since nothing drives a pointer yet:

- **x2APIC.** Firmware leaves the local APIC in x2APIC mode, where the xAPIC registers at
  0xFEE00000 do not respond. The kernel now uses x2APIC wherever the processor offers it
  ([apic.cpp](../kernel/arch/x86_64/apic.cpp)): MSR access, the 64-bit command register
  with 32-bit destinations, and end-of-interrupt by MSR in the interrupt stubs. QEMU's
  virtio device set runs x2APIC and the hardware set xAPIC, as the HP does, so both are
  tested.
- **The MADT** describes the processors only as x2APIC entries with eight-bit IDs, which
  the kernel used to skip as duplicates of Local APIC entries. It now skips them only in
  a table that has Local APIC entries, as Linux does; a debug self-test checks this
  machine's layout.
- **Timer calibration** waited for PIT channel 2, which recent Intel platforms can gate.
  The kernel now takes the TSC's and APIC timer's rates from CPUID leaf 0x15 where the
  processor reports them (2496 MHz and a 38.4 MHz crystal here, checked at compile time),
  and a PIT that never expires ends in a panic that says so. Linux also disables the HPET
  here, which stops in package C10; the kernel does not use it.
- **The scheduler's start.** Each processor ends its boot by sending itself the
  scheduler's interrupt, and the code after assumed it had arrived. In x2APIC mode the
  request is an MSR write that returns before delivery, so the boot processor reached the
  "Scheduler error" panic after it. Processors now wait for that interrupt
  (`scheduleFromBoot`).

The TSC-deadline timer, which QEMU's emulation lacks, is not used yet.

## Processor power

What the captures show:

- **Idle.** `_CST` offers MWAIT 0x00 (C1), 0x21 (C6, 127 µs) and 0x60 (C10, 1048 µs), the
  last as ACPI type 3. Its MWAIT hints are filled in only after the OS has evaluated the
  processor `_OSC` (`PF00 & 0x200` in SSDT6); otherwise every entry asks for hint 0, and
  with no core below C1 the package stays out of its deep states. The Acpi service
  evaluates each processor's `_OSC` and keeps the type 3 entry
  ([processor.cpp](../services/acpi/processor.cpp)), which is P1. Intel's MWAIT C3-type states
  need no bus-master arbitration. Linux spent 76% of idle in the 0x60 state and reached
  package C10.
- **Performance.** Firmware leaves HWP off; Linux enables it and runs it autonomously
  with EPP 0xC0 on battery, asking for at least performance 5 on the P-cores and 4 on the
  E-cores (400 MHz) though HWP's lowest is 1. `_PCT` names functional fixed hardware with
  address 0, which the kernel used to refuse, leaving every core at the ratio firmware
  left in `PERF_CTL` (1.5 GHz); P3 replaces that with HWP. HWP's highest performance
  values (P-cores 50 and 52, E-cores 34) are comparable across core types and serve as
  capacities; CPU 1 is the favored core. Guaranteed performance is 17 on the P-cores and
  14 on the E-cores, their 1.5 and 1.4 GHz base; `PLATFORM_INFO`'s ratio of 25 is the
  time stamp counter's 2.5 GHz, not a base frequency.
- **Energy.** RAPL counts the package, the cores, the GPU, DRAM and the platform
  (`RAPL_POWER_UNIT` 0x0a0e03: 61 µJ), which P2 reads. Our idle (2026-12-01, on
  battery, `battery --package --sample 60`) drew 0.57 W in the package, against the
  0.46 W of Linux's idle below; [energy.md](../kernel/energy.md#limitations) has the
  rest.
- **Linux's idle**, the baseline to measure against (`turbostat --quiet --interval 30
  --num_iterations 1`, 2026-11-29, on battery, screen on at 40%, Wi-Fi associated,
  Bluetooth's driver blacklisted): every core 93-96% in the 0x60 state, the P-cores in
  core C7 and the E-cores in C6; package C10 58%, C2 5% and C6 6%, and about 31% in no
  package state though every core idled; package 0.46 W, DRAM 0.07 W, platform 1.75 W;
  graphics in RC6 99.7%. About 710 interrupts a second, 639 of them the local timer and
  20 thermal interrupts, most on the E-cores.
- **Limits and thermals.** Firmware sets PL1 15 W, PL2 35 W and PL4 93 W; the EC runs the
  fan; TjMax is 100 °C. Nothing needs the OS for safe operation (*inferred* from Linux's
  thermal zones never acting).

Proposed phases:

| Phase | Work | Size |
|---|---|---|
| P1 | Built: the Acpi service declares Linux's capability bits through each processor's `_OSC` before reading `_CST`, and keeps Intel's C3-type `MWAIT` states that need no bus master avoidance ([acpi.md](../services/acpi/acpi.md#processor-idle-states)). The platform `\_SB._OSC` waits for P3 | S |
| P2 | Works on the laptop (2026-12-01), but for the graphics counter, which had not moved from zero at boot, and the platform's, which reads below the package at idle: RAPL's package, cores, graphics, memory and platform counters, found by reading each register with a fault-safe read rather than from a model list, through the energy fold, Stats, `sysctl energy` and `battery --package` ([energy.md](../kernel/energy.md#intel)) | S-M |
| P3 | Works on the laptop (2026-12-01): HWP turned on at boot (`hwp=0` opts out), each processor's request spanning its lowest to highest performance with the preference the Power service derives from `system.power.performance` and the adapter; interactive threads raise the floor to the guaranteed level (base, 1.5 GHz on the P-cores) with preference 0 while they run; frequency from APERF/MPERF in `top` ([performance.md](../kernel/performance.md#hardware-controlled-performance)). With `hwp=0`, `_PCT`'s functional fixed hardware is read as `PERF_CTL` | M |
| P4 | Works on the laptop (2026-12-01; readings in [scheduling.md](../kernel/scheduling.md#placement-on-the-xps-13)): each processor's kind from CPUID `0x1A` and capacity from HWP; a waking thread is given an idle processor by class (interactive threads P-cores first, normal threads E-cores first, background and below-normal threads only E-cores), and a normal thread that keeps an E-core busy moves to an idle P-core; `hybrid=0` opts out ([scheduling.md](../kernel/scheduling.md#placement)). Cache topology (CPUID `0x1F` and `0x4`) is not read, as placing by class does not need it | M-L |
| P5 | Built: the package's and each core's temperature, what limits the cores' speed, the power limits and the package idle states, through Stats ([package.md](../kernel/package.md)), the performance levels each processor offers now ([performance.md](../kernel/performance.md#seeing-what-happened)), and the board's, SSD's, graphics' and Wi-Fi card's [sensors](sensors.md) | M |

The thermal interrupt, which would tell the kernel that a processor's levels had moved, is
left out: on the laptop they stay where they were at boot under load
([performance.md](../kernel/performance.md#limitations)), and Linux took about 20 of these
interrupts a second at idle. HFI, the table of each core's present performance and
efficiency whose updates the same interrupt announces, is left out with it, until placement
is seen to choose badly.

Thread Director classification is left out: Linux does not schedule by it, the window
library's latency class is a better signal for a desktop, and it costs a register read
per switch.

## Sleep

S3 is not an option: `_S3_` exists only because the DSDT hard-codes its `SS3` switch on, and
Linux's S3 attempt never woke, not from the RTC and not from a keypress. The FADT names
suspend-to-idle as the machine's sleep. Linux's 30 s s2idle kept the package in C10
throughout (about 0.35 W package, 0.44 W platform at most) but never reached S0ix. Of
what even the shallowest S0ix state (S0i2.0) needs, the PMC's counters show `CLINK_PGD0`,
`SMT1_PGD0`, `SMS1_PGD0`, `SMS2_PGD0` and `AON3_SPL_OFF` blocking for the whole sleep.
Unbinding Bluetooth, then Wi-Fi as well, then the sensor hub and the NPU as well changed
none of that, though the unbound radios were in D0 just before each sleep. Linux calls
CLINK the management engine's on older chipsets, so the engine (CSME) is as likely as the
radios (*inferred*). That was BIOS 1.3.0 and Linux 7.2.15. With BIOS 1.6.0 and Linux 7.3.6
(2026-12-06) the same four sleeps gave the same: C10 throughout, no S0ix, and the same twelve
blockers for all of each. The engine's firmware was 21.50.1.1345 both times.

Our own first measured sleep (2026-12-06, 269 s) woke to the keyboard, and the package
spent none of it in C10, so nothing can be said of S0ix yet. Linux names two causes of
that on this processor and prevents both: a core taking C1 when asked for its deepest state
(the firmware leaves C1 auto-demotion on), and the NPU in D0 without a driver. It also
ignores the devices' latency limits. The functions with drivers were in D0 here too, where
Linux had them in D3. All four are dealt with in S2's first part.

With that, a 355 s sleep the same day had every core down at least 99% of the time, but the
package in C2 for 99% of it and in C6 and C10 for none: something outside the cores held it.
No device reported a latency limit, and Wi-Fi, the I2C controllers, the SSD and the audio DSP
were in D3hot. What is left is the GPU, in D0 with its GTs' sleep up to the GuCs and its
display engine allowed DC6 but not known to reach it; the two USB controllers, whose state was not
looked at; and the functions without a driver, which Linux had in D0 too. Awake with the screen
on, Linux's GPU was in D0 and its package in C10 for 58% of the time, so being in D0 alone does
not hold the package.

With the dark display's buffers and latency left as xe leaves them, a 523 s sleep the same day was
no different, and the two USB controllers were in D3hot, armed to wake. The GPU had not started on
that boot, its checks having failed
([intelgpu/README.md](intelgpu/README.md#page-tables)). Awake after it with the panel lit, the
package did reach C10, for 25 s between two readings that also counted 0.9 s in C6 and 0.3 s in C2.
So this system does not keep the package up by itself, and some step of suspending does.

Measuring after each step
([suspendprobe=5](../kernel/suspend.md#finding-what-holds-the-package), the same day, with the GPU
serving) found which. With every device awake the package was in C10 for 85% of the time, and for
92% once the panel was dark. Over the whole suspend the GTs were in RC6 and MC6 for 359 of 365 s, and
the DMC entered DC5 once and, going by that, stayed: neither the GPU nor the display engine holds the
package. The first USB controller (`00:14.0`) did: once its driver had suspended it the package was in
C2 for 98% of every later step and of the sleep itself, where the step before had 98% in C10. The
driver halted it with the link to the webcam, on port 7, still running (U0). Linux suspends such
ports first, and had this controller in D3 before it slept.

Suspending the root ports before the halt was not enough by itself. Of sixteen sleeps with only that,
the package was in C10 for 99% of two (2026-12-06), one of them with the probe's 8 s between the two
steps, and in C2 for 99% of the fourteen after them (50 s to 7874 s, over four boots), from the halt
on. Those whose draw was read took 1.12 to 1.16 W in the package.

The driver now stops the devices' endpoints, suspends the ports, waits 10 ms, halts the controller and
has it save its state, as Linux does. With variants of that, on one boot on battery (2026-12-07), the
package was in C10 for 99% of four sleeps:

| Sleep | Endpoints stopped | 10 ms after U3 | State saved |
|---|---|---|---|
| 151 s | Yes | Yes | Yes |
| 1456 s | Yes | Yes | No |
| 396 s | No | Yes | Yes |
| 422 s, with 2 s after each step | Yes | Yes | Yes |

The wait is the one thing all four have that the fourteen had not, so the likely fault is halting the
controller before its ports have settled in U3 (*inferred*: the wait was not tried alone). That would
also make the first two sleeps luck and the probe. Saving the state clears four of the S0ix blockers
below.

With all three of those in the driver, three more sleeps on one boot (2026-12-07) were not all as good:

| Sleep | Power | Package | Package's counter | Battery |
|---|---|---|---|---|
| 2428 s | Plugged in | C10 99% | 266 mW | |
| 1041 s | Plugged in until it was about to wake | C2 99%, C10 0% | 326 mW | |
| 11233 s, the lid closed | On battery | C10 99% | 221 mW | 720 mWh, 230 mW |

So something still keeps the package in C2 for a whole sleep at times. The log's lines before the three
sleeps name the same devices in the same states, and being plugged in does not explain it, since the
first was too. The log now names the chipset's blocks that are still powered as each sleep begins, to
compare the next such sleep with
([acpi.md](../services/acpi/acpi.md#the-power-management-controller)). By the package's counter this
sleep in C2 drew far less than the 1.12 to 1.16 W of the earlier ones; why is not known.

The battery's figure, the only one for the whole machine, is 1.4% of its 52 Wh in three hours, or nine
days from full at that rate. The package's counter is not to be trusted in C10: read as soon as the
machine woke, it gave 62 and 63 mW for the first two of the four earlier sleeps and nothing for the
others, and read a little later, nearly the whole machine's draw. The platform's gave nothing for any.
Linux's 0.35 W is no figure to compare with, since its interval holds about 6 s awake beside 30 s
asleep.

In both measured suspends the package also left C10 for C2 about 60 s into the waits, while most
devices were still awake. The second time it returned by itself at about 97 s, seven steps before the
SSD was shut down; the first time it was back by the SSD's step, at 95 s. The steps it began and ended
in differ, and the time it began does not. The cause is not known: both fit the SSD working by itself
about a minute after it was flushed, and neither shows it. An idle machine that is awake may lose C10
the same way.

S0ix is not reached: the LPIT's `SLP_S0` counter moved in no sleep, and these held it up
throughout those in C10. Which of them each state needs off is from Linux's `substate_requirements`:

| Blocker | Needed off from | In Linux's sleep |
|---|---|---|
| `CLINK_PGD0`, `SMT1_PGD0`, `SMS1_PGD0`, `SMS2_PGD0`, `AON3_SPL_OFF` | S0i2.0 | Throughout |
| `FABRIC_PLL_OFF`, but not once the USB controller has saved its state | S0i2.0 | Hardly |
| `SE_TCSS_PLL_OFF` (the Type-C subsystem's), likewise | S0i2.0 | 6% of it |
| `SMT1_VNN_REQ`, `SMS1_VNN_REQ` | S0i2.1 | Throughout |
| `XHCI_PGD0`, `VNN_SOC_REQ`, likewise | S0i2.1 | No |
| `ISH_VNN_REQ` (the sensor hub's) | S0i2.1 | No |
| `AON2_OFF`, `AON5_OFF`, `XTAL_AGGR_OFF`, `FILTER_PLL_OFF`, `SOC_PLL_OFF` | S0i2.2 | Throughout |
| `IMG_PLL_OFF` | S0i2.2 | No |

The last column is the same for both of Linux's captures. So with the state saved, what blocks the
shallowest state is what blocks it under Linux, and nothing Linux does clears the first row. Ours alone
are `ISH_VNN_REQ` and `IMG_PLL_OFF`, which only deeper states need off. The sensor hub is in D3hot from
boot without a driver having started it, where Linux's driver had; whether that is why it asks for power
is not known.

What s2idle needs here: the LPS0 `_DSM` calls in Linux's order (Intel GUID functions 3
display off, 5 entry, 6 exit, 4 display on; Microsoft GUID functions 7 and 8 around
them), every constrained device in the D-state the constraint list names (most in D3,
the audio DSP and CSME in D0 with function 1, NVMe through `StorageD3Enable` and the
root port's D3cold resource), every processor parked in its deepest MWAIT state with
only armed interrupts able to wake it, and the EC GPE (0x6E, power button, lid, AC) and
RTC fixed event armed.

| Phase | Work | Size |
|---|---|---|
| S0 | Built: S3 is refused when the FADT sets Low Power S0 Idle, so `suspend` fails instead of hanging the machine ([acpi.md](../services/acpi/acpi.md#suspending)) | S |
| S1 | Sleeps and wakes on the laptop (2026-12-06): the kernel's suspend to idle, with the other processors parked in their deepest `MWAIT` state and every wired line but the wake lines masked ([suspend.md](../kernel/suspend.md#suspending-to-idle)); the Acpi service's loop that suspends again after a firmware event asking for nothing more, the LPS0 calls in Linux's order, and the package's idle states, the cores' and the LPIT's `SLP_S0` residency logged after each sleep ([acpi.md](../services/acpi/acpi.md#to-idle)); drivers told the suspend is to idle, and the keyboard's wired line left to wake it. IntelGpu accepts it, darkening the panel through its power sequencer and lighting it again on waking ([Suspending](intelgpu/README.md#suspending)); the touchpad's high Latency Mode while asleep is not done | L |
| S2a | Package C10 for 99% of six of the seven sleeps on the laptop since the USB controllers' ports are given time to settle, and of none of the other (2026-12-07; above), with C1 demotion off on every processor ([suspend.md](../kernel/suspend.md#suspending-to-idle)), the driverless NPU in D3hot from boot, every function but the GPU whose driver suspended in D3hot ([drivers/README.md](README.md#suspending-to-idle)), the latency limits ignored and the PMC's blockers logged ([acpi.md](../services/acpi/acpi.md#the-power-management-controller)), the display engine's DBUF, MBUS and package C latency left as xe leaves them with the panel off ([Suspending](intelgpu/README.md#suspending)), and the USB controllers' endpoints stopped, root ports suspended and given time to settle, and state saved around the halt. `suspendprobe=` measures the package after each step of a suspend | M |
| S2b | S0ix. Recommended: leave it until a firmware update lets Linux in, since the five blockers in the table's first row hold Linux up on the laptop's present firmware too, and since a sleep in C10 took 230 mW from the battery, nine days from full. The work of our own it would then need, as expected: every device on the constraint list in its state, which needs `_PS3` and power resources for the SSD and its root port's D3cold, the GPU in D3 and the CNVi radios. Apart from S0ix, LpssI2c's controllers in D3 between transfers while awake, as Linux keeps them | L-XL |

QEMU can test S1's ordering and resume paths, with an SSDT injected by `-acpitable`
standing in for the LPS0 device; only the laptop shows residency.

## Platform events, keyboard and TPM

- **Power button.** It arrives as EC queries `_Q10`/`_Q11` notifying the intel-hid device
  `HIDD` (`INTC10F1`) with 0xCE and 0xCF; the fixed power button never fires. The Acpi
  service now watches the Intel HID event devices and reports 0xCE as the power button
  ([acpi.md](../services/acpi/acpi.md#the-intel-hid-event-device)), which a press on the
  laptop showed on 2026-11-30. A suspend there is refused (S0), as it should be.
- **Special keys.** Brightness comes as EC queries `_Q0E`/`_Q0F` notifying `GFX0.DD1F`
  with 0x86 and 0x87; the Acpi service reports them
  ([acpi.md](../services/acpi/acpi.md#brightness-keys)), and the compositor acts on them
  through the display driver's backlight (G1). Volume, mute and Print Screen are PS/2 codes the
  keyboard driver maps already. Microphone mute is a Dell WMI event, which the Acpi service
  reports ([acpi.md](../services/acpi/acpi.md#dells-microphone-mute-key)).
- **Keyboard.** PS2M's `_STA` is 0 and Linux never probed the AUX port. The 8042 driver
  now leaves the port alone until a pointer device binds, as Linux does
  ([drivers/README.md](README.md)), so here only the keyboard's port is used.
- **TPM.** Built: [the TPM driver](tpm.md#the-interfaces) speaks the Command Response Buffer
  interface, and QEMU's `tpm-crb` tests it. Lock [seals the password](../services/lock.md#the-tpm) to
  PTT the first time it opens the volume.
- **VT-d.** Built: the kernel drives all three units, so every PCI device, the GPU included,
  reaches only its own memory and raises only its own interrupts
  ([kernel/iommu.md](../kernel/iommu.md#what-the-xpss-firmware-describes)). QEMU's `intel-iommu`
  tests it (`tools/run.py --iommu intel`). `iommugpu=0` on the boot command line leaves the
  GPU's unit off, and `iommu=0` all of them.

## Touchpad

The pad is a Windows Precision Touchpad (report 4: five contacts with confidence, tip,
ID, X 0-3637 and Y 0-2063 over 118 x 67 mm, scan time, count and a button; a depressible
clickpad; reports every 7 ms). It has no pressure or haptics usages. I2cHid, HidTouchpad
and the gestures carry over. Built 2026-11-30, and working on the laptop the same day:

| Phase | Work | Size |
|---|---|---|
| T0 | Built, with the pad's descriptor and reports in the HID host tests: the first of its two Input Mode fields is set, as Linux sets it, and Selective Reporting's switches are turned on. Its 256- and 736-byte vendor features made the descriptor fail to parse, which would have refused the pad; repeated usages are now one field ([i2c.md](i2c.md#hid-devices)) | S |
| T1 | Built: PciBus routes the pin of a function without MSI through the `_PRT`, asked of the ACPI service on the host bridge's channel ([acpi.md](../services/acpi/acpi.md#pci-functions)), and the Device Manager offers a line a driver already holds to it again without a handle ([README.md](README.md#wired-lines)). QEMU checks the routing of q35's LPC bridge; it has no function that uses the route | M |
| T2 | Built: [IntelGpio](i2c.md#gpio-interrupts), the communities' layout from `_DSD`, ownership and ACPI-mode checks, a locked pad's trigger checked rather than set, one pump for every community on line 14 | M |
| T3 | Built: [LpssI2c](i2c.md#intel-lpss), with the clock (100 MHz) and timing Linux uses, repeated starts, and polling if the routed interrupt never arrives | M |

The third round confirmed the details these rest on: Linux programs the controller with
fast-mode counts 0x4a and 0x96 and SDA hold 0x10004, which the computation reproduces; its
FIFOs are 64 deep and it has no iDMA; reads of the pad use a repeated start; at bind Linux
sets Latency Mode normal, Input Mode `{3, 0}` and Selective Reporting `{3, 0}`; and pin 18 is
host-owned with its interrupt enabled. Linux's controller sat in D3 while idle, which the driver
handles at bind; keeping it in D3 between transfers is S2's.

The touchpad, the brightness keys and brightness worked on the laptop on 2026-11-30. The
screen did not go dark when idle at first: the pad answers I2cHid's once-a-second safety read,
made without an interrupt, with its last report again, which counted as input
([i2c.md](i2c.md#hid-over-i2c)). With such repeats dropped, the log said the pad repeats and the
screen went dark, the same day.

On the laptop the log should show PciBus routing 00:19.1's INTB to line 21, IntelGpio taking
five communities on line 14, LpssI2c taking 00:19.1 and publishing `\_SB_.PC00.I2C5.TPD0`,
I2cHid claiming pin 18, and HidTouchpad taking the pad.

The touchscreen works on the laptop: [HidTouchscreen](i2c.md#touchscreens) and
the compositor's [touchscreen gestures](../services/windows.md#touchscreens). The log should show
LpssI2c taking 00:19.0 and publishing `\_SB_.PC00.I2C4.TPL1`, I2cHid claiming pin 44,
HidTouchscreen taking the screen, and the compositor reading it as a touchscreen.

## Display and GPU

xe and its display code are MIT-licensed, so the driver can follow them closely; the
probe trace (25,370 register accesses, none lost) records the whole eDP bring-up:
backlight and panel off, a 500 ms power cycle, link training at 5.4 Gbps on 4 lanes,
the pipe and backlight on. Brightness is one write per step to the PWM duty register
(period 192000, 200 Hz, from the VBT). The GT half of the trace records what xe does
with registers: forcewake, the PAT, the GuC's upload and its messages over the message
registers. The GuC's command transport messages, the ADS and page tables live in memory,
which the trace cannot show.

Mesa's Intel native context speaks only i915's interface, which never supported Xe3,
so ANV and iris need a new xe-shaped protocol, as the AMD driver's `amdgpuNative` is
amdgpu-shaped.

| Phase | Work | Size |
|---|---|---|
| G1 | Built 2026-11-30, and working on the laptop the same day: [IntelGpu](intelgpu/README.md) adopts the plane firmware lit, takes over the PWM backlight (brightness and the ACPI keys, with the VBT's floor of 6/255 of the period that Linux keeps) and blanks by backlight and plane | S |
| G2 | Built 2026-11-30, and working on the laptop by 2026-12-01: [IntelGpu](intelgpu/README.md) lights the panel itself at its EDID's preferred mode, 30 bits a pixel over four lanes at 5.4 Gbps as xe did: the VBT through the OpRegion (panel power sequence, backlight, the eDP child), power wells, DBUF, MBUS and watermarks, the C10 PHY's PLL and drive, DDI, link training, transcoder and pipe, two surfaces in stolen memory flipped at vertical blanks, the panel power sequencer, and DMC 2.31 with DC6 while dark. It reports the EDID and refresh rate. Blanking is panel power off. The CD clock stays firmware's; LOBF and ALPM are not built. FBC is built and has not run on the laptop ([Frame buffer compression](intelgpu/README.md#frame-buffer-compression)). Where it cannot plan the lighting, or with `intelgpu.modeset=0`, it keeps G1's | L |
| G3 | Built 2026-12-26: a monitor on each USB-C port ([Monitors](intelgpu/README.md#monitors)): the Type-C PHYs' ownership, the C20 PHY, hot plug, the sink read over AUX, link training that falls back, pipes B and C beside the panel's, and the display buffer, core clock, power controller and package C latency shared between them. Modes go to 3840x2160, at 10 bits a component, with variable refresh and in HDR where the monitor takes them. Multi-stream transport and display stream compression are not built | M-L |
| G4 | Built 2026-11-30, and working on the laptop by 2026-12-01, every flip on time and a still screen at 30 Hz: the timing generator's VMAX stretched to the EDID's 30 Hz and a push per flip ([Variable refresh](intelgpu/README.md#variable-refresh)), `OutputMode`'s minimum refresh rate in the Display protocol, which the compositor asks for wherever a mode offers it, and pacing at each output's own refresh rate, or none with variable refresh ([displays.md](../services/displays.md)) | M |
| G5a | Built 2026-12-01, and working on the laptop the same day: each GT's identity, forcewake and PAT, the driver's GGTT and system memory, GuC 70.83.0 loaded minimally into both GTs as xe's first load does, the hardware configuration table read, and the command transport buffers enabled ([The GT](intelgpu/README.md#the-gt)) | M |
| G5b | Built 2026-12-01, and working on the laptop the same day: the MSI and the GT's interrupt tree, the command transport's requests and the GuC's messages, the engines from the fuses and xe 7.4's rule tables for graphics 30.03 and media 30.02 (save-restore and context lists, steering, workarounds), MOCS, power gating, status pages and idle delays, the GuC's full load with the engines' register lists and workaround KLVs, its opt-in features and yield policy, SLPC within the fused range, and RC6 under the GuC ([The GT](intelgpu/README.md#the-gt)) | L |
| G5c | Built 2026-12-01, and working on the laptop the same day: logical ring contexts, registering and scheduling them through the GuC, the golden contexts recorded on each engine class, a sequence number and user interrupt per job, a store run on every engine, and GGTT invalidation through the GuC ([Submission](intelgpu/README.md#submission)). The job timeout and the GT reset ([Hangs](intelgpu/README.md#hangs)) are built and have not run on the laptop | L |
| G6 | Built 2026-12-01, and working on the laptop the same day: VMs with their own five-level page tables, scratch pages as NULL entries, mappings with a PAT index per mapping (refusing non-coherent and reserved ones), mapping to nothing, unmapping after the VM's jobs with page-selective invalidation by ASID through both GuCs, and contexts in a VM ([Page tables](intelgpu/README.md#page-tables)) | L |
| G7 | The xe native context (commands mirroring `DRM_IOCTL_XE_*`, answering the queries `xe-linux-query.c` recorded) and the Mesa changes for ANV; the compositor on the GPU, with tiled scan-out. The [GPU service library](gpuservice/README.md) shared with the AMD driver (G7a) and the driver's side of the protocol (G7b, [The xe native context](intelgpu/README.md#the-xe-native-context)) work on the laptop (2026-12-02); Mesa's side, [ANV](../ports/mesa/README.md#anv) (G7c), works there too (2026-12-02). Presenting and the compositor on the GPU (G7d, [Presenting from the GPU](intelgpu/README.md#presenting-from-the-gpu)) work there (2026-12-02), with Tile4 scan-out through a display page table and [compression](intelgpu/README.md#compression) offered (flat CCS cleared on the copy engine, a coherent compressed PAT index for clients, compressed Tile4 scanned out) | L |
| G8 | Video: the HuC's loading, then Intel's media driver (iHD, MIT and BSD-3) and gmmlib over the same protocol; libva-desktop's driver choice made per GPU. The HuC's upload and its authentication by the GuC ([The HuC](intelgpu/README.md#the-huc)), the media driver and gmmlib, through Mesa's Intel virtio layer built on its own, and libva-desktop naming the driver by the GPU's protocol ([ports/media-driver](../ports/media-driver/README.md)) work on the laptop, where vainfo succeeds and Chromium decodes through it, with ANV sampling P010 ([ANV](../ports/mesa/README.md#anv)) (2026-12-02), with the driver's surfaces compressed where the GPU driver offers compression ([Memory](../ports/media-driver/README.md#memory)). The GSC's firmware stays unloaded: it serves only protected content, which the decisions below leave out, and HDCP | L-XL |

xe's reports for G5 and G6: about 74 registers in the save-and-restore lists of the
two GTs and 22 workarounds applied in code rather than registers, which come from xe's
rule tables, ported and evaluated against each GT's fuses and stepping; default contexts complete for the copy, decode and enhancement engines, while the
render and compute ones are recorded by running a fresh context once and saving it, as
xe does; PAT index 2 write-back coherent, 3 uncached and 15 the display's compressed
write-through; and SLPC running the render GT between 1000 and 2500 MHz and media between
600 and 1200 MHz. Linux scans out compressed buffers (4-tiled with Lunar Lake's CCS), so
compression matters for the display's memory traffic as well as rendering.

Under Linux iHD decoded H.264, HEVC 8- and 10-bit, VP9 8- and 10-bit and AV1 8- and
10-bit exactly as software did; MPEG-2 differed, as on the HP. ANV's Vulkan Video is
experimental on Xe3 and Chromium has no Vulkan Video decoder, so iHD follows the
[VA-API decision](video.md).

PSR and Panel Replay stay off: Linux's kernel applied quirks disabling both on this
panel. It keeps the link off between frames (LOBF, with AUX-less ALPM) and compresses
the panel's plane (FBC). The driver compresses the plane too
([Frame buffer compression](intelgpu/README.md#frame-buffer-compression)) but does not
build LOBF, which leaves the link busy while the picture is still. Under Linux the DMC entered DC5 only while the panel was dark (its
count rose from 7 to 10 across the blanking capture and held while lit), which is when G2
allows DC6.

## Wi-Fi

OpenBSD's iwx refuses this card ("We do not support wifi 7 BZ devices"), but it
already speaks the MLD firmware API for Bz cards with the Wi-Fi 6E radio on version 100
firmware, and its transport handles the Bz family: context info, the IML, ROM start,
Bz descriptors. The driver is therefore a fork of iwx on net80211
([The iwlmld driver](wireless.md#the-iwlmld-driver)), brought up to the command
versions firmware c109 declares from Linux's iwlwifi and iwlmld ("GPL-2.0 OR
BSD-3-Clause"); mac80211 below them is GPL-only and is not used. FreeBSD runs Linux's
iwlwifi over LinuxKPI and its own net80211, at 802.11ac rates only.

The user's network is WPA2-PSK with CCMP on 5 GHz at 80 MHz, 802.11ax, which net80211
covers. SAE, GCMP, 6 GHz channels, EHT and MLO are gaps in the stack, not the driver.

| Phase | Work | Size |
|---|---|---|
| W0 | Built 2026-11-30: firmware c109 vendored, whose PNVM is embedded, which works on the laptop; the driver logs any command whose version differs from those it implements; the loader passes Intel's connectivity UEFI variables to drivers through the Acpi service | S |
| W1 | Works on the laptop 2026-11-30 (c106): the fork binding 8086:4d40, iwx's transport with Linux's Bz differences, firmware start, ALIVE v8, the NVM and MAC address, and iwlmld's init sequence, one RX queue and one vector | M |
| W2 | Joins the user's WPA2 network on the laptop 2026-11-30 (c106): station mode in iwlmld's order (PHY v6, MAC v4, link v8 and 9, station v3, session protection, keys, rate control v6, power v3), firmware-numbered TX queues, scan v18, rate format v3. Target: WPA2-PSK at 802.11ac 80 MHz | L |
| W3 | Works on the laptop 2026-12-07 at 80 MHz, MCS 11 and two streams: 802.11ax at 5 GHz. The driver offers 160 MHz too | M |
| W4 | WPA3-SAE and 6 GHz, when a network needs them | L |

**SAR.** The UEFI variables carry Dell's per-chain transmit limits (WRDS: about 12.5 dBm
at 2.4 GHz, 9-11 dBm at 5 GHz), which the driver reads from the machine and sends; the
regulatory settings that could raise power (LARI, PPAG, TAS) are not sent. See
[wireless.md](wireless.md#the-iwlmld-driver).

## Bluetooth

A reload returns the controller to its ROM: Linux then loads the IML (233 Secure Send
fragments, ECDSA-signed), resets, loads `pci.sfi` (3,470 fragments, 0.54 s), resets
again and writes the DDC. The PCIe transport (context info naming a 32-entry TX ring and
a 64-entry RX ring, doorbells, one MSI-X vector, sleep control) has only GPL references,
so its layouts and sequences are taken from them, and none of their code. The host stack, HOGP and the bonds carry over.

| Phase | Work | Size |
|---|---|---|
| B1 | Works on the laptop: the Intel loader over either transport: TLV Read Version, the two-stage boot, ECDSA headers, DSBR and DDC. On the build machine its plan of the firmware Linux loaded matches the trace's Secure Send fragments one for one ([Intel firmware](bluetooth.md#intel-firmware)) | S |
| B2 | Works on the laptop: the PCIe transport ([The PCIe transport](bluetooth.md#the-pcie-transport)) | M-L |
| B3 | Built 2026-12-10: D3hot through a suspend to idle, the firmware loaded again after a suspend to RAM and after a fault, one recovery in 5 s. Not built: the product reset through ACPI (`_DSM`, `_PRR` and `_RST`), which resets Wi-Fi too | M |

Wi-Fi and Bluetooth probe independently, but either one's product reset kills the
other's firmware, so the Acpi service should own `_RST`.

## Sound

The HP's parity is playback through the speakers and HDMI/DP, and recording from the
microphones. Linux plays through the whole SOF stack: Intel's signed DSP firmware
(`sof-ipc4/wcl/sof-wcl.ri` and a module library), topologies, SoundWire, the CS42L43
and the two CS35L56 amplifiers with their firmware, tuning files and the calibration
UEFI variable. The speakers play through the DSP as Linux plays them, with the same
firmware, library and topology ([intelaudio/README.md](intelaudio/README.md#the-dsp)),
and record from the microphones ([the path](intelaudio/README.md#the-microphones-path)). Linux's
SOF and SoundWire code is "GPL-2.0-only OR BSD-3-Clause" and can be ported; every Cirrus
driver is GPL-only and must be reimplemented. A monitor's sound goes through the DSP to the
display engine's codec, which the display driver powers
([its path](intelaudio/README.md#monitors)).

| Phase | Work | Size |
|---|---|---|
| A1 | Works on the laptop 2026-12-06: SOF core: DSP power-up, the code loader over an HDA host stream, the library, the IPC4 mailbox. After powering down with the context saved, the driver boots the DSP from IMR | L |
| A2 | Works on the laptop 2026-12-06: topology parsing and the speakers' pipelines, with the link stream decoupled from the host's. The messages for the stream Linux played are checked on the build machine against those it sent. The microphones' pipelines come from their own topology | L |
| A3 | Works on the laptop 2026-12-06: link power, the Cadence manager under the links' hardware sync, commands, peripheral status and alerts on interrupts, clock stop, one stream. The microphones' is a second stream beside it. The driver takes a wake by the codec | L-XL |
| A4 | Works on the laptop 2026-12-06: the CS42L43's boot, clocks, routing from SoundWire port 6 to its serial port and speaker outputs, its SPI controller, its alerts and reset check | M-L |
| A5 | Works on the laptop 2026-12-06: the two CS35L56s' firmware and tuning download, calibration, play and pause. The amplifiers never run without tuning and calibration, and Linux's volume cap is kept. They hibernate between streams, as Linux's runtime suspend has them, and the driver wakes them without downloading firmware they kept | L |
| A6 | Built 2026-12-26: a monitor's sound ([Monitors](intelaudio/README.md#monitors)), through a pipeline of its own on the DSP, the controller's HD Audio link and the display engine's codec, with the display driver's part ([A monitor's sound](intelgpu/README.md#a-monitors-sound)). Two channels at 48 kHz | M |

A USB-C adapter for headphones, or a USB headset, has [a driver of its own](usbaudio.md), on
either laptop.

## Order

1. **Boot** (x2APIC, MADT, timing, the scheduler's start), then P1 (idle states), S0 (no
   S3), the power button and the 8042. The desktop runs with the keyboard and NVMe.
2. **Touchpad** (T0-T3) and **G1** (brightness and blanking), working on the laptop.
3. **USB Ethernet**, then **Wi-Fi** (W0-W2), both working on the laptop. The machine
   has no Ethernet port. [UsbEthernet](ethernet.md#usb-adapters) drives CDC ECM and
   NCM adapters, which covers Realtek's RTL8153 (the user's, over ECM) and RTL8156 and
   most USB-C adapters, on either laptop. An adapter with no CDC configuration, such as
   ASIX's AX88179, needs a driver of its own.
4. **Power**: P2-P4 and S1, in parallel with **G2** and **G4** (own eDP modeset, VRR).
5. **GPU acceleration** (G5-G7), the longest piece; G5a-G6 work.
6. **Video** (G8) and **Bluetooth** (B1-B3).
7. **Sound** (A1-A5).
8. **USB-C displays** (G3) with their sound (A6), and the **TPM**, all built.
9. **The touchscreen**, working on the laptop.

For comparison, the AMD driver took about nine weeks for display, GPU and video. The
Intel display work should be similar; the GT is larger, because the GuC's protocol lives
in memory and the trace does not show it.

## Decisions

Made by the user on 2026-11-29:

- The order above.
- The built-in speakers are in scope (A1-A5).
- The Bluetooth PCIe transport takes its layouts and sequences from Linux's GPL btintel_pcie,
  and none of its code, as the Bluetooth driver already reads BlueZ.
- The touchscreen is in scope, after everything else.
- Firmware is the newest linux-firmware offers that the driver supports: for the GPU,
  the newest GuC, HuC, GSC and DMC for this platform (GuC 70.83.0 when written, newer
  than the 70.72.1 Linux ran); for Wi-Fi, the newest `iwlwifi-bz-b0-wh-b0-c*.ucode` whose
  API the op mode implements.

Made by the user on 2026-11-30, the last four when step 4 began:

- **Wi-Fi.** A fork of iwx, brought up to the MLD firmware's command versions from
  Linux's iwlmld, on net80211; WPA3 and 6 GHz later. Porting iwlwifi over a mac80211
  shim was the alternative.
- The USB-C Ethernet adapter is Realtek-based, which CDC ECM or NCM covers.
- **HWP.** Enabled wherever the processor has it (it cannot be turned off until reset;
  `hwp=0` opts out), with `PERF_CTL` kept for AMD and for `hwp=0`, where Intel's
  functional fixed hardware `_PCT` is read as `PERF_CTL` as Linux's acpi-cpufreq reads
  it. Autonomous selection with EPP from a performance, balanced and efficiency setting,
  balanced being 0x80 on AC and 0xC0 on battery as under Linux; while an interactive
  thread runs, its processor's minimum rises to the base frequency with EPP 0.
- **Hybrid placement.** By class: interactive threads wake on P-cores, background and
  low-priority threads on E-cores, and normal threads prefer an idle E-core and move to a
  P-core when they keep one busy; measured with RAPL before anything more elaborate.
- **Suspend.** s2idle ships as soon as S1 works, before S0ix, logging package C10 and
  SLP_S0 residency at each wake.

Made by the user on 2026-12-01, for G5c-G8:

- **GPU protocol.** An xe-shaped native context: the community one
  ([xe-native-context-enablement](https://github.com/cmspam/xe-native-context-enablement),
  eight commands mirroring `DRM_IOCTL_XE_*`, Mesa's shared Intel virtio layer, an iHD
  shim) if its patches hold up on reading, otherwise one of the same shape written here.
  Mesa's upstream i915 native context does not apply to Xe3.
- **Vulkan only.** ANV, with no iris: nothing on the system uses OpenGL.
- **The Mesa changes** are carried as patches the port applies, the submodule unmodified.
- **What a client may do** follows the AMD driver's rules ([gpu.md](gpu.md#client-isolation)):
  render, compute, copy and video engines in G7 (video for Vulkan Video, which needs no
  HuC), and what needs the HuC or GSC in G8; no performance counters,
  protected content or GSC; client memory charged to the client; a program blamed for
  repeated resets refused. The GuC resets one context, so a hang costs only its owner.
- **Compression** follows rendering, as its own step; until then Mesa is told not to use it.
- **G7 includes composing the desktop on the GPU**: resources attached across contexts
  and the display scanning out tiled buffers.
- **Video.** iHD over that protocol.

## The third round of captures

The third round arrived on 2026-11-30 (`laptop-capture-20261130-083842` with
`--round2`, and `intel-gpu-capture-20261130-085052`, whose blanking took this time). The
touchpad's traffic and the I2C and GPIO registers went into T0-T3 above; its idle,
s2idle, wake and sound captures are for the phases that need them. So did
`wifi-capture-20261130-085318` with `--trace-load`, the card from binding through a
join on firmware c106, which W1 and W2 were checked against.
