@0x86e17e74dbba9ea3;

using Rpc = import "/base/rpc/desktop.capnp";

# Low-level playback device. The current contract is stereo signed 16-bit little-endian PCM.
# See drivers/audio.md for ownership, ordering, and error semantics.
interface AudioOutput {
  # Choose a period within the inclusive minPeriodFrames..maxPeriodFrames range.
  info @0 () -> (sampleRates :List(UInt32), maxPeriodFrames :UInt32, queuePeriods :UInt32,
                 minPeriodFrames :UInt32);
  # A session's PCM-only pool, playing through the output `output` names, or the device's first
  # with an empty name; kNotFound for an output the device does not list. Map once with write-back
  # caching; stop revokes the pageset.
  configure @1 (sampleRate :UInt32, periodFrames :UInt32, output :Text)
    -> (pages :UInt32 $Rpc.handle(pageset));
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
  # The outputs the device can play through now, in the order it prefers them. Generations start at
  # 1, move whenever the list changes, and 0 reads now; a matching generation waits for a change.
  # One wait per connection; a second returns kNotReady. Disconnecting cancels the wait.
  outputs @7 (since :UInt32) -> (outputs :List(Output), generation :UInt32);

  struct Output {
    # Names the output to configure while the device is bound.
    identifier @0 :Text;
    # What a person calls it: "Speakers", "Headphones", or a monitor's name.
    name @1 :Text;
    # Names it across restarts, so a choice of it can be remembered: a display's names its monitor,
    # wherever it is connected, and a device's own output names the device.
    identity @2 :Text;
    kind @3 :OutputKind;
  }

  enum OutputKind {
    # The device's own: speakers, headphones, or a line out.
    builtIn @0;
    # A display's, over HDMI or DisplayPort.
    display @1;
  }
}
