# Power

The `Power` service shuts down and restarts the machine. Callers ask it for a
stop instead of coordinating one themselves, because the steps span several
components, some of which exist on only one architecture: the compositor owns
the windows, the Loader holds the process handles, the namespace holds the mount
table, the firmware provides `\_S5_`, and the kernel provides PSCI.

## The sequence

[power.cpp](power/power.cpp) runs one sequence at a time. Each stage is reported
through `watch` as `stageChanged`.

| Stage | What happens |
|---|---|
| `closingWindows` | `Compositor.closeAll` sends every window the same advisory close request as its frame's close button. Clients may ignore it. |
| `endingPrograms` | `Loader.endPrograms(apps, grace = 5s)` waits for apps to exit, ends the rest, and waits for their memory to be freed. A caller that declares `readyToStop` does not consume the grace wait. |
| `flushing` | `logSync` has the Logger store the [kept log](output.md#kept-logs) so far on a boot that keeps it, then `Vfs.flush` writes every mounted volume to its device and waits for the device. |
| `preparingDevices` | `DeviceRegistry.prepareToStop` asks every bound device to get ready for the power going: an NVMe controller's shutdown notification, a SATA disk's cache flush and STANDBY IMMEDIATE, or a radio leaving its network and stopping. |
| `stopping` | `Acpi.powerOff` or `Acpi.reset` if there is firmware, then `systemPower` if that did not stop the machine. Each is preceded by another `prepareToStop`. |

**Only apps are ended.** The Loader waits for each app to exit or be terminated
before the volume flush. Services remain available because they provide the
file systems that the remaining processes are demand-paged from. They stop when
the machine does. If an app remains after the Loader's bounded termination
settle, Power logs the failure and continues to the flush; that case has no
guarantee that the app has stopped writing.

`Compositor.closeAll` sends an advisory close to every window. The Shell exits
when its panel receives that event, as other windowed apps do. The command-line
`shutdown` utility finishes its output before requesting the stop and sets
`readyToStop`; the test suite does the same after its tests finish. Power passes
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
  call replies, so the service waits a bounded time for the machine to stop.
  See [acpi/acpi.md](acpi/acpi.md).
- **`systemPower`**, on every machine. On the virt board this is PSCI
  `SYSTEM_OFF` and `SYSTEM_RESET`, and it is the only path, since aarch64 boards
  here have no ACPI. On a PC it is a reset sequence (port 0xcf9, the keyboard
  controller, then a triple fault) for when ACPI is unavailable; it cannot power
  a PC off.

**The PC reset sequence is untested.** The `Acpi` service handles reset on every
x86-64 machine we boot, so the kernel path is never reached. It was written from
the register documentation, like the Embedded Controller support in
[acpi/acpi.md](acpi/acpi.md). The aarch64 path runs on every headless test run.

## Batteries and the AC adapter

`status` returns what the `Acpi` service decoded, and `watch` forwards its
`batteryChanged` events. The fields and their units are documented in
[power/power.capnp](power/power.capnp) and filled in by
[acpi/battery.cpp](acpi/battery.cpp).

An empty battery list means the machine has no battery; it is not an error.
Neither QEMU machine has a battery, so battery decoding is not exercised under
QEMU (see [acpi/acpi.md](acpi/acpi.md) for how the suite checks it on hardware
that has one). A percentage of 255 means the firmware did not report the last
full charge, and **must be shown as no reading, not as empty**.

### Measuring power draw

On battery, `battery --sample SECONDS [--every SECONDS]` measures what the
machine draws, in watts, so a power change can be compared before and after.
Plain `battery` shows each battery's reading once. Source:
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

The firmware is only watched while something is waiting in `watch`, and watching
starts on the first such call rather than at startup. Contacting other services
before this one has accepted its first connection deadlocks with the Loader,
which is waiting in `connect` for this service.

## Authority

Two separate grants are involved, and neither can be claimed by the caller.

- `systemPower` needs `SystemRights::kPowerOff`, spelled `power` in a manifest.
  Only [power/power.json](power/power.json) requests it.
- `Loader.endPrograms` is refused unless the calling session provides a service
  and is the program named in the `power` service's declaration. The Loader
  created that session with the process, so nothing in the message can forge it,
  and a program launched under the name `Power` is refused.

**Any program can open `power` and shut the machine down.**
`ServiceRegistry.open` has no access policy. The session check above protects
the Loader's method, not this service. Fixing this needs a `requires` key in
manifests listing the services a program may open, checked in the Loader's
`connectTo`. That work touches every manifest and has not been done.

## Requesting a stop

The shell command is `shutdown [-r|--reboot] [-h|--halt] [reason...]`. The
reason is free text and is logged before anything is ended, so the log shows why
the machine stopped. `desktop::power` in [base/power.h](../user-include/base/power.h)
is a synchronous client for code that is not written as coroutines.

## Testing

```sh
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --power restart
tools/run.py test aarch64 --headless --trace=app
```

The `app` trace includes `Power.closeWindows`, `Power.endPrograms`,
`Power.flushVolumes` and `Power.prepareDevices` through the last completed stage. The Power service
flushes its trace buffer before requesting the final power action.

A headless test run shuts the machine down by default. The suite prints
`POWER-STOP requested` before printing that the tests passed, which tells
`tools/run.py` to keep waiting after the suite finishes. The harness then waits
for QEMU's QMP event and checks its `reason`. With `-no-reboot`, a guest reset
arrives as `SHUTDOWN` with `reason: guest-reset` instead of `RESET`, so the
harness matches on the reason, not the event name.

The stop cannot be an ordinary test case, since the process making the assertion
would no longer exist, so it is checked from outside the machine. `--power none`
has the suite start a shell instead, for when you want to use the machine
afterwards.

Changes here must pass on both architectures, both device sets, and both
`--power off` and `--power restart`.
