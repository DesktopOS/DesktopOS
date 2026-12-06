# Intel audio and the XPS 13's speakers

[IntelAudio](intelaudio.cpp) plays to the built-in speakers of the Dell XPS 13 DX13260
([proposal](../xps13-proposal.md#sound)): Wildcat Lake's audio controller `8086:4d28`, a
Cirrus Logic CS42L43 codec on SoundWire link 2, and two Cirrus Logic CS35L56 amplifiers on
the codec's SPI controller. It publishes `audio-output` and implements
[AudioOutput](../audio.capnp) under the [PCM playback contract](../audio.md#shared-pcm-buffers):
stereo signed 16-bit PCM at 48 kHz, 128 to 1024 frames a period, eight buffers. Its one
[output](../audio.md#outputs), `speakers`, is named `Speakers`, is the device's own, and
has an identity naming the controller.

Everything here was built on 2026-12-05 and is untried on the laptop. QEMU has none of
these devices; only the parsing of the amplifiers' files is tested, on the build machine,
by `meson test 'Cirrus DSP files'` against the files the driver ships.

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
[manager](soundwire.cpp) is Cadence's, and the driver runs it as the bus's only manager
with everything polled: commands, attachment and port preparation. Frames are 50 rows of
8 columns at 48 kHz, so one command goes out a frame; commands go in batches of eight,
after the page writes each needs for registers from `0x8000`. The codec is numbered 1 by
its ID.

The speakers' stream runs from the manager's port 3 to the codec's port 6, 16-bit
samples of both channels in column 7 from row 1, set up in the bank not in use and
switched to at a stream synchronization point, as Linux's bus places a lone stereo stream.
Not done: other peripherals on the link, peripherals' alerts, clock stop, and more than
one stream.

## The codec

The [CS42L43](cs42l43.cpp) boots from its own MCU: the driver takes it through the boot
stages as Linux's `cs42l43` does, through a soft reset when the firmware asks for one,
then applies Linux's patch for its revision. It then routes SoundWire port 6 to its audio
serial port, which sends the amplifiers 16-bit stereo at 48 kHz in two slots, clocked from
its PLL; its own two amplifiers play what the CS35L56s send back on that port, as Linux
routes them (*inferred*: the laptop's tweeters).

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
does, hibernates the amplifiers and powers the link down. Waking replies at once and, in a task
of its own, brings the link, the bus and the codec up again and wakes the amplifiers, booting
again any that lost their firmware, then configures the stream again and starts it if it was
playing. Submissions wait until then. A failure leaves the device dead.

## Not done

Microphones, which are on the CS42L43; HDMI and DisplayPort audio (A6), through the
display's codec; and recovering in place after a failure.
