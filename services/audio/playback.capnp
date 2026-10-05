@0x95714739fd0a4d98;

using Rpc = import "/base/rpc/desktop.capnp";

# Application playback, reached through the "audio" service. One stream per connection.
# Input is interleaved signed 16-bit little-endian PCM. See services/audio.md.
interface Audio {
  configure @0 (sampleRate :UInt32, channels :UInt32)
    -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64,
        maxFrames :UInt32, queueBuffers :UInt32, outputRate :UInt32,
        outputPeriodFrames :UInt32);
  acquire @1 () -> (buffer :UInt32, lease :UInt64, offset :UInt64, capacityFrames :UInt32);
  # Consumes the lease. Completion means the mixer has finished reading this input range;
  # private resampler history may still contribute to future output.
  submit @2 (buffer :UInt32, lease :UInt64, frames :UInt32) -> ();
  discard @3 (buffer :UInt32, lease :UInt64) -> ();
  # Linear gain in Q16: 0 is mute, 65536 is unity. Applies to samples mixed after the call.
  volume @4 (gain :UInt32) -> ();
  # Waits for accepted input and its finite resampler tail to be mixed and consumed by the device.
  # New acquire/submit calls are refused while draining. Not an audible playback fence.
  drain @5 () -> ();
  # Cancels unread input and drains, revokes the input pool. Already mixed output may still play.
  stop @6 () -> ();
  # Master output volume, a linear percentage from 0 (mute) to 100 (unity), independent of streams
  # and available without a device or configured stream. Generations start at 1; 0 reads now.
  # A matching generation waits for a change. One outstanding wait per connection; a second
  # returns kNotReady. Disconnection cancels the wait.
  masterVolume @7 (since :UInt32) -> (percent :Float64, generation :UInt32);
  # Applies before final S16 saturation to samples mixed after this call. Already submitted output
  # is unchanged. Saves system.audio.volume one second after the last change. Finite values are
  # clamped to 0..100; NaN and infinity return kInvalid.
  setMasterVolume @8 (percent :Float64) -> ();
  # Moves the current master percentage to the next multiple of 10 above or below it, within
  # 0..100. Applied atomically in service request order, with the same persistence and playback
  # semantics as setMasterVolume. Requires neither a configured stream nor an output device.
  stepMasterVolume @9 (up :Bool) -> ();
}
