@0x95714739fd0a4d98;

using Rpc = import "/base/rpc/desktop.capnp";

# Application playback, reached through the "audio" service. One stream per connection.
# Input is interleaved signed 16-bit little-endian PCM. See services/audio.md.
interface Audio {
  configure @0 (sampleRate :UInt32, channels :UInt32)
    -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64,
        maxFrames :UInt32, queueBuffers :UInt32, outputRate :UInt32);
  acquire @1 () -> (buffer :UInt32, lease :UInt64, offset :UInt64, capacityFrames :UInt32);
  # Consumes the lease. Completion means the mixer has finished reading this input range.
  submit @2 (buffer :UInt32, lease :UInt64, frames :UInt32) -> ();
  discard @3 (buffer :UInt32, lease :UInt64) -> ();
  # Linear gain in Q16: 0 is mute, 65536 is unity. Applies to samples mixed after the call.
  volume @4 (gain :UInt32) -> ();
  # Waits for accepted input to be mixed and its output consumed by the device.
  # New acquire/submit calls are refused while draining. Not an audible playback fence.
  drain @5 () -> ();
  # Cancels unread input and drains, revokes the input pool. Already mixed output may still play.
  stop @6 () -> ();
}
