@0x86e17e74dbba9ea3;

using Rpc = import "/base/rpc/desktop.capnp";

# Low-level playback device. The current contract is stereo signed 16-bit little-endian PCM.
# See drivers/audio.md for ownership, ordering, and error semantics.
interface AudioOutput {
  # A submission is a whole number of `periodFrames`, up to `bufferFrames`, and each may be of another
  # length than the last. A session has `buffers` buffers.
  info @0 () -> (sampleRates :List(UInt32), periodFrames :UInt32, bufferFrames :UInt32,
                 buffers :UInt32);
  # A session's PCM-only pool, playing through the output `output` names, or the device's first
  # with an empty name; kNotFound for an output the device does not list. Map once with write-back
  # caching; stop revokes the pageset. latencyFrames estimates how long a frame with nothing queued
  # before it takes to be heard, such as what Bluetooth headphones hold, or is 0. While it plays, a
  # submission follows the last without a gap if at least `reserveFrames` are still to be played.
  configure @1 (sampleRate :UInt32, output :Text)
    -> (pages :UInt32 $Rpc.handle(pageset), latencyFrames :UInt32, reserveFrames :UInt32);
  # Consumes a writable lease. The buffer becomes available again when this call finishes.
  # latencyFrames estimates how long the last frame queued takes to be heard; it is not an audible
  # fence. lateFrames is how much silence the device played before these frames because they came too
  # late to follow the last ones, or is 0. Virtio's sound device does not say, and always answers 0.
  submit @2 (buffer :UInt32, lease :UInt64, frames :UInt32)
    -> (latencyFrames :UInt32, lateFrames :UInt32);
  start @3 () -> ();
  # Discards queued playback and relinquishes ownership. Configure again before writing.
  stop @4 () -> ();
  # A writable range in the configured pool, of `bufferFrames`. Initialize what is submitted.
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
    # wherever it is connected, a Bluetooth device's its address, a USB device's its maker and
    # product, and a device's own output names the device.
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
    # A USB device's speakers, line out or digital output, listed while it is connected.
    usb @3;
    # Headphones or a headset on USB, listed while they are connected.
    usbHeadphones @4;
  }
}

# Low-level recording device, which one driver may offer beside AudioOutput under a class of its own.
# It has stereo signed 16-bit little-endian PCM too; a single microphone sounds the same on both
# sides. See drivers/audio.md#recording.
interface AudioInput {
  # Choose a period within the inclusive minPeriodFrames..maxPeriodFrames range.
  info @0 () -> (sampleRates :List(UInt32), minPeriodFrames :UInt32, maxPeriodFrames :UInt32);

  # The inputs the device can record from now, in the order it prefers them, which may be none.
  # Generations and waiting are as AudioOutput.outputs has them.
  inputs @1 (since :UInt32) -> (inputs :List(Input), generation :UInt32);

  # Records from the input `input` names, or the device's first with an empty name. Sound goes in
  # `pages`, `places` places of `placeSize` bytes each, which the caller may read; every session has
  # its own. One connection records at a time: kBusy for another, and kInvalid for a rate or period
  # out of info's range or a connection already recording. kNotFound for an input not listed, and
  # kNotReady if the device would not start.
  start @2 (input :Text, sampleRate :UInt32, periodFrames :UInt32)
    -> (pages :UInt32 $Rpc.handle(pageset), placeSize :UInt32, places :UInt32);

  # Waits for the next period, and gives back the place of the one the previous call answered. A
  # caller that is slow loses the oldest ones. `position` is how many frames were recorded before
  # the place's first, lost ones included, so a gap says how many are missing. `time` is when the
  # first was taken, in microseconds on the monotonic clock. A suspend of the machine only makes it
  # wait longer. One call waits at a time; another answers kNotReady.
  #
  # kInvalid when the connection is not recording, kCanceled once it stops or the device is gone,
  # and kTimedOut when the device stopped sending.
  next @3 () -> (place :UInt32, frames :UInt32, time :UInt64, position :UInt64);

  # Stops recording. Closing the connection does too.
  stop @4 () -> ();

  struct Input {
    # Names the input to start while the device is bound.
    identifier @0 :Text;
    # What a person calls it: "Microphone", or "Headset microphone" for one plugged in.
    name @1 :Text;
    # Names it across restarts, so a choice of it can be remembered.
    identity @2 :Text;
    kind @3 :InputKind;
  }

  enum InputKind {
    # The device's own, or one plugged into it.
    wired @0;
    # A Bluetooth headset's, listed while it is connected. While it records, the headset plays what it
    # is given as in a call.
    bluetooth @1;
    # A USB headset's, listed while it is connected.
    usbHeadset @2;
    # A headset's in a jack that has a device to itself, listed while it is plugged in.
    headset @3;
  }
}
