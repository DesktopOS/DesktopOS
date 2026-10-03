# Application audio playback

The `audio` service implements [Audio](audio/playback.capnp). It owns one
[AudioOutput device](../drivers/audio.md) and mixes application PCM into the
device's acquired buffers. Applications open `audio` through ServiceRegistry;
one connection owns one input stream. The service starts on demand and needs no
physical-memory authority. [The service](audio/audio.cpp) owns the device mapping,
input pools, and consumption fences; [the mixer](audio/mixer.cpp) handles sample
conversion and summation.

## Input and ownership

`configure(sampleRate, channels)` accepts integer rates from 8,000 through 192,000
Hz and one or two interleaved channels of signed 16-bit little-endian PCM. It
returns a shared pageset, its byte size, `maxFrames`, `queueBuffers`, and the chosen
`outputRate`. Map the pageset once with read/write permissions and write-back
caching. There are eight input buffers, each holding up to 1,024 frames, in a
32 KiB pool. Use `acquire`'s offset and capacity rather than deriving their layout.
The service bounds both connections and configured streams to 32.

`acquire` grants a buffer ID and fresh lease token. Write the submitted frames
into that range, publish writes with a release fence, then call
`submit(buffer, lease, frames)`. Frame counts may vary from one through
`maxFrames`. The service reads input directly from its read-only shared mapping;
RPC carries handles at configuration and metadata at submission, never PCM.
The client must not write a submitted range until that call completes. Completion
means the mixer has finished reading the input, so the buffer can be acquired
again. It does **not** mean the device has consumed its mixed output.

Keep several submissions outstanding to provide input ahead of the mixer.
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
gets a new pool.

## Mixing and pacing

The first configuration selects the first `audio-output` device listed by Device
Manager, prefers 48 kHz when supported, and otherwise uses its first reported
rate. Output is stereo S16. The service prebuffers up to four device periods of
up to 1,024 frames within the device's reported period range, starts playback,
then replenishes a period when the oldest
consumption reply arrives. It continues emitting silence while any stream is
configured, including when clients have no queued samples. This pacing runs on
the service executor independently of display refreshes.

Mono is duplicated to both channels. Rate conversion uses a rational phase
accumulator with linear interpolation across queued packet and output-period
boundaries. At the end of available input, interpolation holds the last sample;
starvation then supplies silence and resets the interpolation phase. The converter
has no anti-alias filter, so high-frequency content may alias when downsampling.
No claim of high-fidelity rate conversion or measured real-time latency is made.

`volume(gain)` sets a stream's linear Q16 gain: zero mutes, 65,536 is unity.
Changes affect samples mixed after the call, including previously queued input,
and cannot affect output already submitted to the device. Muted streams still
consume input. All sources accumulate with wide signed arithmetic before the
final saturation to S16; clipping therefore does not depend on stream order.
The master volume is applied to the summed samples before final saturation. There
is no limiter, channel routing, recording, or output selection API.

## Master volume

`masterVolume(since)` reports the service-owned linear percentage, from zero
(mute) through 100 (unity), and its generation. Generations start at one; zero
reads immediately. A matching generation waits for a change, with one outstanding
wait per connection; a second wait returns `kNotReady`. Immediate reads can run
alongside a wait. Disconnecting cancels the wait. These controls need neither a
configured stream nor an output device and are shared by all connections.

`setMasterVolume(percent)` applies to samples mixed after the call, including
queued input, and leaves already submitted device output unchanged. Finite values
are clamped to 0–100; NaN and infinity return `kInvalid`. Muting still consumes
input. Per-stream `volume(gain)` remains independent of master volume.

The service reads and follows `system.audio.volume`, declared by its
[settings schema](audio/volume.json), with a default of 100. A changed RPC value
updates the setting in memory and rearms a one-second timer; the service writes
the user file after that delay without another change. Settings load and save
failures are logged; playback and RPC controls remain available with the current
volume (100 when settings cannot be opened). Changes written through Settings
also update the service and its waiting clients.

## Drain, cancellation, and errors

`drain` waits for all input accepted before the call to finish mixing, then waits
for consumption of the last device period containing that stream's samples.
During a drain, new `acquire` and `submit` calls return `kNotReady`; `discard`,
`volume`, and `stop` remain available. Unsubmitted writable leases are excluded
from drain. Only one drain may be outstanding per connection. Device consumption
is not a guarantee that sound has reached host speakers.

`stop` discards unread input, cancels outstanding drains and unread submissions,
revokes the input pool, and relinquishes the stream. Closing the connection does
the same. Already mixed output remains in the device queue and can still play;
stop cannot retract one source's samples from a mixed period. Release the local
mapping and pageset handles without touching them after stop. Await canceled
submissions and drains before configuring again on that connection.

When the last stream stops, the pump stops/releases the device, awaits every
outstanding device submission, and retires its mapping and connection. A new
configuration waits for this cleanup before opening and configuring the output.
Output failure cancels all streams and revokes their input pools. Later
configuration attempts query Device Manager again, but the service does not
transparently recover existing streams or change output when devices appear.
The driver's control and playback deadlines bound stalled device RPCs; input
producers have no submission or lease deadline.

Invalid rates, channel counts, IDs, tokens, frame counts, and gains return
`kInvalid`. An unconfigured stream, duplicate configuration, exhausted pool,
connection limit, or conflicting drain returns `kNotReady`. Operations on a stopped,
disconnected, or failed stream return `kCanceled`; a successful new configuration
clears that state. No output device returns `kNotFound` from configuration. Device,
allocation, and mapping failures propagate their error codes; exhausted 64-bit
lease tokens return `kUnexpected` from acquisition.

## Trying and testing playback

Run `tools/run.py production aarch64 --audio coreaudio` (or `x86_64`) and launch
`sound-tone` from Console. The [tone client](../apps/audio/sound-tone.cpp) generates
a quiet 440 Hz stereo tone at 48 kHz through this service, waits for drain, then
stops. `sound-tone 5` plays five seconds, rounded up to a complete input buffer.
Multiple instances share the mixer. Host backend options and WAV capture are
[documented with the device](../drivers/audio.md#trying-playback).

`meson test -C build-aarch64 'audio mixing'` runs deterministic host checks for
signed PCM decoding, summation and saturation, gain, mono duplication,
interpolation, and packet/period boundary independence at several sample rates.
`tools/run.py test aarch64 --headless --audio none` exercises the service with a
silent device: shared pools, concurrent formats, backpressure, lease rejection,
stream and master volume, delayed persistence, settings updates, drain,
cancellation, and reconfiguration. The same command with `x86_64` exercises the
PCI transport; adding `--audio-device hda` exercises the HDA driver. An explicit
`--audio` run requires an output device to bind successfully. The same suite
checks direct device leases, period limits, consumption, prebuffer cancellation,
and reconfiguration before it opens application streams. Without `--audio`, the suite checks master controls and settings,
invalid arguments, and unconfigured operations, then skips playback if no output
device exists.
