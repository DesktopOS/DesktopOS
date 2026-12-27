@0x95714739fd0a4d98;

using Rpc = import "/base/rpc/desktop.capnp";

# Application playback, reached through the "audio" service. One stream per connection.
# Input is interleaved signed 16-bit little-endian PCM. See services/audio.md.
interface Audio {
  # `latency` says what the stream needs (Latency). `outputPeriodFrames` is the most the service mixes
  # of it at a time, at `outputRate`.
  configure @0 (sampleRate :UInt32, channels :UInt32, latency :Latency)
    -> (pages :UInt32 $Rpc.handle(pageset),
        maxFrames :UInt32, queueBuffers :UInt32, outputRate :UInt32,
        outputPeriodFrames :UInt32, latency :UInt32);
  acquire @1 () -> (buffer :UInt32, lease :UInt64, offset :UInt64, capacityFrames :UInt32);
  # Consumes the lease. Completion means the mixer has finished reading this input range;
  # private resampler history may still contribute to future output. `latency` estimates how long
  # from then the last of these frames takes to be heard, in microseconds, and configure's how long
  # one submitted at once would. See services/audio.md#latency.
  submit @2 (buffer :UInt32, lease :UInt64, frames :UInt32) -> (latency :UInt32);
  discard @3 (buffer :UInt32, lease :UInt64) -> ();
  # Linear gain in Q16: 0 is mute, 65536 is unity. Applies to samples mixed after the call.
  volume @4 (gain :UInt32) -> ();
  # Waits for accepted input and its finite resampler tail to be mixed and consumed by the device.
  # New acquire/submit calls are refused while draining. Not an audible playback fence.
  drain @5 () -> ();
  # Cancels unread input and drains, revokes the input pool. Already mixed output may still play.
  stop @6 () -> ();
  # Master output volume, a percentage on a decibel scale from 0 (silent) to 100 (unity; see
  # services/audio.md#master-volume), and whether output is muted, independent of streams and
  # available without a device or configured stream. Muting silences output and keeps the
  # percentage. Generations start at 1, count changes to either, and 0 reads
  # now. A matching generation waits for a change. One outstanding wait per connection; a second
  # returns kNotReady. Disconnection cancels the wait.
  masterVolume @7 (since :UInt32) -> (percent :Float64, muted :Bool, generation :UInt32);
  # Applies before final S16 saturation to samples mixed after this call, and unmutes. Already
  # submitted output is unchanged, except on an output that takes the volume itself, where it
  # applies at once (services/audio.md#master-volume). Saves system.audio one second after the
  # last change. Finite values are clamped to 0..100; NaN and infinity return kInvalid.
  setMasterVolume @8 (percent :Float64) -> ();
  # Moves the current master percentage to the next multiple of 5 above or below it, within
  # 0..100, and unmutes. Applied atomically in service request order, with the same persistence and
  # playback semantics as setMasterVolume. Requires neither a configured stream nor an output device.
  stepMasterVolume @9 (up :Bool) -> ();
  # Mutes or unmutes master output, with the same persistence and playback semantics as
  # setMasterVolume.
  setMasterMuted @10 (muted :Bool) -> ();
  # Inverts the master mute atomically in service request order, as stepMasterVolume steps.
  toggleMasterMuted @11 () -> ();
  # The outputs sound can play through, in the order the volume's popup lists them, and the
  # identity of the one it plays through, or would with a stream configured: Bluetooth or USB
  # headphones from when they connect, then the one chosen while it is listed, and otherwise the
  # first built-in output, or else the first. Available without a configured stream. Generations start at 1, move when either changes, and 0 reads now; a
  # matching generation waits for a change. One outstanding wait per connection; a second returns
  # kNotReady. Disconnection cancels the wait. See services/audio.md#choosing-the-output.
  outputs @12 (since :UInt32) -> (outputs :List(Output), playing :Text, generation :UInt32);
  # Plays through the listed output with this identity from now on, moving streams already playing
  # to it, and saves the choice as system.audio.output, so it plays again whenever it is listed. A
  # Bluetooth output or USB headphones play until they disconnect, and their choice is not saved.
  # kNotFound for an identity not listed.
  chooseOutput @13 (identity :Text) -> ();
  # How playing goes: what the output that plays is called, the rate it plays at, how many frames are
  # mixed at a time, and how long what is mixed now takes to be heard, in microseconds, or an empty
  # name and zeros while no stream is configured; how many streams are; and the times sound was cut
  # short since the service started. `late` counts periods that came too late for the device, and
  # `silence` how long it played silence for them, in microseconds. `ranOut` counts the times a stream
  # gave input late. See services/audio.md#interruptions.
  state @14 () -> (output :Text, sampleRate :UInt32, periodFrames :UInt32, latency :UInt32,
                   streams :UInt32, late :UInt64, silence :UInt64, ranOut :UInt64);

  # How long a stream's sound may take to be heard. The output plays as its most demanding stream
  # asks, and wakes the machine about 47 times a second for playback and 188 for an interactive one.
  # See services/audio.md#latency.
  enum Latency {
    # Sound that nothing done meanwhile changes, such as music and films.
    playback @0;
    # Sound that answers what a person does or says: a game's, a call's or an instrument's.
    interactive @1;
  }

  struct Output {
    # Names it across restarts, and names it to chooseOutput.
    identity @0 :Text;
    # What the volume's popup calls it, told apart from any other of the same name.
    name @1 :Text;
    # Whether it is a display's, over HDMI or DisplayPort, rather than the machine's own.
    display @2 :Bool;
  }
}
