@0x86e17e74dbba9ea3;

using Rpc = import "/base/rpc/desktop.capnp";

# Low-level playback device. The current contract is stereo signed 16-bit little-endian PCM.
# See drivers/audio.md for ownership, ordering, and error semantics.
interface AudioOutput {
  # Choose a period within the inclusive minPeriodFrames..maxPeriodFrames range.
  info @0 () -> (sampleRates :List(UInt32), maxPeriodFrames :UInt32, queuePeriods :UInt32,
                 minPeriodFrames :UInt32);
  # A session's PCM-only pool. Map once with write-back caching; stop revokes the pageset.
  configure @1 (sampleRate :UInt32, periodFrames :UInt32)
    -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64);
  # Consumes a writable lease. The buffer becomes available again when this call finishes.
  # latencyFrames estimates remaining playback latency, not an audible fence.
  submit @2 (buffer :UInt32, lease :UInt64, frames :UInt32) -> (latencyFrames :UInt32);
  start @3 () -> ();
  # Discards queued playback and relinquishes ownership. Configure again before writing.
  stop @4 () -> ();
  # A writable range in the configured pool. Initialize the full period before submitting.
  acquire @5 () -> (buffer :UInt32, lease :UInt64, offset :UInt64, capacityFrames :UInt32);
  # Returns a lease that has not been submitted. It cannot discard an in-flight buffer.
  discard @6 (buffer :UInt32, lease :UInt64) -> ();
}
