# Sound devices

`VirtioSound`, [Hda](hda.md), [IntelAudio](intelaudio/README.md),
[UsbAudio](usbaudio.md) and [AppleSound](#a-macs-sound) publish an `audio-output` device through
Device Manager, and the [Bluetooth driver](bluetooth.md#audio-devices) one for each audio device it
is paired with. The [Audio service](../services/audio.md) opens that class through `DeviceRegistry` and speaks [AudioOutput](audio.capnp);
applications submit PCM through the service. A device that records is an `audio-input` one as
well ([Recording](#recording)).
The sections below describe VirtioSound; [HDA](hda.md) and
[IntelAudio](intelaudio/README.md) describe their native controllers, routing, and DMA
differences, and [UsbAudio](usbaudio.md), which copies samples from the pool into packets
([output.h](audio/output.h)), its devices, as AppleSound does. All use the buffer lease and exclusive
connection ownership rules below.

The [VirtioSound driver](virtiosound/virtiosound.cpp) supports modern virtio sound over MMIO
and PCI, using the common [virtio transport and split queues](../library/virtio).
It selects the first output stream supporting stereo signed 16-bit little-endian
PCM and at least one recognized sample rate, and the first such input stream if there is
one. Other streams are not exposed.

## Shared PCM buffers

`info` reports supported sample rates, `periodFrames`, `bufferFrames` and `buffers`. A submission
is any whole number of periods up to a buffer's frames, and each may be of another length than the
last, so a producer chooses as it goes how much to queue. VirtioSound's period is one frame, and it
has eight buffers of 1,024 frames. A frame is four bytes: left then right, each a signed 16-bit
little-endian sample. PCM stays in a shared pageset; RPC carries handles once at
configuration and buffer metadata during playback. The driver does not map or
copy PCM: virtio descriptors point directly at the producer's shared storage.

`configure(sampleRate, output)` claims exclusive ownership for its connection,
sends SET_PARAMS followed by PREPARE, and returns `pages`, whose size the pageset
reports. Choose a rate from `info` and one of the
[outputs](#outputs) by its identifier, or none for the device's first. Map the returned
pageset once with read/write permissions and write-back caching. Each configuration has a
separate 32 KB allocation, one run of device addresses, containing eight page-aligned
PCM ranges.
Queue rings, transfer headers, and device-written completion status remain in the
private DMA allocation and are never exposed to the producer.

The producer owns a writable range only while holding its lease:

| Operation | Ownership |
|---|---|
| `acquire()` | Grants a free buffer's ID, fresh lease token, byte offset, and capacity in frames. |
| Fill the range | Initialize what is to be submitted through the shared mapping. |
| `submit(buffer, lease, frames)` | Consumes the lease and queues the buffer's first `frames` frames. Do not touch that range while the call is outstanding. |
| Submission completion | Device consumption makes the buffer available for another acquisition. The old lease token remains invalid. |
| `discard(buffer, lease)` | Returns an unsubmitted lease without queuing PCM. |

Lease tokens do not repeat during the bound device's lifetime, including across
configurations. An old, duplicate, or discarded token cannot submit or discard a
later lease on the same buffer ID. Clients must use the returned offset and capacity,
not infer the layout from buffer IDs. Publish sample writes before submitting;
the [Audio service](../services/audio/audio.cpp) uses a release fence. The virtqueue's
publication fence precedes device access. This relies on DMA being coherent, as it
is on the supported QEMU machines.

Prebuffer several submissions before calling `start`, without awaiting their
consumption replies. Calls on a connection are delivered in order; awaiting
consumption before START would leave playback waiting. After START, maintain
several outstanding submissions and acquire replacement buffers as completions
arrive. While the device plays, a submission follows the last one without a gap if it comes with at
least `reserveFrames`, which `configure` answers, still to be played. VirtioSound's is 10 ms, as often
as QEMU takes more. `latencyFrames` is the device's reported remaining latency in stereo frames,
and `configure`'s what it adds to whatever is queued, as Bluetooth headphones do;
consumption is not a guarantee that sound has reached the host speakers. `lateFrames` is how much
silence the device played before a submission because it came too late to follow the last one, which
the Audio service [counts](../services/audio.md#interruptions). VirtioSound always answers 0: its
device does not say.

`stop` sends STOP when running, then RELEASE, cancels pending playback and outstanding
writable leases, revokes the shared pageset, and relinquishes ownership. All old
handles and mappings become unusable. Unmap without touching samples after stopping;
configure and map a new pool for another session. Await canceled submissions before
immediately reconfiguring: their private transfer slots remain reserved until
the handlers finish. Closing the owning connection
schedules the same cleanup. RELEASE must return every outstanding PCM descriptor;
the driver drains and verifies that fence, resetting on failure before retiring
payload memory. Reset also stops device access before revocation.

Only the owner can acquire, submit, discard, start, or stop. Another connection can
query `info`. Controls are serialized; a submitted buffer remains reserved until
its completion is handled. The pool's writable leases and outstanding submissions
together are bounded by `buffers`. A raw client still has a writable mapping
while a range is queued: lease ownership is a protocol obligation, as with window
buffers, rather than per-submission page protection. Writing then can corrupt its
own playback. Clients receive read/write, observe, duplicate, and transfer rights;
they cannot resize, allocate, execute, or revoke the pageset.

## Outputs

`outputs(since)` lists where the device can play now, in the order it prefers, and
follows changes: generations start at 1 and move whenever the list changes, 0 reads at
once, and the generation last answered waits for a change, one wait to a connection.
Each output has an `identifier` that `configure` takes, a `name` a person knows it by,
an `identity` that names it across restarts so a choice of it can be remembered, and
whether it is the device's own, a display's, a Bluetooth device's or a USB one's. VirtioSound lists one output, `Speakers`,
the stream it selected, whose identity names the device; [HDA](hda.md#outputs) lists its
analog codec's one output or a display's for each monitor that takes audio; IntelAudio
lists the XPS 13's `Speakers` once its amplifiers are up, and then
[each monitor that takes audio](intelaudio/README.md#monitors); the Bluetooth driver lists
headphones while they are connected; and UsbAudio lists
[what a USB device plays through](usbaudio.md#what-a-device-becomes). The
[Audio service](../services/audio.md#choosing-the-output) follows every device's list.

An output whose `volume` is true takes its volume itself, after the device's own
processing, where samples turned down beforehand would change what that processing
does. `setVolume(decibels)` sets the volume of the output the caller's session plays
through: 0 is its loudest, above 0 is 0, below its range is its quietest, and NaN
returns `kInvalid`. Only the session's owner may set it. The output keeps it across
sessions until it is set again, and plays at 0 dB until it first is. IntelAudio lists
such an output ([its volume](intelaudio/README.md#the-codec)). So does the Bluetooth
driver for headphones that keep a volume, which play at that until it is set, and
`volume(since)` gives it and follows changes made on them
([its volume](bluetooth.md#buttons-and-volume)).

## Errors and device lifetime

Pool exhaustion, an already configured stream, wrong owner, invalid start/stop
state, or a second wait for outputs returns `kNotReady`. An output the device does not
list returns `kNotFound` from `configure`. Invalid rates, buffer IDs, frame counts,
or lease tokens return `kInvalid`. Once `submit` identifies a valid lease belonging
to its caller, it consumes that lease even if the frame count is invalid or queuing
fails. Acquire again after any submission result; never retry with the old token.
A request with the wrong owner, buffer ID, or token cannot consume another lease.
Allocation and handle duplication failures return their native error codes. The
lease counter exhausting its 64-bit range returns `kUnexpected` from `acquire`.

Virtio BAD_MSG maps to `kInvalid`, NOT_SUPP to `kNoCall`, and IO_ERR or an unknown
status to `kUnexpected`. Submissions whose buffers remain owned by the device when
stop begins return `kCanceled`. A detached, reset, or failed device returns
`kCanceled` for new work. A control command has a two-second deadline; outstanding
PCM has a five-second deadline while running, checked by a 100 ms timer.
Prebuffering and unsubmitted writable leases have no playback deadline. Interrupt
failures, configuration changes, and stalled devices reset the device, revoke
shared PCM, and cancel outstanding calls. Private device mappings are retained for
the driver's process lifetime. Reset uses the transport's synchronous wait for
reset acknowledgement.

Revocation removes client access, and the driver then unmaps the allocation from
the device, while retained client handles can keep the revoked allocation alive
until those handles close. A later session receives a new allocation and cannot
alias the old one. Close retired pageset handles promptly. The driver allocates the
PCM pool through its device handle (see [Devices](README.md#devices)); producers
receive neither the handle nor device addresses.

The driver configures all four queues. It keeps event buffers posted but does not
negotiate virtio's optional shared-memory transport features or stream events,
select jacks, expose channel maps, or recover a failed device in place.
Shared guest pagesets are independent of those optional virtio features: ordinary
TX descriptors already address the shared PCM allocation.
The wire structures follow [Virtio 1.2, section 5.14](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html).

## Recording

A driver that also records presents `audio-input` beside its `audio-output`, over the one
device, so a program may be given either without the other. It serves
[AudioInput](audio.capnp), whose connections, session and memory
[one implementation](audio/input.h) has for every driver: a driver lists its inputs, starts and
stops them, and hands over each period as it arrives.

`inputs(since)` lists what the device can record from now, in the order it prefers, as
`outputs` does for playback. `start` records one of them for its connection, one session to a
device, and answers a pageset the caller may only read: eight places of one period each. The
driver copies each finished period out of its private DMA memory into a place, so a caller
never sees memory the device writes. `next` waits for the oldest period not yet read and gives
back the place read before it. A caller seven periods late loses the oldest ones, and never
the one it is reading; `position` counts every frame recorded, so a gap in it is what was
lost. `stop` ends the session, and closing the connection does too.

Recording and playback run side by side and stop separately: a recording that fails, or gives
nothing for half a second, or two seconds on virtio, ends with `kTimedOut` and leaves
playback alone. A suspend holds a recording where it is, and it goes on after waking.

VirtioSound lists one input, `Microphone`, and gives the device eight buffers of a period each
in its private memory. [HDA](hda.md#inputs) lists its analog codec's microphones, and IntelAudio
[the XPS 13's](intelaudio/README.md#the-microphones-path) as one input, `Microphone`. The Bluetooth
driver lists [a headset's](bluetooth.md#a-headsets-microphone) under the headset's name while it is
connected, and says it is Bluetooth's, since recording from it changes how the headset sounds. Its
recording ends when the computer sleeps, as its connection does. UsbAudio lists what a USB device
records, and says whether it is a headset's. AppleSound lists a headset plugged into
[a Mac's jack](#a-macs-sound), and AppleAop [its built-in microphones](#a-macs-microphones) as one
input. The two are devices of their own, so the first says that it is a headset's, which goes before
the other.

The [microphone service](../services/microphones.md) is the client of every one of them, and
shares their sound between programs.

## A Mac's sound

[AppleSound](applesound/applesound.cpp) plays to what is plugged into the headphone jack of a MacBook
Pro with an M1 Pro, and records from it if it has a microphone. It plays to
[the speakers](#a-macs-speakers) as well, but only with `macspeakers=1`
([commandline.md](../library/commandline.md)).

```text
memory ─DMA controller─> sound port ─I2S─> CS42L84 ─> jack
       (admac.h)         (port.h, clock.h)  (jack.h, codec.h)
```

- **The sound ports** (`dt:apple,t6000-mca`) are four, of which the third is the jack's and the first two
  are the speakers'. Their device comes with the DMA controller and the oscillators as
  [companions](../services/devicetree/devicetree.md#companions).
  The jack's port takes its bit clock from an oscillator that runs at 3.072 MHz, which is 64 bits for each of
  48,000 frames a second, and sends that clock to the codec while something plays or records.
- **The DMA controller** ([admac.h](admac/admac.h)) goes through pieces of memory it was given and
  raises an interrupt after each. It holds four, and stands still with none. Playing is in pieces of 192
  frames, 4 ms, three ahead. A recording's pieces are its periods, and it is told how many frames were
  lost if it ever has none ([recording.h](admac/recording.h)).
- **The codec** (`dt:cirrus,cs42l84`), on an I2C bus, is what says that a plug went in, by an
  interrupt. The driver then gives a microphone power and lists `Headphones`, and `Headset microphone` if
  something drew it. A headset has to be wired as phones' are, with the microphone on the sleeve. The
  codec's converters are on only while they are used. A headset's microphone is recorded from with 20 dB
  added.

The machine's idle suspend stops both directions, which go on where they were after it.

The registers follow OpenBSD's `aplmca.c`, `apldma.c` and `aplnco.c` (ISC), and what the codec is told
agrees with Linux's driver.

### A Mac's speakers

Each of the six speakers has an amplifier (`dt:ti,sn012776`), which can give it far more power than it
stands. Only software keeps it from that, so everything goes through [speakers](speakers/README.md).
Without `macspeakers=1` the driver takes neither the amplifiers nor their ports, and uses no register of
theirs. With it `Speakers` is listed after the jack's output, on a computer that is in
[machines.h](speakers/machines.h) and once all six amplifiers hold what they were told.

```text
memory ─DMA controller─> two sound ports ─> six amplifiers ─> speakers
   ^                                              │
   └──────────── current and voltage ─────────────┘
```

- **The ports** play as one: the first one's clocks and frames go to the pins of both, since the left
  amplifiers are connected to one and the right ones to the other. A frame has a slot of 32 bits for each
  speaker to play, and one of 16 for each current and each voltage.
- **The amplifiers** ([amplifier.h](applesound/amplifier.h)) make 15 dB over a volt of a sine at full
  scale, which is the number the protection works with too. They leave out what is below 50 Hz for a
  woofer and 800 Hz for a tweeter. The driver reads back what it told them as it starts. It reads what the
  protection relies on again each time it turns them on. They are on only while an output plays. Some of
  what they are told is documented nowhere, and has the values Linux's driver writes.
- **Faults.** An amplifier turns itself off over too much current, heat or too little voltage, and does not
  try again by itself. The driver asks each of them for faults after it turned them on and after it turned
  them off, and one is the end of all six.
- **Pieces** are of 192 frames, 4 ms, three ahead ([speakers.h](applesound/speakers.h)). What was measured
  goes to the protection before more is played. If sound or measurements ran out, the driver stops and
  begins again, since the two no longer belong together.
- **The end.** When the protection gives up, nothing moves, or an amplifier had a fault or no longer does
  as it is told, the driver drives low the pin that lets all six run. The speakers are not listed again
  until the driver starts again.

If the driver ends or stands still, the DMA controller runs out after 12 ms. An amplifier leaves out a
constant that is left on its input, and turns itself off without the port's clock.

### A Mac's microphones

[AppleAop](appleaop/appleaop.cpp) records from the three built-in microphones, which are
behind the chip's always-on processor (`dt:apple,t6000-aop`), a [coprocessor](rtkit/README.md). It turns
them on and off, filters them to 48,000 samples a second in floating point, and passes them to a DMA
controller of its own. The driver:

- changes four of the arguments the boot loader left in the processor's memory, one of which is how its
  [rings](rtkit/README.md#rings) are laid out, and starts it;
- opens its endpoints and waits for the service `aop-audio` ([endpoint.h](appleaop/endpoint.h)). The
  others, such as the motion sensors', are not used;
- tells that service the microphones' clocks and the filter, which is the one Asahi Linux uses
  ([microphones.h](appleaop/microphones.h));
- turns the microphones on as a recording starts, and off as it ends. The DMA controller has power only
  in between, and the machine stops if its registers are used without.

The three become one, `Microphone`: their mean, without what is below 60 Hz and 36 dB louder, since
someone speaking near the laptop is at about -62 dB as they give it.

The processor starts once. Were the driver to end, there would be no built-in microphones until the
machine restarts: the processor can be woken again, but its endpoints keep the ended driver's rings and
answer no other.

What needs no hardware is tested on the build machine (`meson test "Apple sound" "Apple always-on
processor"`), and the rest on [the Mac model](../tools/macmodel/README.md) with `--hardware`, where
`useAudio` plays to the jack and `useMicrophones` records from both. With `--command-line macspeakers=1`,
`useMacSpeakers` plays to the speakers and then breaks what they measure.

## Trying sound

Attach a sound device explicitly. `--audio-device` defaults to `virtio`; `hda`
attaches an Intel HDA controller and one of QEMU's codecs on x86_64, `usb` a
[USB device](usbaudio.md#testing-under-qemu) that only plays, and a
comma-separated list, such as `virtio,hda`, attaches one device for each, all playing
into the one host backend:

```sh
tools/run.py production aarch64 --audio coreaudio
tools/run.py production x86_64 --audio coreaudio
tools/run.py production x86_64 --audio coreaudio --audio-device hda
```

Open Terminal and run `sound-tone`, or `sound-tone 5` for five seconds. This manual
diagnostic submits a quiet 440 Hz stereo tone through the [Audio service](../services/audio.md),
which owns device prebuffering, mixing, and consumption replies. `mic test` shows how loud what a
microphone hears is, and `mic record FILE` saves it
([from a command line](../services/microphones.md#from-a-command-line)).

`--audio none` attaches a device with QEMU's silent backend, which also records silence, as
the `useMicrophones` test does. `--microphone` with `--audio coreaudio` records from the
Mac's microphone, which macOS asks about, and with `--audio pa` or `--audio pipewire` from the
Linux machine's default source. `--audio wav
--audio-file /tmp/playback.wav` writes the host backend output to a WAV file when
QEMU exits. Some QEMU builds leave the WAV size fields unset on exit even
though PCM data was captured; inspect the payload separately in that case.
`--audio-file` defaults to `audio.wav` in the invoking directory.
QEMU's backend decides its host output format and any resampling. `coreaudio` is
for macOS, and `pipewire` and `pa`, PulseAudio, for Linux; the selected QEMU runtime must include the requested backend and
sound controller. These flags also pass through the UTM runtime; audio is independent
of the viewer's SPICE connection.

## Limitations

Devices play and record stereo signed 16-bit samples, whatever more the hardware can do, and
one session at a time. Applications are mixed by [the Audio service](../services/audio.md), which plays
through one output at a time.
