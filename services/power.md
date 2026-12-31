# Power

The `Power` service shuts down, restarts and suspends the machine, decides
what closing the lid, the power and sleep buttons, and a long enough time without
input do, and keeps the holds programs take to stay awake. Callers ask it for a stop instead of coordinating one
themselves, because the steps span several components, some of which exist on
only one architecture: the compositor owns the windows, the Loader holds the
process handles, the namespace holds the mount table, the firmware provides
`\_S5_`, and the kernel provides PSCI.

## The sequence

[power.cpp](power/power.cpp) runs one sequence at a time. Each stage is reported
through `watch` as `stageChanged`.

| Stage | What happens |
|---|---|
| `closingWindows` | `Compositor.closeAll` sends every window the same advisory close request as its frame's close button, marked `stopping`, so that a program that would ask a person first can clean up instead, as [Files](../library/ui/files.md#progress-and-errors) does with a copy under way, or keep what is not saved as a [draft](../library/settings.md#drafts), as the Editor does. Clients may ignore it. |
| `savingGuests` | `VmManager.stopping` has each Linux guest saved for the next start to resume ([vms.md](vms.md#as-the-computer-stops)). VmManager answers once each is, or after 60 s, and starts no guest until the machine stops or Power tells it the stop failed. |
| `endingPrograms` | `Loader.endPrograms(apps, grace = 5s)` asks apps running in the [background](../library/loader.md#background-programs) to terminate, waits for every app to exit, ends the rest, and waits for their memory to be freed. A caller that declares `readyToStop` does not consume the grace wait. |
| `flushing` | `logSync` has the Logger store the [kept log](output.md#kept-logs) so far on a boot that keeps it, then `Vfs.flush` writes every mounted volume to its device and waits for the device. |
| `preparingDevices` | `DeviceRegistry.prepareToStop` asks every bound device to get ready for the power going: an NVMe controller's shutdown notification, a SATA disk's cache flush and STANDBY IMMEDIATE, or a radio leaving its network and stopping. |
| `stopping` | `Acpi.powerOff` or `Acpi.reset` if there is firmware, then `systemPower` if that did not stop the machine. Each is preceded by another `prepareToStop`. |

**Only apps are ended.** The Loader waits for each app to exit or be terminated
before the volume flush. Services remain available because they provide the
file systems that the remaining processes are demand-paged from. They stop when
the machine does. If an app remains after the Loader's bounded termination
settle, Power logs the failure and continues to the flush; that case has no
guarantee that the app has stopped writing.

**The Loader asks for a restart when an essential service ends**, such as the
Compositor or the file system the system volume is on, with the service named in the
reason. Steps that need the service that ended fail, are logged, and the sequence
continues; the Loader restarts the machine itself if this one has not within 30 seconds.
See [When a service ends](../library/loader.md#when-a-service-ends).

`Compositor.closeAll` sends an advisory close to every window, once the compositor has saved which
windows [come back](restore.md) after the start that follows. The Shell exits
when its panel receives that event, as other windowed apps do. The command-line
`shutdown` utility finishes its output before requesting the stop and sets
`readyToStop`, as `sysinstall --reboot` does once its install is flushed; the
test suite does the same after its tests finish. Power passes
the requesting program's Loader session identity to `endPrograms`, which skips
the grace wait for that program but still terminates and reaps it before
flushing. Other apps retain the full grace period. The Loader supplies the
session identity on its private [provider connection](loader/service_registry.capnp),
so a caller cannot choose another app to end early.

**Devices are prepared after the flush, and again before each power action.**
Services keep paging code in from volumes until the power goes, so a drive told
the machine is stopping can be asked for more. On the hardware device set, a
service read `libsettings.so` from the NVMe-backed system volume between the
controller's shutdown and the reply. A driver answers such a request by bringing
its device back, so the stop never loses a read, and the repeated
`prepareToStop` right before `Acpi.powerOff`, `Acpi.reset` and `systemPower`
prepares it again. A read in the moment between that and the power going can still
leave a drive running. The suite's `usePreparedDevices` checks the driver side: it
prepares every device, then reads every disk. `DeviceProvider.prepareToStop` in
[device.capnp](devicemanager/device.capnp) is the driver contract.

**`shutdown` and `restart` reply only on failure.** A conflicting stop request
gets `kNotReady`. A request that reaches the final power action gets its error
if the machine remains running; earlier step failures are logged and the
sequence continues. On success the machine stops and the caller never hears
back. The sequence runs as its own task because the caller is usually an app
that the sequence ends.

**A step that never replies stalls the sequence.** Only two waits have a
timeout: the grace period in `endPrograms`, and the wait for firmware to act on
a power-off. The executor cannot race an RPC against a timer, so other steps
wait indefinitely; a wedged device leaves the machine running rather than
stopping with a volume unflushed.

**The last few log lines can be lost.** The Logger is a process, and a record
written just before the power-off may not reach the console. Keeping the Logger
alive makes this uncommon, not impossible.

## Powering off

The firmware path is tried first where it exists.

- **The `Acpi` service**, on x86-64. Power-off evaluates `\_S5_` from the DSDT,
  which needs the AML interpreter; reset uses the FADT reset register. Neither
  call replies unless it fails, so the service waits a bounded time for the machine
  to stop. See [acpi/acpi.md](acpi/acpi.md).
- **The SMC**, on a Mac, which its [driver](../drivers/README.md#a-macs-smc) tells to
  turn the machine off. For a restart the driver only has the power chip note that it
  was asked for, and the kernel restarts the machine.
- **`systemPower`**, on every machine. On the virt board this is PSCI
  `SYSTEM_OFF` and `SYSTEM_RESET`, and it is the only path. On a Mac it is the
  watchdog, which restarts the machine whichever was asked for. On a PC it is a reset sequence (port 0xcf9, the keyboard
  controller, then a triple fault) for when ACPI is unavailable; it cannot power
  a PC off.

On a PC the `Acpi` service normally handles reset, so the kernel's sequence, written from
the register documentation, is a fallback. The aarch64 path runs on every headless test run.

## Suspending

`suspend` suspends the machine and replies once it has woken: to RAM (ACPI S3),
or to idle on a machine whose firmware says it sleeps that way, such as the Dell
XPS 13 DX13260 (see [acpi/acpi.md](acpi/acpi.md#suspending)). Nothing is ended:
programs keep running up to the sleep and carry on after it.

1. Power logs the reason, enters the `suspending` stage, has the [Lock
   service](lock.md#sleeping) cover the session, so nothing of it shows on waking until
   Lock decides, has VmManager pause its guests
   ([vms.md](vms.md#host-sleep)), and has the Vfs flush every volume, so a
   battery that runs out while the machine sleeps loses nothing written.
2. `DeviceRegistry.suspend` in [device.capnp](devicemanager/device.capnp) does
   the rest: the Device Manager asks `Acpi.sleepState` how the machine sleeps, sends
   `DeviceProvider.suspend` to every bound device one at a time, most recently bound
   first, with each device before its bus and its
   [supplier](../drivers/README.md#starting-devices), telling each whether the
   machine suspends to idle; then `Acpi.suspend` through `firmware/0`, with the
   wired lines of the devices that asked to wake the machine; then `DeviceProvider.resume` to each device it suspended
   as soon as its bus and supplier have resumed, alongside the others, so a bus
   restores what its children need (PciBus their configuration, xHCI their
   addresses) before their drivers are asked.
3. `Acpi.suspend` arms the lid, any button devices and the PCI functions the
   devices' answers asked for to wake the machine through their `_PRW` events. To
   RAM, it runs `_PTS` and has ACPICA enter S3, which hands the final register
   write to the kernel. To idle, it tells the LPS0 device and has the kernel stop
   the processors until an interrupt, suspending again after a firmware event
   that asks for nothing more. See [acpi/acpi.md](acpi/acpi.md#suspending)
   and [kernel/suspend.md](../kernel/suspend.md).
4. On waking the stage returns to `idle`, watchers are told `resumed`, Power
   logs how long the machine slept and how many devices did not come back, the guests
   that ran go on, and Lock is told, which uncovers the session or asks for the password.

**The device half runs in the Device Manager, not here, because the manager is
in the boot archive.** While the disks are suspended, any program that pages code
in from a volume waits for them, and Power is on the system volume: code it had
not yet run on the way back would be paged from a suspended disk by the very
process that has to wake it. Every program on the path from the devices
suspending to the devices resuming (the manager, the Acpi service, PciBus and the
disk drivers) is in the archive, and buses are bound before the drivers behind
them, so a driver loaded from a volume is suspended before its disk. Suspends go
one at a time for that reason: a driver loaded from a volume, suspending alongside
its disk, could wait forever for code on a disk that has already stopped. Resumes
go alongside one another, since such a driver resuming before its disk only waits
for it.

**A driver holds requests while suspended rather than failing them.** A request
that arrives between suspend and resume waits and is answered after waking, as
the contract in [device.capnp](devicemanager/device.capnp) requires: a failed
request would surface in a program as an error that has nothing to do with it,
and a disk's requests include demand paging. Drivers hold work their own way: a
gate in front of the device (virtio, NVMe, ATA, the Ethernet class), the lock
every command already takes (AHCI's ports, the i8042, MP2's I2C transfers, USB
storage), or by leaving a pending transfer for resume to queue again (xHCI's
interrupt polls). [drivers/README.md](../drivers/README.md#suspend-and-resume) has
what each driver does.

**A driver that cannot bring its device back refuses, and nothing sleeps.** The
default answer to `DeviceProvider.suspend` is `kNotFound`, which means exactly
that; the manager resumes the devices already suspended, logs which driver
refused, and the call fails with `kNoCall`. A suspend to idle keeps every device
powered, so a driver may accept it where it refuses one to RAM. The firmware
framebuffer refuses a suspend to RAM, since waking leaves the display engine
unprogrammed and FirmwareFb knows only the framebuffer's memory, and accepts one to
idle. VirtioGpu refuses while it runs Venus, since the reset that
waking brings discards every context's state on the host, and the driver could not
recreate it; only the UTM development machine has such a device. AmdGpu lights its
panel again after waking through the video BIOS, and refuses only where it could not
learn the panel that way; see
[drivers/amdgpu/README.md](../drivers/amdgpu/README.md#suspend-and-resume). `force`
suspends anyway, leaving a refusing device as it is, to test the rest on such a
machine; the device may not work afterwards.

**A device that does not come back is counted, not fatal.** Once the machine has
woken, a driver whose `DeviceProvider.resume` fails is logged by name and left as
it is, the other devices are still resumed, and `suspend` succeeds: the machine
is running, and failing the call would say it never slept. The reply's `woken`
counts those devices in `failed`, and the devices `force` left awake in
`refused`; neither counts a device its bus removed while resuming, as xHCI does
with one that is gone, since an unplug while asleep looks the same. `watch`
returns the same counts for the most recent suspend that slept, so a suspend
Power starts itself (the lid, a button, idleness) is reported to watchers along
with `resumed`. `shutdown -s` exits 1 when `failed` is not zero, and the shell
shows "A device did not wake". The suite's suspend tests
([apps/testsuite/suspend.cpp](../apps/testsuite/suspend.cpp)) fail on it, for
their own suspend and for the power button's and idle sleep's, and expect
`refused` to be one on the hardware device set, whose firmware framebuffer the
suite's own suspend forces past, and zero otherwise, including with `sleep=idle`. Under Venus they expect the
refusal, and the suite's own suspend checks only that, since forcing past VirtioGpu
would leave it awake on a device QEMU resets.

A machine with no firmware device (the virt board), or whose firmware offers
neither S3 nor suspending to idle, answers `kNoCall` without suspending anything.

### Waking

The lid, the power button, a USB keyboard and plugging something into a USB port
wake the machine, and a PS/2 keyboard where firmware wakes it for one. A lid is armed
through its `_PRW` general purpose event, where it has one, and a power button the
FADT declares a fixed event wakes it through its enable bit, which stays set through
the sleep; see [acpi/acpi.md](acpi/acpi.md#suspending). A keyboard's driver asks to
wake the machine when it suspends, and each bus on its way to the firmware arms the
next link; mice and touchpads ask not to, so moving or clicking one wakes nothing. See
[drivers/README.md](../drivers/README.md#waking-the-machine). QEMU wakes a guest
through QMP's `system_wakeup`.

### The lid

Power follows the firmware's lid, as the compositor does for blanking
([windows.md](windows.md#display-blanking)). On a transition to closed, if the
`system.power` setting `lidClose` ([power/settings.json](power/settings.json)) is
`sleep`, the default, it suspends with the reason "the lid was closed". `blank`
leaves the machine running with the screen off, which the compositor does in
either case. A machine that cannot suspend logs that the screen is off instead.

While `Compositor.outputs` says a display other than the built-in one is in use,
a close suspends nothing, whatever `lidClose` says: it takes only the built-in
display away, and the machine goes on as with the lid open
([windows.md](windows.md#workspaces)); sleeping when idle applies as always. A
display unplugged while the lid is closed leaves the machine running with every
screen dark, since only a close suspends. On the laptop on 2026-11-17, closing the
lid with a monitor on its HDMI port in use kept the machine running.

Only a transition suspends: the first reading, and the first after each wake,
only record the state, so a machine started or woken with its lid shut stays up.
`Acpi.lid` answers with the firmware service's count of wakes, which tells a
reading taken after a wake from one taken before the sleep. Power reads the lid
again as every suspend ends. A close while a suspend is under way, such as while
the devices resume after waking, is held and suspends the machine once that
suspend has ended, if the lid is still closed. The
`system.power` settings are read once the firmware is reached and followed after
that.

### The buttons

The power button and the sleep button both suspend, with the reasons "the power
button was pressed" and "the sleep button was pressed"; watchers are told
`powerButton` or `sleepButton` as well. Nothing asks first. A press that arrives
while a suspend or a stop is under way is logged and dropped, which covers the
press that woke the machine if the firmware reports it before the devices have
resumed: `AcpiLeaveSleepState` clears a fixed button's status on waking, so it
normally is not reported at all. Holding the power button to force the machine
off is the hardware's and never reaches the system.

Only a button the FADT declares a fixed event, or a power button an Intel HID event
device reports ([acpi/acpi.md](acpi/acpi.md#the-intel-hid-event-device)), reaches
Power. A button the firmware describes as a `PNP0C0C` or `PNP0C0E` device is armed
to wake the machine, but its notification is only logged; see
[acpi/acpi.md](acpi/acpi.md#threads).

### Sleeping when idle

Power suspends the machine once no keyboard or pointer input has arrived for
`system.power.sleepOnBattery` minutes while the machine runs on its battery, 15
by default, or `system.power.sleepOnAC` minutes otherwise, 30 by default
([power/settings.json](power/settings.json)); zero never sleeps. On battery means
an AC adapter that reports itself offline, as for the screen's timeouts, which
the compositor applies from the same domain
([windows.md](windows.md#display-blanking)). The reason logged is "no input for
N minute(s) on battery" or "plugged in".

While the session is [locked](lock.md), it is `system.power.idleWhileLocked`
minutes instead, one by default, where that is sooner, counted from when the
session was locked if that is later than the last input; the display's blanking uses
the same setting. Zero leaves a locked session to the other two. It applies even
where `sleepOnBattery` or `sleepOnAC` is zero, and at the lock screen a boot waits
at. Power follows `Compositor.locked` for it, and the reason logged ends in
"locked". A machine that fails to sleep while locked goes back to the other
timeouts until the session is next locked or unlocked, since each attempt covers the
screen and flushes the volumes.

The compositor sees the input, so Power asks it with `Compositor.idle`. The
countdown also starts over when the service starts and whenever a suspend ends,
for any reason and whether or not the machine slept: the monotonic clock does not
count the sleep, so the compositor's idle time after waking still includes the
time before it. A machine that fails to suspend therefore tries again, and logs
that it could not, once per timeout of continued idleness.

One check runs at a time, at the earliest moment the machine could be due: the
timeout after the countdown last started over, and after that the time left
going by the compositor's answer. A changed setting, the session locking or
unlocking, or a battery change from the firmware, which can mean the adapter
changed, has the check run again at once. A machine
without a firmware device, as the virt board is, or whose firmware says it does not
sleep, has no idle check.

Only input to the compositor counts, and a [hold](#holding-the-machine-awake) in
effect keeps the machine up whatever the countdown says. Typing over a network
connection, a program running, or a closed lid (with `lidClose` set to `blank`) keeps
nothing awake unless a program holds it.

### Requesting a suspend

The shell's power menu offers Sleep
([apps/shell/README.md](../apps/shell/README.md#power)), and `shutdown -s` suspends
from the command line; see [Requesting a stop](#requesting-a-stop).

## Holding the machine awake

A program that idleness must not interrupt takes a hold with `Power.hold(kind,
reason)`, or `PowerHold.hold` through `power.hold`, which stops nothing
([power.capnp](power/power.capnp)). The answer is one end of an event pair. The
service watches the other end, and the hold lasts until that end sees
`kSignalPeerClosed`: closing the handle releases it, and so does the holder ending
for any reason, since the kernel closes a process's handles as it ends, so a program
that crashes holding one leaves nothing held. An end passed to another process takes
the hold with it, still listed under the program that took it.

There are two kinds:

- **`machine`** keeps the machine from [sleeping when idle](#sleeping-when-idle). The
  screen still goes dark on its own timeout.
- **`display`** keeps the screen from [going dark when
  idle](windows.md#display-blanking), and the machine with it, while the holder shows
  a window: one on screen, in a workspace a display in use shows, not behind another
  window that is fullscreen, and not while the session is locked. Until then it holds
  nothing, so a video player whose workspace is not shown keeps nothing on. Power
  tells the compositor which programs hold the display (`Compositor.holdDisplay`), by
  the Loader sessions the compositor also knows windows' programs by, and follows
  which of them show one (`Compositor.displayHolders`), both in
  [window.capnp](compositor/window.capnp).

Holds are about idleness only. Neither kind keeps the machine up when the lid closes,
a button is pressed or someone chooses Sleep, lights a dark screen, or keeps a closed
lid's display lit. When the last hold in effect ends, both countdowns start over from
then, as if input had arrived, so the screen does not go dark the moment a long video
ends.

A reason says what the holder is doing, such as "playing a video", in 1 to 160 bytes
of UTF-8, and a program may have 16 holds at once across its connections
([holds.h](power/holds.h)). `holders`, on `power` and `power.status`, lists them
oldest first: the program's name as the Loader gives it, the reason, when it was taken
and whether it applies now, and `watch` reports `holdersChanged` when any of that
changes. `battery` prints them, and the [bar's battery](#the-battery-on-the-bar) ends
its tooltip with them; both phrase each as `describe` in
[base/power.h](../user-include/base/power.h) does. The log records each hold as it is
taken.

The Audio service holds the machine while it plays anything but silence, naming the
programs playing in its reason; see [audio.md](audio.md#keeping-the-machine-awake). The SSH server
holds it so that other computers can log in, and while a session is used
([ssh.md](ssh.md#staying-awake)).

A program with a hold in effect, a machine hold or a display hold while it shows a
window, is given the visible [band](../kernel/memory/memory.md#process-bands) through
`processSetBand` with the `rank-processes` system right, so the kernel takes memory
from it after the programs a person is not using. Power takes the band back when the
program's last hold in effect ends.

Holds last only as long as the service. If Power ends, every holder's end sees
`kSignalPeerClosed`, the compositor drops the display's holders with Power's
connection, and the restarted service has none; it does not take them again for the
holders.

The suite's `usePowerHolds` ([apps/testsuite/holds.cpp](../apps/testsuite/holds.cpp))
checks the listing, the refusals, the limit, release on closing, and a display hold
following a window it opens and closes. `useIdleSleep` checks that a hold keeps the
x86-64 machine from sleeping when idle; see [Testing](#testing).

## Batteries and the AC adapter

`status` returns what the `Acpi` service decoded, and `watch` forwards its
`batteryChanged` events. The service also offers the two alone, as `power.status`
([`PowerStatus`](power/power.capnp)), for a program that only reads them:
`desktop::power::readStatus` in [base/power.h](../user-include/base/power.h) opens it,
and the `battery` command declares it rather than `power`. The fields and their units are documented in
[power/power.capnp](power/power.capnp) and filled in by
[acpi/battery.cpp](acpi/battery.cpp).

An empty battery list means the machine has no battery; it is not an error.
Neither QEMU machine has a battery, so battery decoding is not exercised under
QEMU (see [acpi/acpi.md](acpi/acpi.md) for how the suite checks it on hardware
that has one). A percentage of 255 means the firmware did not report the last
full charge, and **must be shown as no reading, not as empty**.

The firmware's events are followed from the service's first connection, which is
the Loader's at boot: the manifest's `"start": "boot"` starts the service then, so
the lid is acted on whether or not anything has opened it. Not before that
connection is accepted: contacting other services before then deadlocks with the
Loader, which is waiting in `connect` for this service. The batteries are polled
every 30 seconds for watchers from the first `watch` or the first connection to the
bar's battery.

### The battery on the bar

The service publishes the [bar item](../library/bar/README.md) `bar.battery`: the
first installed battery, read again after each of the service's events and poll.
It is absent on a machine without firmware to ask, and on one without an installed
battery. The icon is filled to the charge, with the percentage in its middle; while
the battery charges a bolt takes the percentage's place, and on mains power without
charging, a plug, whatever the charge. A battery whose last full charge the firmware
does not report is drawn without a fill or percentage; the bolt or plug can still
show its power state.

Its tooltip gives the charge and power state, the AC adapter's status, the reported
model and serial, the remaining, full and design capacities, the full capacity as a
percentage of the design's, the rate, the estimated time to full or remaining while
charging or discharging, and the voltage, and ends with the
[holds](#holding-the-machine-awake), one to a line. It is published again whenever they
change; a machine without a battery shows no item, and so no holds on the bar. Missing readings are left out or said to
be unknown; a rate in mA stays in mA when the voltage is unknown. Pressing the icon
does nothing.

A battery that is discharging and down to 5%, or that the firmware calls critical, gives the item a
[time-critical status](status.md#the-toast), "Connect power.", which ends once power is connected or the
battery is taken out. A reading that goes back up does not end it. [item.h](power/item.h) describes it, so the build machine tests it.

### Measuring power draw

On battery, `battery --sample SECONDS [--every SECONDS]` measures what the
machine draws, in watts, so a power change can be compared before and after.
Plain `battery` shows each battery's reading once, and then each
[hold](#holding-the-machine-awake) with how many minutes it has been held. Source:
[apps/power/battery.cpp](../apps/power/battery.cpp).

A sample reports three figures, all taken from the fuel gauge through `_BST`:

- **Mean rate**: the average of the present rate at each reading. The gauge
  keeps its own average behind that figure, so it trails a change by however
  long that average spans. Readings whose rate the firmware reports as unknown
  are left out, and the tool prints `unknown` for them.
- **Energy used**: the drop in remaining capacity over the whole sample, divided
  by its length. It counts what was actually used, but capacity changes in
  coarse steps, and the sample starts and ends partway through one.
- **Between steps**: the drop from the first fall in remaining capacity to the
  last, divided by the time between them. It counts only whole steps, so once a
  sample has seen several steps it is the most accurate of the three. Its error
  is about one reading interval at each end. Rises, which the gauge makes as
  small corrections, are not counted as steps.

On the HP EliteBook 745 G6, the firmware never reports a rate while
discharging: its `_BST` (`EC0.BTST` in the DSDT) computes one and then replaces
it with "unknown". Its steps are uneven: in three ten-minute samples taken on it
idle at the shell (2026-10-01), single steps ranged from 427 to 908 mWh, and the
draw computed from one step to the next ranged from 12.7 to 16.1 W within one
sample. Ten minutes gives three or four steps, which cannot tell apart two
configurations within about 15% of each other; sample for thirty minutes or
more to compare.

Figures in mAh are converted with `_BST`'s present voltage. A battery that
reports neither mWh nor a voltage cannot be measured. With the AC adapter
online, the batteries are not supplying the machine and the figures do not
measure draw; the tool says so.

The tool's own wakeups, one every `--every` seconds, are part of what it
measures. For comparing idle draw, let the machine settle, keep the screen and
brightness the same between runs, and sample for thirty minutes or more.

#### The processor's own count

`battery --package [--sample SECONDS] [--every SECONDS]` reads the processor's
[energy counters](../kernel/energy.md) through Stats instead of the fuel gauge.
Each line is the package's power over one interval (default one second), and
beside it each other part the processor counts: its cores together, and on
Intel's processors that count them, its GPU, the memory and the platform. The
sample ends with the package's energy and mean power over the whole period,
each other part's mean, and each core's where they are counted one by one.
Without `--sample` it reads one interval. It works on AC as well, since it does
not watch the battery.

The counters resolve a change within a second, but the package covers only the
processor: not the display, Wi-Fi, storage or the rest of the board, which the
fuel gauge's figures include. Intel's platform figure is the exception, the
whole machine as its power supply sees it, where the firmware has set it up.
Use them to compare what a change does to the processor, and the gauge for what
it does to battery life. Processors without the counters, which includes every
virtual machine here, are reported and the tool exits with status 1.

## The processors' preference

`system.power.performance` says how the processors trade speed for battery life:
`performance`, `balanced` (the default) or `efficiency`. The service gives the
kernel the matching preference with `systemPerformancePreference`, which needs
the `processor-power` right its manifest holds, at its first connection, after
every firmware event, since the AC adapter may be what changed, and whenever the
setting changes, logging each change at info. Balanced is
`kBalancedPerformance` plugged in and `kBalancedEfficiency` on battery, counting
as on battery only when an adapter says it is offline, as the idle timeouts do.

On a processor that chooses its own frequency (Intel's HWP) the preference steers
that choice; where the kernel chooses from `_PSS`, only `performance` changes
anything, keeping every processor at its fastest allowed state. On a machine with
two kinds of processor, `efficiency` also keeps a busy thread on an efficient core
rather than moving it to a performance core
([kernel/scheduling.md](../kernel/scheduling.md#busy-threads)). Threads drawing
on screen run fast whatever the setting. See
[kernel/performance.md](../kernel/performance.md#hardware-controlled-performance).

## Authority

Several grants are involved, and none can be claimed by the caller.

- `systemPower` and `systemSuspend` need `SystemRights::kPowerOff`, spelled
  `power` in a manifest. [power/power.json](power/power.json) requests it, and
  [acpi/acpi.json](acpi/acpi.json) for `systemSuspend`, which it calls from
  ACPICA's last step before the sleep.
- `Loader.endPrograms` needs the scope `loader:end`, and
  `DeviceRegistry.prepareToStop` and `suspend` need `devices:suspend`. Power's
  manifest declares both. The scopes come from the manifest of the session the
  connection was opened from, which the Loader created with the process, so
  nothing in a message can forge them. A program merely named `Power`
  outside `/Desktop/Services` does not have Power's declaration, so it has the
  scopes only if its launcher does, and full access gives none.
- Opening `power` at all needs `power` in the opener's `uses`: the Shell,
  LockScreen, Setup, `shutdown` and `sysinstall` declare it. Any of them can stop or suspend the
  machine; the service does not distinguish between its callers. Opening
  `power.status` needs `power.status`, and stops nothing: it reads the batteries,
  the AC adapter, the stage and the holds, and watches for their changes.
- Opening `power.hold` needs `power.hold`, which a bundle may declare
  ([what a bundle may use](../library/loader.md#what-a-bundle-may-use)). It holds the
  machine or the screen awake, and does nothing else. Every hold is listed under its
  program's name, which is how a person finds a program holding more than it should.

See [Declared use](../library/loader.md#declared-use).

## Requesting a stop

The shell command is `shutdown [-r|--reboot] [-h|--halt] [-s|--sleep
[-f|--force]] [reason...]`. The reason is free text and is logged before anything
is ended, so the log shows why the machine stopped. `-s` suspends instead and
returns once the machine is awake; `-f` suspends past a driver that cannot bring
its device back, as `suspend`'s `force` does. The source is
[apps/power/shutdown.cpp](../apps/power/shutdown.cpp). `desktop::power` in [base/power.h](../user-include/base/power.h)
is a synchronous client for code that is not written as coroutines.

## Testing

```sh
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --power restart
tools/run.py test aarch64 --headless --trace=app
```

The `app` trace includes `Power.closeWindows`, `Power.saveGuests`, `Power.endPrograms`,
`Power.flushVolumes` and `Power.prepareDevices` through the last completed stage. The Power service
flushes its trace buffer before requesting the final power action.

A headless test run shuts the machine down by default. The suite prints
`POWER-STOP requested` before printing that the tests passed, which tells
`tools/run.py` to keep waiting after the suite finishes. The harness then waits
for QEMU's QMP event and checks its `reason`. With `-no-reboot`, a guest reset
arrives as `SHUTDOWN` with `reason: guest-reset` instead of `RESET`, so the
harness matches on the reason, not the event name.

On the PC, a run that restarts the machine does not end there: the harness boots
it again in the same QEMU, keeping its memory, with only the suite's `previous
log` test, which checks that the first boot's last line came across (see
[the kept log](../kernel/boot.md#the-kept-log)), and that boot powers off.

The stop cannot be an ordinary test case, since the process making the assertion
would no longer exist, so it is checked from outside the machine. `--power none`
has the suite start a shell instead, for when you want to use the machine
afterwards.

The suite suspends four times on x86-64 under the harness, which it knows by the
`USBTEST` fixture. `watchAcpiPowerButton` has the harness press the power button
and waits for Power's suspend to finish: `resumed`, or on the hardware device set
the refusal described below. `useSuspend`
([apps/testsuite/suspend.cpp](../apps/testsuite/suspend.cpp)) then suspends
through `suspend` and prints `SUSPEND requested` first, which makes sure the
harness is connected to QMP. From then on the harness answers every `SUSPEND`
event from QEMU by waiting a second and sending `system_wakeup`. `useIdleSleep`
holds the machine awake, sets `system.power.sleepOnAC` to six seconds, which a QEMU
machine uses since it has no AC adapter, checks that nothing sleeps for twice that,
releases the hold, waits for the suspend the Power service then starts, and puts the
setting back; then does the same with the session locked and
`system.power.idleWhileLocked`. QEMU resets every device on
waking, so every driver's resume runs. After waking the test checks that the
monotonic clock did not count the sleep and the realtime clock did, and writes,
syncs and reads back a file on the data volume, and every test after it runs on
the woken machine. On the hardware device set the display is the firmware
framebuffer, which refuses, so the test forces the suspend there and only there.
On aarch64 it checks that the call answers `kNoCall`.

`--command-line sleep=idle` has all four suspend to idle instead. QEMU raises
no event for a guest that only waits, so the harness answers each `FREEZE entered`
line the kernel of a test build prints by waiting a second and pressing the power
button, which the firmware reports through the SCI. Nothing resets on waking from
that but a function PciBus put in D3hot
([drivers/README.md](../drivers/README.md#suspending-to-idle)), so most drivers'
resume paths run without their devices having lost anything, and the firmware
framebuffer accepts it, so nothing is forced. `watchAcpiPowerButton` needs the USB
tests before it, whose markers the harness answers first, so `--tests` can name only
the other two, and `useNamespace`, which finds the volume they write to:

```sh
tools/run.py test x86_64 --headless --tests useNamespace,useSuspend,useIdleSleep --command-line sleep=idle
```

Changes here must pass on both architectures, both device sets, and both
`--power off` and `--power restart`; a change to suspending to idle, with
`sleep=idle` as well.
