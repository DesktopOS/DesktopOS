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
  # caching; stop revokes the pageset. latencyFrames estimates how long a frame with nothing queued
  # before it takes to be heard, such as what Bluetooth headphones hold, or is 0.
  configure @1 (sampleRate :UInt32, periodFrames :UInt32, output :Text)
    -> (pages :UInt32 $Rpc.handle(pageset), latencyFrames :UInt32);
  # Consumes a writable lease. The buffer becomes available again when this call finishes.
  # latencyFrames estimates how long the last frame queued takes to be heard; it is not an audible
  # fence.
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
  # The volume of the output the caller's session plays through, for an output whose `volume` is
  # true: decibels below its loudest, which is 0, applied after the device's own processing. Above 0
  # is 0, and below the output's range its quietest; NaN returns kInvalid. The output keeps it
  # across sessions until it is set again, and plays at 0 dB until it first is, or at the volume it
  # keeps itself (`volume`).
  setVolume @8 (decibels :Float32) -> ();
  # The volume of an output whose `volume` is true and which keeps one itself, as Bluetooth
  # headphones do, whether or not anything plays: negative infinity for silence. Generations start
  # at 1, move when the volume is changed on the device rather than through setVolume, and 0 reads
  # now; a matching generation waits for a change. One wait per connection; a second returns
  # kNotReady. kNotFound while the device lists no such output, which ends a wait too.
  volume @9 (since :UInt32) -> (decibels :Float32, generation :UInt32);

  struct Output {
    # Names the output to configure while the device is bound.
    identifier @0 :Text;
    # What a person calls it: "Speakers", "Headphones", or a monitor's or a Bluetooth device's name.
    name @1 :Text;
    # Names it across restarts, so a choice of it can be remembered: a display's names its monitor,
    # wherever it is connected, a Bluetooth device's its address, and a device's own output names
    # the device.
    identity @2 :Text;
    kind @3 :OutputKind;
    # Whether it takes its volume through setVolume, after the device's own processing, which
    # samples turned down before it would change: a compressor raises quiet input.
    volume @4 :Bool;
  }

  enum OutputKind {
    # The device's own: speakers, headphones, or a line out.
    builtIn @0;
    # A display's, over HDMI or DisplayPort.
    display @1;
    # Bluetooth headphones or a speaker, listed while they are connected.
    bluetooth @2;
  }
}
