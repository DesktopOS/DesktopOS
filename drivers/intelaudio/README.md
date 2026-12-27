# Intel audio and the XPS 13's speakers, microphones and monitors

[IntelAudio](intelaudio.cpp) plays to the built-in speakers of the Dell XPS 13 DX13260 and to
monitors on its USB-C ports, and records from its microphones
([proposal](../xps13-proposal.md#sound)): Wildcat Lake's audio controller `8086:4d28` and
its audio DSP, a Cirrus Logic CS42L43 codec on SoundWire link 2, two Cirrus Logic
CS35L56 amplifiers on the codec's SPI controller, and the display engine's codec on the
controller's HD Audio link. It publishes `audio-output` and implements
[AudioOutput](../audio.capnp) under the [PCM playback contract](../audio.md#shared-pcm-buffers):
stereo signed 16-bit PCM at 48 kHz, in whole periods of 128 frames, eight buffers of 1,024. Its first
[output](../audio.md#outputs), `speakers`, is named `Speakers`, is the device's own, has
an identity naming the controller, and takes its volume itself ([Volume](#the-codec)). Each lit
monitor that takes sound is [another](#monitors). It
presents `audio-input` as well, whose one [input](../audio.md#recording), `microphones`, is named
`Microphone` and records the same format.

The laptop played through all of this on 2026-12-06: the DSP booted from its files, the
bus and its clock stop, the codec, the amplifiers' download and hibernation, and playing
again after idle and after suspend. QEMU has none of these devices, so the tests run on the
build machine, against the files the driver ships: `meson test 'Cirrus DSP files'` parses the amplifiers' files, and
`meson test 'SOF files'` parses the DSP's and checks the messages that build
[the speakers' path](#the-speakers-path), [the microphones'](#the-microphones-path) and
[the monitors'](#monitors). `meson test 'Intel display codec'` sets the display engine's codec up
against a model of it.

Linux's Cirrus Logic drivers (`cs_dsp`, `cs35l56`, `cs-amp-lib`, `cs42l43` and its SPI
controller) are GPL-only, so the code here was written from their register layouts and
sequences and from the laptop's captures, with none of their code. Linux's SOF,
SoundWire and multi-link code is GPL-2.0-only or BSD-3-Clause. ALSA's topology loader,
ASoC's PCM core and the HDA core are GPL-only: only the topology's file format, register
facts and the order of calls were taken from them.

## The controller

Starting the controller follows SOF's `hda_dsp_ctrl_init_chip`: clock gating off across
the reset, the traffic class cleared, the reset, unsolicited responses accepted, stale
status cleared, no position buffer, and every link's stream map cleared. The driver then
finds the multi-link capability's SoundWire link: the alternate link whose extended
capability is SoundWire's, with a sublink per SoundWire link. It finds the HD Audio link that
has the display engine's codec there too, and powers it down until a monitor plays. It also finds the processing
pipe and the software position in buffer capabilities, which it needs for the DSP, and
turns the processing pipe and its interrupt on, as `hda_dsp_probe` does. The DSP's
registers are PCI BAR 4.

## The DSP

Linux plays the speakers through the controller's audio DSP, running Intel's Sound Open
Firmware under IPC4 with a topology that routes a host stream through processing modules
to the SoundWire link, and so does this driver. The [files](../../firmware/README.md#sof)
are the ones Linux loads on the laptop: the base firmware `sof-wcl.ri`, the library
`sof-wcl-openmodules.ri` with the processing modules, loaded as library 1, the speakers'
topology `sof-sdca-1amp-id2.tplg`, the microphones', `sof-sdca-mic-id4.tplg`, and the monitors',
`sof-hdmi-pcm5-id5.tplg`. [soffiles.cpp](soffiles.cpp) reads the images'
extended manifests as `ipc4-loader.c` does: each module by its UUID, numbered by its index
with the library's number from bit 12, with its type, its instance limit and the cycles a
period it was measured at for given buffer sizes; and the topology's widgets, their
formats and controls, its routes and its back-end links. Binding reads them all and builds every
path. The microphones' topology missing or refused leaves the laptop without microphones, the
monitors' leaves them without sound, and any other file leaves the device dead.

**Booting.** [dsp.cpp](dsp.cpp) boots the DSP as Linux's `mtl.c`, `hda-loader.c` and
`ipc4-loader.c` do: the DSP subsystem powered, the ROM's handshake with core 0 (tried three
times), the firmware sent through the controller's first output stream as the code loader,
the firmware's ready notification, library 1 sent the same way, and the firmware's
configuration read once, which logs its version and says whether it keeps its context
across a boot from IMR. Powering down asks the firmware to save its context first (`SET_DX`
for core 0), so the next boot starts the copy kept in IMR. The library is sent again only
where the firmware neither keeps its whole context nor says, as it reports ready, that its
libraries came back. If the firmware did not save, or does not get ready from IMR, the DSP
boots from the files instead. The first boot from IMR is logged, with how long it took. The DSP boots as the speakers are brought up, after the bus starts, and
again as a stream needs it; it powers down once the SoundWire link has and no monitor plays, and
for suspend.

**Messages.** One message at a time goes through the IPC doorbell, with its payload in the
DSP's downlink mailbox; its reply, and the firmware's notifications, come through the
controller's interrupt. A reply that does not come within 500 ms fails the message, and a
refusal fails what sent it. A module's large configuration goes in chunks of the mailbox's
4 KB.

### The speakers' path

[pipelines.cpp](pipelines.cpp) builds the IPC4 messages for a path as Linux's
`ipc4-topology.c`, `ipc4-control.c` and `ipc4-pcm.c` lay them out, from the topology's host
copier for PCM 2 ("Speaker") along its routes to the ALH copier for the SoundWire link:

| Pipeline | Modules |
|---|---|
| 20 | host copier, gain, mixer input |
| 21 | mixer output, gain, IIR equalizer, FIR equalizer, dynamic range compressor, copier, ALH copier |

Each module takes the first input format that matches what comes to it, and gives its one
output format: the host's 16-bit stereo at 48 kHz becomes 32-bit inside the DSP, and the
ALH copier sends 24 valid bits of 32. Each module's cycles a period are the highest the
manifest measured for its buffer sizes, or 0 where it has none, as Linux sends for the
equalizers and the compressor. Each pipeline's pages, heap and stack are summed from its
modules as `sof_ipc4_update_resource_usage` counts them. Each module's controls are set
after it is initialized, its last control first: the gains at 0 dB, the compressor's switch
on, and the equalizers' and compressor's coefficients as the topology gives them. Linux's
default for the switch is off; the laptop's saved mixer state had it on, which is what the
laptop played with. The host copier takes the host stream by its tag, and the ALH copier
sends to link 2's PDI 3 (its ALH stream 40) through the link stream with tag 1, which its
DMA configuration names.

For the stream Linux played on the laptop, 32-bit stereo at 48 kHz, `meson test 'SOF files'`
checks every message's words and size against those Linux sent, and the payloads' words
against Linux's layouts with the cycles the laptop's log gives, except that the first
pipeline's pages are counted afresh where Linux's count kept an earlier stream's.

**The stream.** The controller's first output stream, with tag 1, is decoupled from its link
by the processing pipe, and carries the samples from memory to the DSP's host gateway. Its
link side, with tag 1 among the link's own tags, carries what the ALH gateway sends to the
SoundWire link, whose stream map (`LOSIDV`) takes tag 1 and whose `PCMSyCM` register for
PDI 3 takes that tag's two channels. Configuring programs the host side, resets the link
side and gives it its tag and format, then builds the pipelines. Starting enables the
SoundWire stream, runs the link side, takes the pipelines from the link's end to paused
and then running, and runs the host side. Stopping pauses the pipelines from the host's end,
stops the link side and the SoundWire stream and then the host side, resets the pipelines
together, unbinds the mixer's halves, which are in different pipelines, and deletes the
pipelines, which frees their modules; then it couples the stream again. Playback runs as
[HDA's](../hda.md) does, through [the same ring](../hda/playback.h), from the host side's DMA
position (`DPIB`), as SOF reads it, with the wall clock counting the wraps a late
observation misses and a watchdog for a stream that stops.

### The microphones' path

The microphones' topology runs from the ALH copier for the SoundWire link, `Capture-SmartMic`, to
the host copier for its PCM:

| Pipeline | Modules |
|---|---|
| 41 | ALH copier, IIR equalizer, copier |
| 40 | beamformer, dynamic range compressor, host copier |

It is built by the same code, and its pipelines' and modules' numbers follow the speakers', so
that both paths can be on the DSP at once. The ALH copier takes 24 valid bits of 32 from link 2's
PDI 2, and the host copier gives 16-bit stereo at 48 kHz. The equalizer keeps the topology's
coefficients, which cut what is below speech. The beamformer's and the compressor's switches are
off, Linux's defaults, so both pass on what comes to them. That the microphones' samples arrive on
PDI 2 is *inferred*: Linux numbers its SoundWire link's DAIs in the order it makes them, the
speakers' is its third, and the microphones' is made before it.

**The stream.** The controller's first input stream records, decoupled from its link as the
output stream is, with tag 1 among the input tags, and its link side takes tag 1 among the link's
own. `PCMSyCM` for PDI 2 takes that tag's two channels with its direction bit set, and `LOSIDV`,
which lists only tags that play, is left alone. Starting goes from the host's end, so that sound
comes in only once everything after it takes it: the host's pipeline paused and running, the host
side's DMA, the SoundWire stream, the link side's DMA, and the link's pipeline. Stopping goes the
other way, then resets, unbinds and deletes the pipelines. The controller's link to memory is kept
from sleeping (`L1SEN` off) while a recording runs, as SOF keeps it.

The samples are read as [HDA's](../hda.md#inputs) are, through
[the same accounting](../hda/recording.h). Every step of stopping is taken whether or not those
before it worked, and a recording that does not start, or that gives nothing for half a second,
ends by itself and leaves playback alone. A command the DSP or the link does not answer while
playback to the speakers starts still ends the device.

## Monitors

Sound for a monitor goes through the DSP to the HD Audio codec in the display engine
(`8086:2823`), which puts it in the picture's DisplayPort stream. [IntelGpu](../intelgpu/README.md#a-monitors-sound)
has the codec's power and knows which monitors are lit; it serves both as the `display-audio`
class ([displayaudio.capnp](../displayaudio.capnp)), which [monitors.cpp](monitors.cpp) follows for
as long as the device lasts, opening it again if the display's driver restarts.

**Outputs.** Each lit monitor whose EDID takes two channels of LPCM at 48 kHz is an output after
the speakers, `pin-` and its codec pin's node, of a display's kind, with the EDID's name and the
identity `display:` and its maker and product (`display:DEL-D070`), so it is the same output on
either port. It has no volume of its own.

**The path.** `sof-hdmi-pcm5-id5.tplg` has a path of the same form for each of three PCMs. The
driver takes PCM 5's, since one monitor plays at a time:

| Pipeline | Modules |
|---|---|
| 50 | host copier, gain, mixer input |
| 51 | mixer output, gain, DAI copier |

It is built by [the same code](#the-speakers-path), with the switches off as Linux has them until
told otherwise. The DAI copier's gateway is the HD Audio link's rather than ALH: it names the link
stream by its tag and sends 24 valid bits of 32.

**The stream.** Monitors have the controller's second output stream, with tag 2. A stream whose
link side has carried sound to one kind of link does not reach the other kind until the
controller is reset, so the speakers' stream is not used for both. A controller with one output
stream, or without the codec's link, has no monitors.

**The codec.** [displaycodec.cpp](displaycodec.cpp) sets it up as Linux's HDMI codec driver does.
Opening it asks the display's driver for its power and its wake signal, powers the link up, waits
for the codec to announce itself in `STATESTS`, takes the wake signal away, starts
[the command rings](../hda/commands.h), which HDA's driver uses too, and gives the link the
stream's tag. All the codec's pins and converters are then turned on through its vendor node, and
the pin for the monitor's port is given a converter, the stream in format `0x31` (48 kHz stereo, 24
bits in 32) and the audio InfoFrame. Lighting a monitor again empties what its pin was set to,
so each lighting, which the display's driver counts, has the pin set again while the session plays
on. Three seconds after the last stream to a monitor ends, the codec and its link power down
and the display's driver has its power back, since the display engine stays out of its deep
idle states while the codec is on.

**Failures.** A monitor that fails, by its codec, the DSP or its stream, leaves the speakers as
they are. The driver drops its sound at the rate it would have played, and lists the monitor no
more until it is lit again, so the [Audio service](../../services/audio.md#choosing-the-output)
moves on to another output. A step of stopping that fails is logged, and the rest are taken.

## What firmware describes

The speakers need more than ACPI describes, so the driver keeps a table of the machines
whose sound it knows, by the controller's PCI subsystem: `1028:0e53` and `1028:0e54`,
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
while holding the controls: the link, the bus, the codec, the DSP and the speakers' path,
the speaker ID and each amplifier. The output is listed only once all of that has worked. A failure anywhere is
logged and leaves the device dead, with no output listed. Every byte of the amplifiers'
firmware crosses SoundWire as a command of its own, at most one a frame: bringing them up
took the laptop 2.7 seconds at startup on 2026-12-06, about one of them for each amplifier.
The driver logs how long it took. The input is listed with the output, and needs nothing more
until it records.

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

**Clock stop.** Three seconds after the amplifiers hibernate with nothing recording, or a recording
stops with the amplifiers hibernating, Linux's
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

**Streams.** The speakers' stream runs from the manager's port 3 to the codec's port 6, 24-bit
samples of both channels in column 7 from row 1, where Linux's bus places a lone stream that fits
in a column. The microphones' runs from the codec's port 1 to the manager's port 2, the same way in
column 6. Each keeps its column whether or not the other runs, so neither starting nor stopping one
moves the other. A bank holds the setup of every port, so each change writes all the prepared
streams' ports to the bank not in use, and then switches to it at a stream synchronization point.
The codec's port says it has prepared with an alert, and its prepare status is read afterwards in
any case, as Linux reads it. Not done: other peripherals on the link.

## The codec

The [CS42L43](cs42l43.cpp) boots from its own MCU: the driver takes it through the boot
stages as Linux's `cs42l43` does, through a soft reset when the firmware asks for one,
then applies Linux's patch for its revision. It then routes SoundWire port 6 to its audio
serial port, which sends the amplifiers 16-bit stereo at 48 kHz in two slots, clocked from
its PLL; its own two amplifiers play what the CS35L56s send back on that port, as Linux
routes them (*inferred*: the laptop's tweeters).

**Microphones.** The laptop's two digital microphones are the codec's second pair, which decimators 3
and 4 take, through their high-pass filters, to the two channels of SoundWire port 1. The
decimators run at +31.5 dB, their highest and what Linux recorded with on the laptop, and only
while something records. They start muted and rise to their volume. The PLL and the mixer run while
either the serial port or the microphones need them.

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
driver puts on them ("Setting CS42L43 Speaker volume limit to 128"). The CS35L56s take the
[master volume](../../services/audio.md#master-volume): `speakers` lists that it takes one,
and `setVolume` sets both amplifiers' user volume, from 0 dB, the top of Linux's control for
it, down to −100 dB in quarter decibels. An amplifier takes a volume set while it hibernates
as it wakes. Linux's UCM for this laptop turns the speakers down with the same control and
leaves the codec's amplifiers at 0 dB, which play what the CS35L56s send back; that the
volume reaches them too is *inferred* from that.

The volume is applied after the DSP because the speakers' path ends in a dynamic range
compressor, which the topology sets to start at −30 dB, compress 10:1 above −10 dB, and add
13.7 dB to everything. Samples turned down before the DSP fall below where it compresses
and come out 13.7 dB louder, while full-scale samples come out about 4 dB down, so a volume
applied to them spans about 18 dB less than it says.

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
firmware, and the mailbox command that keeps it awake. The DSP's memories keep the firmware, its
tuning and its calibration through hibernation, and the other registers go back to their defaults,
which the boot-done status tells; those are then set again. Only an amplifier that lost its
firmware, which its protection register and firmware version tell, has its firmware, tuning and
calibration downloaded again.

## Suspending

Suspending takes the controls, stops recording and playback where they are, as
[HDA's](../README.md#suspend-and-resume) does, taking their paths down, closes the display's codec, hibernates the amplifiers, powers the DSP down with its context
saved, turns the processing pipe off, resets the manager and powers the link down; a link
whose clock stopped is down already, and only the codec's wake is taken away, as Linux's
system suspend does. Waking replies at once and, in a task of its own, brings the link and
the bus up again with a reset of the manager, checks the codec, booting it again only if it
reset, boots the DSP, from IMR where it can, wakes the amplifiers, booting again any that
lost their firmware, then configures the stream and builds the path again, and starts it if
it was playing, and then goes on recording if it was. Playing to a monitor goes on once the
display's driver is awake and gives the codec power, for which the driver waits up to two
seconds. Submissions wait until then. A failure leaves
the device dead, but one in the microphones' part only ends the recording, and one in the
monitor's only [drops its sound](#monitors).

## Not done

The speakers' topology's deep-buffer PCM, and volume through the DSP's gains; more than two
channels, other rates and compressed formats on monitors; and recovering in place after a failure.
