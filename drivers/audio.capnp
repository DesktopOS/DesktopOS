@0x86e17e74dbba9ea3;

# Low-level playback device. The current contract is stereo signed 16-bit little-endian PCM.
# See drivers/audio.md for ownership, ordering, and error semantics.
interface AudioOutput {
  info @0 () -> (sampleRates :List(UInt32), maxPeriodFrames :UInt32, queuePeriods :UInt32);
  configure @1 (sampleRate :UInt32, periodFrames :UInt32) -> ();
  # Exactly one period of interleaved PCM. Replies when the device consumes the buffer;
  # latencyFrames is the device's reported remaining playback latency, not an audible fence.
  write @2 (pcm :Data) -> (latencyFrames :UInt32);
  start @3 () -> ();
  # Discards queued playback and relinquishes ownership. Configure again before writing.
  stop @4 () -> ();
}
