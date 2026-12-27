# HDA sound

[Hda](hda/hda.cpp) publishes `audio-output` and implements [AudioOutput](audio.capnp), and
[AudioInput](audio.md#recording) for a codec with a microphone ([Inputs](#inputs)).
Applications use the [Audio service](../services/audio.md), including its mixing,
resampling, master volume, and per-stream gain. Buffer leases, exclusive connection
ownership, submission ordering, client rights, and pool revocation follow the
[PCM playback contract](audio.md#shared-pcm-buffers).

## Supported hardware and routing

The native target is the HP EliteBook 745 G6: AMD Ryzen HDA controller `1022:15e3`,
PCI subsystem `103c:8584`, Realtek ALC215 codec `10ec:0215`, codec subsystem
`103c:8585`; and its GPU's HDMI/DP audio controller `1002:15de`, whose AMD HDMI codec
`1002:aa01` plays to displays ([HDMI and DisplayPort](#hdmi-and-displayport)). The
AMD Audio Coprocessor is not claimed. The
[manifest](hda/hda.json) also admits QEMU's Intel HDA controller `8086:2668`
with its codecs for testing: `1af4:0012` plays, and `1af4:0022` and `1af4:0032` also
record.
Other codecs and ALC215 subsystem IDs are declined.

The driver queries function groups, widget capabilities, pin defaults, and
connection lists. It admits connected analog speaker, headphone, and line-output
pins with direct connections to stereo PCM DACs supporting 48 kHz and S16.
Mixer paths, selectors between pins and DACs, digital pins, and long-form or
range-encoded connection lists are unsupported.
For the laptop it requires speaker pin `0x14` feeding DAC `0x02`, and headphone
pin `0x21` feeding DAC `0x03`. Both converters receive stream tag 1 and the same
stereo channels. DAC amplifiers are set to their reported zero-dB offset, bounded
by their maximum gain; volume attenuation is owned by the Audio service.

The ALC215 initialization programs its headphone depop sequencer and restores
saved analog controls. Pins are powered, their connection selectors are set, and
EAPD-capable outputs enable their external amplifier. A headphone pin able to send
unsolicited responses is told to, tagged with the pin, and each one has the jack read
again; one that cannot is read every 100 ms, and so is every one with `jackpoll=1` on
the boot line. The laptop's headphone pin can. A detected headphone mutes the speaker
and enables the headphone pin; unplugging reverses that routing. ALC215 headphone activation includes the
amplifier's low-power transition and settling waits, so switching can take longer
than the polling interval. The hardware route remains independent of the master
volume and mute settings. Headset buttons, mute LEDs,
and in-place recovery after failure are not implemented. Suspend and resume are in
[the drivers' table](README.md#suspend-and-resume).

Once nothing has played or recorded for ten seconds, the analog codec's audio function group goes to
D3, as Linux's runtime power saving takes a codec down. On the ALC215 it first follows
Linux's `alc225_shutup`: the headset jack's pull-down on and, with headphones in, their
output muted and then their pin off, with its settling waits. Then each routed pin's
external amplifier and output go off. The jack is still read while the codec is down, so
the output's name follows it, and the codec is routed for it as it comes back up.
Configuring the next stream brings the group back to D0 and, as Linux's `alc_resume`
does, waits 150 ms against pops before setting the routes up again and routing for the
jack; the headphone depop sequence runs only at binding and waking, as Linux's
`alc225_init` has it. The first power-down is logged; later ones are at debug level. A
stream started after the codec went down therefore begins 150 ms later, more with
headphones in.

Binding and resuming reset the controller and wait up to 100 ms after the link leaves
reset for a codec to ask for an address, which the specification allows 521 µs but a
codec just given power again may take longer; discovery then runs on whichever codecs
asked.

## HDMI and DisplayPort

An AMD GPU's HDMI codec has no amplifiers or mixers to route through: each of its pins is
one of the display engine's audio endpoints, which the [GPU's driver](amdgpu/README.md#hdmi-audio)
tells about the display it lights there and enables. The driver takes each digital output
pin able to carry HDMI or DisplayPort that firmware's configuration does not mark
unconnected, with the converter it connects to, which on AMD's codec is the node before
it (the laptop's are pins `0x3`, `0x5`, `0x7` and `0x9`), and sets each up as Linux's
HDMI codec driver does: output enabled and unmuted, no downmix, and on the codec's
revision 3 or later channels mapped one at a time.

A pin's sense says whether a display is there and whether its description is valid. AMD's
codec has no ELD buffer; its vendor verbs give the endpoint's contents instead (Linux's
`atihdmi.c`): the display's short audio descriptor for LPCM, and on revision 3 its name and
the manufacturer and product its EDID gives. A pin plays to a display whose description is
valid and whose LPCM takes two channels at 48 kHz. Each pin's unsolicited responses are on,
tagged with the pin, and each one has every pin read again. Linux's driver learns of displays from the
GPU's driver instead, so until the codec has sent one, which only a display's change prompts,
its pins are also read every two seconds. Each change is logged with what found it (`at
discovery`, `polling` or `an unsolicited response`), and the first unsolicited response ends
the polling; `hdmipoll=0` on the boot line leaves it out. The controller takes unsolicited responses into its response ring only with
`GCTL`'s UNSOL bit, which the driver sets as Linux's `azx_init_chip` does, and interrupts for
them on a controller whose codec has a pin told to send them. The laptop's HDMI codec sends one
when a display comes or goes. A session sets up its pin's converter as
Linux prepares an HDMI stream: digital output on for PCM, two channels in the first two
slots and none in the rest, the audio InfoFrame's channel allocation for front left and
right, AMD's 180 ramp and no high bit rate, then the format and stream tag.

The GPU's controller has no snoop setting or traffic class to write (Linux's
`AZX_DCAPS_PRESET_ATI_HDMI`). The display engine marks its sample and buffer list fetches
no-snoop (`AZALIA_DATA_DMA_CONTROL` and `AZALIA_BDL_DMA_CONTROL`), but its commands and
responses snoop, and the IOMMU's pages force coherence (`kernel/iommu.md`), as Linux's do, so
the write-back cached ring plays; with `iommu=0` nothing forces it. It uses
the link position, as the analog controller does, and reports a position of the ring's whole
length as it wraps, which is the ring's start.

## Outputs

The analog codec lists one [output](audio.md#outputs), `analog`, named for where its
routing sends sound, `Speakers` or `Headphones`, or `Line out` for a codec with neither,
as QEMU's has; its identity names the controller. Its name changes as headphones come
and go, which moves the list's generation. The HDMI codec lists a display's output, named
`pin-5` and so on, for each pin that plays to one, named for the monitor (or `HDMI
display` where the codec gives no name), and whose identity, such as `display:DEL-D070`,
names the monitor by its EDID's manufacturer and product wherever it is plugged in. A
display that goes, or is put out or blanked, leaves the list; a session already playing to
its pin goes on, its samples going nowhere, until the [Audio
service](../services/audio.md#choosing-the-output) moves it.

## Inputs

The driver lists the analog codec's microphones and line inputs: each input pin that firmware's
configuration does not mark unconnected and that a converter able to record stereo S16 at
48 kHz reaches, directly or through mixers and selectors. It finds the way from each
converter's connection lists, long ones and ranges included, and logs it as it binds. The
laptop's codec has a built-in microphone at pin `0x12` and a headset's at `0x19`. A built-in
one is always listed, as `Microphone`. One behind a jack that can sense presence is listed, as
`Headset microphone` and ahead of the built-in one, while something is plugged in; the jack
announces changes or is polled as the headphones' is.

Starting a recording powers the codec up if it was down, then opens the way: each selector
set, each amplifier on it at 0 dB, a mixer's other inputs muted, and the pin's input on, with
bias for a microphone. The pin's own amplifier boosts a built-in microphone by 10 dB and one
behind a jack by 20 dB, or as near as its steps allow. The converter takes stream tag 2.
Stopping releases the converter and turns the pin off.

A recording runs on the controller's first input stream, through a second ring like
[playback's](#playback-memory-and-completion) of 16 periods, whose places the driver reads as
the link position passes them. AMD's controllers report a position up to 32 frames ahead of
what they have written to memory (Linux's `AMD_FIFO_SIZE`), so a period counts as complete
once the link is that far past it, on every controller. A driver held up for as long as the
ring loses periods, which the recording's `position` accounts for.

## Playback memory and completion

`info` reports 48,000 Hz, a period of 128 frames and eight buffers of 1,024. `configure`
allocates a new 32 KB ordinary pageset, split into
eight page-aligned producer ranges, and configures a private cyclic DMA
ring of 64 KB, 341 ms of stereo S16, in 16 descriptors.
The producer pool is not device memory. Only the driver's private 256 KB
allocation is DMA-addressable; it contains the [command rings](hda/commands.h) (CORB and RIRB),
the buffer descriptor lists, and PCM storage. The driver uses a read-only mapping
of the producer pool and copies each submission into private PCM storage.
RPC messages contain handles and metadata, never samples.

HDA's last-valid-descriptor index and cyclic length remain fixed while RUN is set.
The [playback ring](hda/playback.h) counts its memory in periods of 128 frames, a submission taking
as many as it fills, in
arrival order. Prebuffered samples start at period zero. Running submissions are
placed past the period the link is in and those the stream's FIFO can have read ahead of it, one at
least and four at most, which is the `reserveFrames` that `configure` answers. Consumed periods
are cleared to silence, so starvation cannot replay old audio. A driver held up for
longer than the ring is the exception: the DMA wraps onto periods not yet cleared.
Each submission completes after the link position crosses its end. The lease is held
until completion even though its samples have already been copied.
`latencyFrames` estimates the remaining frames through the last scheduled period;
it excludes codec and analog amplifier delay and is not an audible fence. `lateFrames` is the
periods of silence between a submission placed that way and the last one.

While the stream runs, each descriptor's completion interrupt and a timer both collect link
positions. The timer is set for when the next submission is due to end, and for 25 ms at the
longest, and does not run when nothing is playing. The link position is modulo the ring, so an observation
late enough can miss whole wraps. Each observation also reads the 24 MHz HDA wall
clock, and where the gap since the last one reaches half the ring's duration, the
ring takes the movement nearest what the clock measured, completes every period it
passed, and logs a warning. A link position past the ring's end, FIFO or descriptor
error, interrupt/timer failure, or 500 ms without period progress fails the device.

`stop` clears RUN, waits for its acknowledgement, clears converter stream tags,
cancels unconsumed submissions, revokes producer pages, and releases the owner.
Disconnect schedules the same cleanup. Await canceled submissions before
reconfiguring; their slots stay busy until the handlers finish. Failed devices
cancel outstanding and future work, disable controller interrupts and PCI bus
mastering, and retain private DMA and MMIO mappings for their process lifetime.

## Controller setup and diagnostics

The driver maps BAR0 and any MSI-X table BAR through Device Manager, allocates
one message interrupt, and uses the shared [PCI helper](../library/pci/pci.cpp)
to program MSI/MSI-X. AMD DMA snooping is enabled before using write-back cached
rings. Command rings use their largest advertised size. Codec verbs are
serialized with stream controls and routing; replies are polled with a 100 ms
deadline. Controller and stream register transitions also have 100 ms deadlines.
A verb timeout logs the codec address, node, operation, payload, and ring pointers.
Successful discovery logs output routes, codec/subsystem IDs, and amplifier gain;
routing changes and playback failures are logged at info/error respectively.

Invalid rates, buffer IDs, tokens, and frame counts return `kInvalid`;
wrong ownership, pool exhaustion, or invalid playback state returns `kNotReady`.
A valid lease is consumed even by an invalid-frame submission. Failed device work
and unconsumed stopped submissions return `kCanceled`. Pool construction errors
return their native code and fail the device. Other configuration failures return
`kUnexpected` and fail the device. Prebuffering has no playback deadline.

The controller layout and verb encoding follow the
[Intel High Definition Audio specification](https://www.intel.com/content/dam/www/public/us/en/documents/product-specifications/high-definition-audio-specification.pdf).
The ALC215 vendor coefficient sequence is checked against Linux's
[Realtek codec initialization](https://github.com/torvalds/linux/blob/master/sound/hda/codecs/realtek/alc269.c)
(`alc285_hp_init` and `alc225_init`); AMD snooping and playback position handling
are checked against the [HDA controller implementation](https://github.com/torvalds/linux/blob/master/sound/hda/controllers/intel.c),
and the HDMI codec's verbs against its [AMD codec driver](https://github.com/torvalds/linux/blob/master/sound/hda/codecs/hdmi/atihdmi.c)
and [HDMI codec driver](https://github.com/torvalds/linux/blob/master/sound/hda/codecs/hdmi/hdmi.c).

## Validation and trying the laptop

Native ring accounting tests run with:

```sh
meson test -C build/x86_64 'HDA stream rings' --print-errorlogs
```

The native ring test and the full headless x86_64 HDA and aarch64 Virtio audio
suites passed on 2026-10-02 with the commands in this section and
[the Audio service tests](../services/audio.md#trying-and-testing-playback). Both guest suites
finished by powering off.

The emulator exercises the controller, codec discovery, DMA, and the common audio
contract; it does not emulate the ALC215's vendor coefficients or laptop amplifier, or
any HDMI codec, so the GPU's HDMI audio can be tried only on the laptop.

```sh
tools/run.py test x86_64 --headless --audio none --audio-device hda
```

On the laptop, boot the x86_64 production build, open Terminal, and run
`sound-tone 5`. Check the speakers, then headphones, then unplug the headphones
while a tone is playing. With a monitor that takes sound on the HDMI port, the volume's
popup offers it below Mute; choose it and run `sound-tone 5` again, then unplug the
monitor while a tone is playing, which moves the tone to the speakers. The log says which
pin plays to which monitor (`pin 0x5 plays to LG TV SSCR2`); an LG TV played this way on
2026-11-17 ([HDMI audio](amdgpu/README.md#hdmi-audio)). [Sound devices](audio.md#trying-sound) describes the
same diagnostic and emulator backends. Emulator success alone does not establish
audible laptop playback or jack switching. On the laptop, a suspend to RAM on
2026-10-08 woke with HDA playing (see [Suspend and resume](README.md#suspend-and-resume)).
