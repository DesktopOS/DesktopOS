# PCM playback

`VirtioSound` publishes an `audio-output` device through Device Manager. Applications
open that class through `DeviceRegistry` and speak [AudioOutput](audio.capnp).
The [driver](virtiosound/virtiosound.cpp) supports modern virtio sound over MMIO
and PCI, using the common [virtio transport and split queues](../library/virtio).
It selects the first output stream supporting stereo signed 16-bit little-endian
PCM and at least one recognized sample rate. Other streams are not exposed.

## Playback contract

`info` reports the device's supported sample rates, the maximum period size of
1024 stereo frames, and eight queued periods. A frame is four bytes: left then
right, each a signed 16-bit little-endian sample. Every write carries exactly
one configured period as RPC data; the driver copies it into its DMA pool.
There are no registered client buffers or shared-memory transport features.

1. `configure(sampleRate, periodFrames)` claims exclusive ownership for this
   connection and sends SET_PARAMS followed by PREPARE. Choose a rate from `info`
   and 1–1024 frames per period. The device buffer holds eight periods.
2. Submit several `write(pcm)` calls before `start`, without awaiting their
   replies. Calls on a connection are delivered in order. Prepared PCM waits for
   START, so awaiting those writes before starting would leave playback waiting.
3. `start` sends START. Maintain several outstanding writes, replacing each
   completed period. The device's consumption of each DMA buffer completes its
   write; `latencyFrames` is the device's reported latency in stereo frames.
   Consumption is not a guarantee that sound has reached the host speakers.
4. `stop` sends STOP when running, then RELEASE, discards pending playback,
   and relinquishes ownership. A later playback session must configure again.
   Closing the owning connection schedules the same cleanup.

Only the owner can write, start, or stop. Another connection can query `info`.
Controls are serialized across connections; writes retain their slots until their
completion is handled. A full ring returns `kNotReady`, so callers should bound
outstanding writes by `queuePeriods` and await consumption before sending more.
An already configured stream, wrong owner, or invalid start/stop state also
returns `kNotReady`. Invalid rates, period sizes, or PCM lengths return `kInvalid`.

Virtio BAD_MSG maps to `kInvalid`, NOT_SUPP to `kNoCall`, and IO_ERR or an unknown
status to `kUnexpected`. Writes whose buffers are still owned by the device when stop begins return
`kCanceled`.
A detached, reset, or failed device returns `kCanceled` for new work. A control
command has a two-second deadline; outstanding PCM has a five-second deadline
while running, checked by a 100 ms timer. Prebuffering has no playback deadline.
Interrupt failures, configuration changes, and stalled devices reset the device
and cancel outstanding calls. The driver retains device mappings for its process
lifetime. Reset uses the transport's synchronous wait for reset acknowledgement.

The driver configures all four queues. It keeps event buffers posted but does not
negotiate stream events, select jacks, expose channel maps, record audio, or recover
a failed device in place. RELEASE must return every outstanding PCM descriptor;
the driver verifies that fence, resetting on failure before DMA can be reused.
The wire structures follow [Virtio 1.2, section 5.14](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html).

## Trying playback

Attach a sound device explicitly; the runner requests one output stream and
its default device set is unchanged:

```sh
tools/run.py production aarch64 --audio coreaudio
tools/run.py production x86_64 --audio coreaudio
```

Open Console and run `sound-tone`, or `sound-tone 5` for five seconds. This manual
diagnostic chooses 48 kHz when available, prebuffers up to four periods, streams
a quiet 440 Hz stereo tone, waits for all consumption replies, then stops and
releases the stream. The duration is rounded up to a complete period.

`--audio none` attaches a device with QEMU's silent backend. `--audio wav
--audio-file /tmp/playback.wav` writes the host backend output to a WAV file when
QEMU exits. Some QEMU builds leave the WAV size fields unset on exit even
though PCM data was captured; inspect the payload separately in that case.
`--audio-file` defaults to `audio.wav` in the invoking directory.
QEMU's backend decides its host output format and any resampling. CoreAudio is
for macOS; the selected QEMU runtime must include the requested backend and virtio
sound device. These flags also pass through the UTM runtime; audio is independent
of the viewer's SPICE connection.

## Further audio work (proposal)

An Audio service should own this device connection, mix application streams,
resample to the selected device rate, maintain prebuffering independently of UI
frames, and provide per-stream volume and drain semantics. Doom effects and music
would submit PCM through that service. HDA and USB audio drivers can implement the
same playback device contract; recording, routing, and capabilities beyond stereo
S16 need an extension. None of that is required to run the direct tone diagnostic.
