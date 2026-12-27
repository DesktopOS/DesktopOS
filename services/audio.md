# Application audio playback

The `audio` service implements [Audio](audio/playback.capnp). It follows every
[AudioOutput device](../drivers/audio.md), plays through one of their outputs at a time
([Choosing the output](#choosing-the-output)), and mixes application PCM into that
device's acquired buffers. Applications open `audio` through ServiceRegistry;
one connection owns one input stream. The service starts on demand and needs no
physical-memory authority. [The service](audio/audio.cpp) owns the device mapping,
input pools, and consumption fences; [the mixer](audio/mixer.cpp) handles sample
conversion and summation.

## Input and ownership

`configure(sampleRate, channels, latency)` accepts integer rates from 8,000 through 192,000
Hz and one or two interleaved channels of signed 16-bit little-endian PCM, and
[how soon the stream has to be heard](#latency). It
returns a shared pageset, `maxFrames`, `queueBuffers`, the chosen
`outputRate`, `outputPeriodFrames` (the most the service mixes of the stream at a time, at
that rate), and the latency input submitted at once would have.
Map the pageset once with read/write permissions and write-back
caching. There are eight input buffers, each holding up to 1,024 frames, in a
32 KB pool. Use `acquire`'s offset and capacity rather than deriving their layout.
The service bounds both connections and configured streams to 32.

`acquire` grants a buffer ID and fresh lease token. Write the submitted frames
into that range, publish writes with a release fence, then call
`submit(buffer, lease, frames)`. Frame counts may vary from one through
`maxFrames`. The service reads input directly from its read-only shared mapping;
RPC carries handles at configuration and metadata at submission, never PCM.
The client must not write a submitted range until that call completes. Completion
means the mixer has finished reading the input, so the buffer can be acquired
again. The resampler copies the history it still needs into private service
memory; that history can contribute to output after submission completion.
Completion does **not** mean the device has consumed its mixed output.

Keep several submissions outstanding to provide input ahead of the mixer.
Mixing consumes a whole output period at once: input lookahead must exceed
`outputPeriodFrames * sampleRate / outputRate` input frames, with extra room
for packet boundaries, rate-conversion history, and producer scheduling. Two periods are
enough for a producer that answers each completion within one. A queue
containing less than one period can underrun even if refills arrive promptly.
Produce independently of rendering or other lengthy application work; short
packets alone do not guarantee low latency or continuous playback. A thread that produces for an
interactive stream should be in the [interactive latency class](../kernel/scheduling.md).
Submission order on a connection is playback order. Other streams have independent
input queues. `discard` returns an acquired lease without playback. Tokens never
repeat on a connection, including across configurations. A valid `submit` consumes
its lease even if its frame count is invalid or a drain refuses it; a request with
an invalid ID or token cannot consume another lease. Pool exhaustion applies
backpressure with `kNotReady`; acquisition does not wait for space.

Clients receive read, write, observe, duplicate, and transfer rights. They cannot
allocate, resize, execute, or revoke the pool. As with window buffers and device
PCM, lease ownership is a protocol obligation: the writable mapping does not
prevent a producer from corrupting its own queued samples. Each configuration
gets a new pool, charged to the payer of the stream's connection, the program that opened
`audio` ([charging a service's clients](../kernel/memory/memory.md#charging-a-services-clients)).

## Mixing and pacing

The first configuration opens a session on the output the service plays through
([Choosing the output](#choosing-the-output)), at 48 kHz when its device supports it
and otherwise at the device's first reported rate. Output is stereo S16. The service mixes
[as far ahead of the device as its streams allow](#latency), starts playback,
then mixes more whenever the oldest
consumption reply arrives. It continues emitting silence while any stream is
configured, including when clients have no queued samples. This pacing runs on
the service executor independently of display refreshes.

Mono is duplicated to both channels. Equal-rate streams bypass rate conversion.
Other streams use the [mixer's causal windowed-sinc FIR resampler](audio/mixer.cpp)
with a rational phase accumulator. The low-pass cutoff follows the lower of the
input and output rates, suppressing frequencies that would alias on downsampling
and spectral images on upsampling. Coefficients are designed at configuration;
rendering uses fixed-point convolution and interpolation between coefficient
phases. Output device rates must also be within 8,000 through 192,000 Hz.

The filter adds a delay of `ceil(32 * max(1, inputRate / outputRate))` input
frames (4 ms for 8 kHz input, about 0.67 ms for 96 kHz input into 48 kHz output).
Its cutoff is 90% of the lower Nyquist frequency; frequencies near that limit
are intentionally attenuated. The deterministic tests check less than 0.5%
amplitude error at selected passband tones and more than 60 dB suppression at
selected stopband/image tones and rate pairs. These are tested points, not a
guarantee across every frequency and accepted rate. Audio and the audio drivers run at high priority
([scheduling.md](../kernel/scheduling.md#who-runs-above-normal)), above every
program, which is still not a real-time guarantee: they share that level with the
input drivers, and nothing reserves processor time for a period.

History and phase survive queued packet and output-period boundaries. When input
runs out, the resampler advances with zero input and emits a finite filter tail.
Input arriving while that tail is active continues on the same clock, with zeros
for the gap already rendered. Once the tail expires, later input starts with zero
history and a fresh phase. No future packet or explicit end-of-input signal is
required to complete a submission or flush a tail. Queue input ahead of playback
to avoid gaps; submission completion alone does not preserve an uninterrupted
timeline if the producer cannot supply the next packet before rendering needs it.

`volume(gain)` sets a stream's linear Q16 gain: zero mutes, 65,536 is unity.
Changes affect samples mixed after the call, including previously queued input
and private resampler history, and cannot affect output already submitted to the
device. Muted streams still consume input. All sources accumulate with wide signed arithmetic before the
final saturation to S16; clipping therefore does not depend on stream order.
The master volume is applied to the summed samples before final saturation, unless
the output takes it itself ([Master volume](#master-volume)). There is no limiter,
channel routing, or output per application. Recording is the
[microphone service's](microphones.md).

## Latency

Sound is heard later by what the client has queued and by how far ahead of the device the service
mixes. The first is the client's to keep short. The second follows what the streams ask for as
they are configured (`Latency` in [playback.capnp](audio/playback.capnp)):

| | Mixed at a time | Kept with the device | Wakes for it | |
|---|---|---|---|---|
| `playback` | 1,024 frames | 4,096 frames | 47 a second | Music and films, and any stream that does not say. |
| `interactive` | 256 frames | 512 frames and the device's reserve | 188 a second | Games, calls and instruments, which answer what a person does. |

These are at 48 kHz, where 1,024 frames are 21.3 ms and 256 are 5.3 ms. At other rates an interactive
period lasts as long. The reserve is how near to being played a device takes what is submitted
(`reserveFrames` in [AudioOutput](../drivers/audio.capnp)): 5.3 ms for HDA, 8 ms for USB. Through HDA
an interactive stream's sound is heard 11 to 16 ms after it is mixed, and playback's 64 to 85 ms.
A service or driver held up for longer than about 8 ms cuts interactive sound short.

One stream that is `interactive` makes the output so for all of them, since they are mixed together.
The change comes with the next period mixed and does not interrupt the device: as an interactive
stream starts, what was mixed further ahead plays out first, up to 85 ms, and once none is left the
queue grows back in less than 85 ms, by at most twice what is played and a period at a time, so that
no stream is asked for more than it has ready. If a period comes late while one plays, the service keeps one more period ahead
from then on, up to what it keeps for `playback`, until no stream is interactive.
[pacing.h](audio/pacing.h) is the policy, tested on the build machine as `audio pacing`.

Each `submit` answers how long from then the last of its frames takes to be heard, in
microseconds, and `configure` how long a buffer submitted at once would. It is an
estimate, made of the mixed sound the device still holds and what the device says it
adds (`latencyFrames`), which through Bluetooth headphones is
[the time they take](../drivers/bluetooth.md#audio-devices) to play what reaches them,
often 150 ms or more. It changes when streams move to another output.

A player with pictures to match shows each when its sound is heard, not when it is
submitted. The [Viewer's films](../library/ui/files.md#films) follow it
([soundclock.h](../apps/previewer/soundclock.h)), and
[Linux](vms.md#sound) is given it as its sound card's delay.

## Interruptions

Sound is cut short in two ways, and the service counts each:

- **A period came late.** The device played everything it had before the service gave it more. The
  driver says how much silence it played, with the reply to the period that came late (`lateFrames`
  in [AudioOutput](../drivers/audio.capnp)). Virtio's sound device cannot tell.
- **A stream ran out.** A mixed period had less input from a stream than it needed, and more came
  within a quarter of a second ([interruptions.h](audio/interruptions.h)). One that gives more later
  than that had paused, and one that drained had ended.

`state` answers what plays, at what rate, how long sound takes to be heard, and both counts since the
service started. The `sound` command prints it:

```
$ sound
output   Speakers, 48000 Hz
latency  85.3 ms, mixed 21.3 ms at a time
streams  1
late     0 (0.0 ms of silence)
ran out  0
```

The service logs the first interruption of each kind as a warning, naming the program for a stream,
and after that at most one line of each kind in ten seconds, with how many there were. The `audio`
[trace category](../library/trace.md) records each period mixed as a span, the latency of the last
period as a counter, and each interruption as an instant. With `sched` as well, a trace shows what
the processors ran while a period was late.

## Master volume

`masterVolume(since)` reports the service-owned percentage, from zero (silent)
through 100 (unity), whether output is muted, and their generation.
Generations start at one and advance when either value changes; zero reads
immediately. A matching generation waits for a change, with one outstanding
wait per connection; a second wait returns `kNotReady`. Immediate reads can run
alongside a wait. Disconnecting cancels the wait. These controls need neither a
configured stream nor an output device and are shared by all connections.

`setMasterVolume(percent)` applies to samples mixed after the call, including
queued input, and leaves already submitted device output unchanged. Finite values
are clamped to 0–100; NaN and infinity return `kInvalid`. Per-stream
`volume(gain)` remains independent of master volume.

The percentage is a position on a decibel scale, because loudness is heard as a
ratio: 100 is unity and each percent below it is half a decibel quieter, so every
step of 5, as the keys move it, is the same 2.5 dB change, down to −49.5 dB at 1%.
Zero is silent.
[`gainOf`](../user-include/audio/volume.h) makes the mapping, which a player
setting its own stream's `volume(gain)` on the same scale uses too.

Where the output playing takes its volume itself ([Outputs](../drivers/audio.md#outputs)),
as the XPS 13's speakers do, the service mixes at unity and gives the output the
percentage's decibels instead (`decibelsOf` in the same file): before the session starts,
and at each change while it plays, one call at a time. There the volume applies at once,
to periods the device already has as well. Zero and mute still mix silence, and the output
keeps the volume it had. An output that refuses the call has the volume applied to the
samples for the rest of the session.

Bluetooth headphones that [keep a volume of their own](../drivers/bluetooth.md#buttons-and-volume)
take the master volume too, and theirs is the master volume while they are the output wanted: the
percentage becomes the one they were left at, follows their own controls, and changes them alone.
It is not saved. The volume the other outputs share is as it was once they go, so connecting
headphones neither turns them up to the speakers' volume nor leaves the speakers at theirs
([levels.h](audio/levels.h)). Until sound moves, what still plays through the old output keeps its
loudness.

Mute is separate from the percentage: muted output mixes at zero gain and keeps
the percentage, so unmuting restores the level that was playing. Muted and
silent output still consume input. `setMasterMuted(muted)` mutes or unmutes;
`toggleMasterMuted()` inverts the current state. Setting or stepping the volume
through RPC unmutes, even when the percentage does not change. Mute changes have
the same playback, generation, and persistence behavior as volume changes.

The service reads and follows `system.audio.volume` and `system.audio.muted`,
declared by its [settings schema](audio/volume.json), with defaults of 75
(−12.5 dB) and unmuted. A changed RPC value updates the setting in memory and rearms a
one-second timer; the service writes the user file after that delay without
another change. Settings load and save failures are logged; playback and RPC
controls remain available with the current values (100 and unmuted when settings
cannot be opened). Changes written through Settings also update the service and
its waiting clients; there the two settings are independent, so writing the
volume leaves the mute alone.

`stepMasterVolume(up)` moves the current percentage to the next multiple of 5
above or below it, bounded to 0–100. Values within rounding slack of a multiple
count as on it. The service applies each step and toggle without yielding, in
request order, so callers need no read before stepping and concurrent controls use
the current value. A step has the same playback, generation, and persistence
behavior as `setMasterVolume`; an unmuted step at the limit leaves the generation
and save timer alone. The Compositor uses these calls for
[keyboard volume controls](windows.md#volume-keys).

### The volume on the bar

The service publishes the [bar item](../library/bar/README.md) `bar.volume` from its
start, whether or not there is an output device: a speaker, crossed out while
muted, whose tooltip gives the percentage and says when output is muted. Pressing
it opens a slider for the percentage with a Mute check box below it, and below
that, while more than one output is offered, the outputs as radio buttons headed
Output, with the one playing selected. The slider changes the volume as
`setMasterVolume` does, unmuting, Mute as `setMasterMuted` does, and choosing an
output as `chooseOutput` does. While output is muted the slider keeps the level
unmuting restores.

`stepMasterVolume` and `toggleMasterMuted`, the keys' calls, announce the item, so
the bar shows the level they left under itself for a moment: the percentage, or
"Muted" with an empty meter. So does a change made on Bluetooth headphones that keep
a volume of their own, while they are the output wanted; it leaves the mute alone.
Nothing else does, so the slider and Settings show no notice.

## Choosing the output

From its start the service watches Device Manager's `audio-output` class, opens each
device once, and follows the [outputs it lists](../drivers/audio.md#outputs) over that
connection, which its sessions also use. The outputs offered are every device's, devices
in the order Device Manager names them and each device's in its own order; outputs of
the same name, such as two identical monitors, are numbered after the first, as
`DELL U2515H (2)`. `outputs(since)` lists them, with the identity of the one that plays,
and follows changes as `masterVolume` does.

Bluetooth headphones or a speaker, and [USB headphones](../drivers/usbaudio.md#what-a-device-becomes),
play from when they connect, until another output is chosen or they disconnect. Otherwise the output that plays is the one chosen, while it is
offered, and then the first built-in one, or else the first. [choice.h](audio/choice.h) is
the policy, tested on the build machine as `audio output choice`.
`chooseOutput(identity)`, and the volume's popup, choose
one and save its identity as `system.audio.output`, which Settings does not show; with
nothing chosen, as on a fresh system, the machine's own output plays. A display chosen
once therefore plays whenever it is offered: when it is unplugged or put out, sound moves
to the machine's own output, and when it comes back, sound moves back to it. So does any
other USB output, such as speakers. Choosing a Bluetooth output or USB headphones is not
saved, so the choice they interrupt plays again after them.

When one of those disconnects while it plays, what plays is paused rather than going on
through the speakers. The service asks the Compositor to pause every player
([Media keys](windows.md#media-keys)), and mixes to nobody for half a second while they do,
which also uses up what they had queued. What plays on, such as a game, is then heard
through the output wanted next. A failed device is treated alike, as when Bluetooth is
turned off. Choosing another output while the headphones are connected pauses nothing.

Streams move as the wanted output changes. The pump checks after each period it hands
the device, so within a period of the change it stops its session, which cancels the
periods queued there (up to 85 ms at 48 kHz, which are not heard), configures the
new output, prebuffers again and starts. Streams stay configured: their queued input,
gain and drains carry on, and a canceled period counts as consumed, so a drain does not
wait for one that will never play. Where the new device runs at another rate, each
stream's resampler takes it with fresh filter history. A device whose playback fails is
no longer offered, and streams move to the output then wanted; only when none is offered
do they fail.

## Keeping the machine awake

While anything but silence plays, the service holds the machine awake
([Holding the machine awake](power.md#holding-the-machine-awake)), so music or a call
is not cut off by idle sleep; the screen still goes dark on its own timeout. Each
period mixed counts as sound if one of its output samples is not zero after the master
volume, so a muted service, a volume of zero and streams submitting zeros hold nothing.
The hold's reason names the programs whose streams sounded, as the Loader names them,
such as "playing sound from Viewer and Chromium", and goes once five seconds pass with
nothing sounding or the last stream stops. When the programs sounding change, the
service takes a hold with the new reason before closing the old, so the machine is
never left unheld between them. [keeping.h](audio/keeping.h) is the policy, tested on
the build machine (`meson test -C build/aarch64 'audio keeping the machine awake'`),
and the suite's audio test checks that silence holds nothing, sound holds the machine
for the suite, and the hold goes after the stream stops.

Each program whose stream sounds is also given the visible
[band](../kernel/memory/memory.md#process-bands) for the same time, through
`processSetBand` with the `rank-processes` system right, so the kernel takes memory
from a program playing in the background after the rest of the background. The band
goes to the process its streams are charged to, and is taken back once none of them
has sounded for five seconds, or when the service stops playing.

A hold Power refuses, or one taken while Power cannot be reached, is not asked for
again until the programs sounding change; the warning is logged. The hold is taken
through `power.hold`, which the service opens the first time something sounds, and
opens again after Power has ended; a hold lost with Power is taken again only when the
programs sounding change.

## Drain, cancellation, and errors

`drain` waits for all input accepted before the call and the resampler's remaining
filter tail to finish mixing, then waits for consumption of the last device period
containing that stream's output. This includes periods generated after the last
input submission completed, even for a muted stream.
During a drain, new `acquire` and `submit` calls return `kNotReady`; `discard`,
`volume`, and `stop` remain available. Unsubmitted writable leases are excluded
from drain. Only one drain may be outstanding per connection. Device consumption
is not a guarantee that sound has reached host speakers.

`stop` discards unread input and private filter history, cancels outstanding drains
and unread submissions, revokes the input pool, and relinquishes the stream.
Closing the connection does the same. Already mixed output remains in the device
queue and can still play; stop cannot retract one source's samples from a mixed period. Release the local
mapping and pageset handles without touching them after stop. Await canceled
submissions and drains before configuring again on that connection.

When the last stream stops, the pump stops/releases the device, awaits every
outstanding device submission, and retires its mapping, keeping the device's connection
for its outputs. A new configuration waits for this cleanup before configuring the
output then wanted, and, when the service has just started, for every device to have
listed its outputs. Output failure with no other output offered cancels all streams
and revokes their input pools.
The driver's control and playback deadlines bound stalled device RPCs; input
producers have no submission or lease deadline.

Invalid rates, channel counts, IDs, tokens, frame counts, and gains return
`kInvalid`. An unconfigured stream, duplicate configuration, exhausted pool,
connection limit, or conflicting drain returns `kNotReady`. Operations on a stopped,
disconnected, or failed stream return `kCanceled`; a successful new configuration
clears that state. No output offered returns `kNotFound` from configuration, as does
choosing an output that is not offered. Device,
allocation, and mapping failures propagate their error codes; exhausted 64-bit
lease tokens return `kUnexpected` from acquisition.

## Trying and testing playback

Run `tools/run.py production aarch64 --audio coreaudio` (or `x86_64`) and launch
`sound-tone` from Terminal. The [tone client](../apps/audio/sound-tone.cpp) generates
a quiet 440 Hz stereo tone at 48 kHz through this service, waits for drain, then
stops. `sound-tone 5` plays five seconds, rounded up to a complete input buffer.
`sound-tone --interactive` asks for the least latency and queues no more than that needs. Either
way it prints how long after it was made the tone was heard, by what the service answers.
Multiple instances share the mixer. Host backend options and WAV capture are
[documented with the device](../drivers/audio.md#trying-sound).

`meson test -C build/aarch64 'audio interruptions'` checks what counts as an interruption,
`meson test -C build/aarch64 'audio pacing'` how far ahead the service mixes, and
`meson test -C build/aarch64 'audio mixing'` runs deterministic host checks for
signed PCM decoding, summation and saturation, gain, mono duplication,
filter quality, packet/period boundary independence, input reuse after completion,
incremental single-frame submissions, underruns, and finite tails at several sample
rates. The optional `--benchmark` argument to the native `services/mixer-test`
executable measures rendering 32 stereo streams into 48 kHz output; coefficient
design and allocation are excluded. Build with optimization when measuring, and
do not infer device or target-architecture timing from this host check.
`tools/run.py test aarch64 --headless --audio none` exercises the service with a
silent device: shared pools, concurrent formats, backpressure, lease rejection,
interruptions, latency, stream and master volume, mute, delayed persistence, settings updates, drain,
cancellation, and reconfiguration. The same command with `x86_64` exercises the
PCI transport; adding `--audio-device hda` exercises the HDA driver, and `usb` the USB one. Naming two
devices, as `--audio-device virtio,virtio`, also has the suite choose between their
outputs: both listed and told apart, a playing stream moved to the second without
ending, and the choice saved and followed from the setting. An explicit
`--audio` run requires an output device to bind successfully. The same suite
checks direct device leases, outputs, submissions of several lengths, consumption, prebuffer
cancellation, and reconfiguration before it opens application streams. Without `--audio`, the suite checks master controls and settings,
invalid arguments, and unconfigured operations, then skips playback if no output
device exists.
