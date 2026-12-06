# Intel audio and the XPS 13's speakers

[IntelAudio](intelaudio.cpp) plays to the built-in speakers of the Dell XPS 13 DX13260
([proposal](../xps13-proposal.md#sound)): Wildcat Lake's audio controller `8086:4d28`, a
Cirrus Logic CS42L43 codec on SoundWire link 2, and two Cirrus Logic CS35L56 amplifiers on
the codec's SPI controller. It publishes `audio-output` and implements
[AudioOutput](../audio.capnp) under the [PCM playback contract](../audio.md#shared-pcm-buffers):
stereo signed 16-bit PCM at 48 kHz, 128 to 1024 frames a period, eight buffers. Its one
[output](../audio.md#outputs), `speakers`, is named `Speakers`, is the device's own, and
has an identity naming the controller.

Everything here was built on 2026-12-05 and 06. The laptop has run the link's power-up, the
bus's start, the codec's numbering and its MCU's boot, with a build whose bus polled its
commands and took no interrupts; the rest is untried there. QEMU has none of these devices;
only the parsing of the amplifiers' files is tested, on the build machine, by
`meson test 'Cirrus DSP files'` against the files the driver ships.

Linux's Cirrus Logic drivers (`cs_dsp`, `cs35l56`, `cs-amp-lib`, `cs42l43` and its SPI
controller) are GPL-only, so the code here was written from their register layouts and
sequences and from the laptop's captures, with none of their code. Linux's SOF,
SoundWire and multi-link code is GPL-2.0-only or BSD-3-Clause.

## Without the DSP

Linux plays through the controller's audio DSP, running Intel's SOF firmware with a
topology that routes a host stream to the SoundWire link. This driver leaves the DSP off,
as SOF's DSPless mode does: with the processing pipe off, which is how the controller comes
out of reset, each host stream is coupled to the link stream with the same tag. The
controller's first output stream carries tag 1, the multi-link capability's stream map
(`LOSIDV`) for the SoundWire link takes tag 1, and the link's `PCMSyCM` register for PDI 3
sends that tag's two channels to the manager's data port 3. So there is no DSP firmware,
topology or IPC, and phases A1 and A2 of the proposal are not needed for the speakers.
Nothing processes the samples on the way, and the DSP's memories and power states are
never touched.

Starting the controller follows SOF's `hda_dsp_ctrl_init_chip`: clock gating off across
the reset, the traffic class cleared, the reset, unsolicited responses accepted, stale
status cleared, no position buffer, and every link's stream map cleared. The driver then
finds the multi-link capability's SoundWire link: the alternate link whose extended
capability is SoundWire's, with a sublink per SoundWire link. Playback runs as
[HDA's](../hda.md) does, through [the same ring](../hda/ring.h), with the wall clock
guarding the position and a watchdog for a link that stops.

## What firmware describes

The speakers need more than ACPI describes, so the driver keeps a table of the machines
whose speakers it knows, by the controller's PCI subsystem: `1028:0e53` and `1028:0e54`,
whose amplifier files are filed under `10280e53` and whose codec is the SoundWire device
`SWD6`. It declines any other machine at binding.

From the ACPI namespace, under the controller's device as `Acpi.pciFunction` names it:

| Where | What |
|---|---|
| `IDA.SNDW.SWD6._ADR` | The codec's link (bits 48-51) and SoundWire ID (bits 0-47) |
| `IDA.SNDW`'s `mipi-sdw-link-N-subproperties` | `intel-sdw-ip-clock`, of which the manager's clock is half, and the link's activity control fields (`intel-sdw-doais` and the rest), with Linux's defaults where absent |
| `IDA.SNDW.SWD6.AF01._CRS` | The GPIO pins whose levels, low bit first, give the speaker ID, read through the [GPIO controller's driver](../intelgpio/intelgpio.cpp) |

The amplifiers' factory calibration is the UEFI variable `CirrusSmartAmpCalibrationData`
(vendor `02f9af02-7734-4233-b43d-93fe5aa35db3`), which the loader passes on
([services/acpi/acpi.md](../../services/acpi/acpi.md#firmware-variables)). The driver
declines the controller when any of these is missing, or when the manager's clock is not
19.2 or 38.4 MHz.

## Bringing the speakers up

Binding resets the controller and replies; a task of its own then brings the speakers up
while holding the controls: the link, the bus, the codec, the speaker ID and each
amplifier. The output is listed only once all of that has worked. A failure anywhere is
logged and leaves the device dead, with no output listed. Every byte of the amplifiers'
firmware crosses SoundWire as a command of its own, at most one a frame, so bringing them
up is estimated to take about four seconds; the driver logs how long it took.

## SoundWire

The link is powered up as Linux's `intel_ace2x.c` does: its sublink's power, the crystal
as its clock, the 4 kHz period the links synchronize on, and its activity control. The
[manager](soundwire.cpp) is Cadence's, run as Linux runs it: as one of several managers
whose bank switches go out at the links' hardware sync (`LSYNC`), where the multi-link
capability says the links have one. Frames are 50 rows of 8 columns at 48 kHz, so one
command goes out a frame; commands go in batches of eight, after the page writes each needs
for registers from `0x8000`.

**Interrupts.** The manager interrupts through its link's `LCTL.INTEN`, which comes to the
controller's interrupt. The driver takes that as SOF does, with `INTCTL.GIE` off while it
takes the stream's and the link's sources, so that one raised meanwhile is signaled again.
A batch of commands completes on the manager's receive interrupt. Peripherals' changes of
status come through the manager's peripheral interrupt to a task of the bus's own, which
takes them as Linux's `cdns_update_slave_status_work` and `sdw_handle_slave_status` do:
one attaching unnumbered is given its number by its ID; one attaching under its number has
its bus clock and control port interrupts set up and its driver told; one that falls off
the bus is forgotten; and one that alerts has its control port's and data ports'
interrupts read, its own passed to its driver, and each cleared. 100 ms after the bus
starts, the task also looks at the peripherals' last pings for an attachment no interrupt
reported, as Linux does.

The codec is numbered 6, the first of the numbers Linux gives peripherals that may wake the
bus. As Linux's `new_peripheral_assigned` does, each number given goes into the link's
`LSDIID`, which maps a peripheral's wake to the controller's `STATESTS` bit of the same
number.

**Clock stop.** Three seconds after the amplifiers hibernate with no stream, Linux's
autosuspend delay for the manager, the bus stops its clock as Linux's runtime suspend does
for Intel's managers, whose quirk is a bus reset on the way back: peripheral interrupts
masked, wakes blocked at the manager, each peripheral told to prepare with its wake enabled
and waited for, the broadcast that stops the clock, the manager's interrupts off, the link
powered down, and the codec's bit set in `WAKEEN`. A stream, or the codec's wake, which
the controller's interrupt reports through `STATESTS`, brings the bus back: the link
powered, the manager set up again without a reset of its own, its clock restarted, and a
bus reset, after which the codec attaches unnumbered and is numbered again. Where the
clock does not stop, the link goes down all the same, and the manager is reset as the bus
comes back.

The speakers' stream runs from the manager's port 3 to the codec's port 6, 16-bit samples
of both channels in column 7 from row 1, set up in the bank not in use and switched to at
a stream synchronization point, as Linux's bus places a lone stream that fits in a column.
The codec's port says it has prepared with an alert, and its prepare status is read
afterwards in any case, as Linux reads it. Not done: other peripherals on the link, and more
than one stream.

## The codec

The [CS42L43](cs42l43.cpp) boots from its own MCU: the driver takes it through the boot
stages as Linux's `cs42l43` does, through a soft reset when the firmware asks for one,
then applies Linux's patch for its revision. It then routes SoundWire port 6 to its audio
serial port, which sends the amplifiers 16-bit stereo at 48 kHz in two slots, clocked from
its PLL; its own two amplifiers play what the CS35L56s send back on that port, as Linux
routes them (*inferred*: the laptop's tweeters).

**Interrupts and resets.** As it attaches, the driver enables the codec's interrupt to the
bus (`GEN_INT_MASK_1`) and its oscillator divider, which it needs before any read, as
Linux's drivers do, and reads `RELID`, which the revision patch sets: zero means the codec
reset, and it is booted again before it is next used, as Linux's runtime resume does. Once
it is set up, only its PLL's interrupts and its amplifiers' are unmasked. Each alert reads
those two registers, which clears them, and then the codec's interrupt to the bus. The
PLL's lock and the amplifiers' startup and shutdown are waited for through them, with the
registers read as well should no alert come in time; the PLL losing its lock and the
amplifiers' faults (short circuit, heat, supply, a clock stopping under them) are logged.
The MCU's boot stages and the SPI controller's status are polled, as Linux polls them.

Its SPI controller reaches the amplifiers: the left on chip select GPIO1, active low, and
the right on the controller's own chip select. Each transfer goes 16 bytes at a time
through the controller's data registers.

**Volume.** The codec's two amplifiers run at 0 dB (`0x80`), the limit Linux's machine
driver puts on them ("Setting CS42L43 Speaker volume limit to 128"), and the CS35L56s at
their 0 dB, below the +12 dB Linux allows. Neither changes: the
[Audio service](../../services/audio.md) attenuates.

## The amplifiers

The [CS35L56](cs35l56.cpp)s run Cirrus Logic's firmware in their HALO DSPs with a tuning
for the speaker ID and side; the [files](../../firmware/README.md#cirrus) are the newest
linux-firmware has for this laptop, and [cirrusdsp.cpp](cirrusdsp.cpp) parses them. The
amplifiers never play without their tuning and calibration. Each one's boot:

1. Waits for it to come out of reset, and checks it is a revision B2 CS35L56 that is not
   secured; a secured part, which would refuse the download, is declined.
2. Finds its calibration in the UEFI variable by the UID in its OTP. Without one it is
   declined.
3. Shuts the DSP down and downloads the firmware and the tuning, every time, even when the
   part already runs firmware, so it always runs exactly these files. The tuning's
   coefficients are placed by the algorithms the firmware reports.
4. Resets into them, checks the firmware is version 4.5.9, writes the calibration to the
   calibration algorithm's controls, and sets the serial port up to take its slot (0 for
   the left speaker, 1 for the right) and send back to the codec.

**Hibernation.** Between streams the amplifiers hibernate, as Linux's runtime suspend has them:
once bringing them up is done, and 300 ms after a stream stops, which is Linux's autosuspend
delay for them. Each waits for its firmware to go idle, marks its boot as seen, and lets the
firmware hibernate, after which nothing reaches it until it is woken. Waking it, as a stream
starts, follows Linux's sequence: two reads a millisecond apart to raise it, a wait for its
firmware, and the mailbox command that keeps it awake. An amplifier that reset or lost its
firmware while hibernating, which its boot-done status and its protection register tell, has its
firmware, tuning and calibration downloaded again.

## Suspending

Suspending takes the controls, stops playback where it is, as [HDA's](../README.md#suspend-and-resume)
does, hibernates the amplifiers, resets the manager and powers the link down; a link whose
clock stopped is down already, and only the codec's wake is taken away, as Linux's system
suspend does. Waking replies at once and, in a task of its own, brings the link and the bus
up again with a reset of the manager, checks the codec, booting it again only if it reset,
wakes the amplifiers, booting again any that lost their firmware, then configures the stream
again and starts it if it was playing. Submissions wait until then. A failure leaves the
device dead.

## Not done

Microphones, which are on the CS42L43; HDMI and DisplayPort audio (A6), through the
display's codec; and recovering in place after a failure.
