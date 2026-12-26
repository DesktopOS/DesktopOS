@0xa6aed26f6e44f60a;

# What a GPU's driver does for the sound its displays play, where another driver has the sound
# hardware: Intel's, whose monitors' codec is part of the display engine but answers on the audio
# controller's link. Served as the "display-audio" class; see
# drivers/intelgpu/README.md#a-monitors-sound.
interface DisplayAudio {
  # Whether the caller needs the codec powered, and with `wake`, woken so that it announces itself
  # on its link. A connection that ends needs neither. kNotReady while the display sleeps with the
  # machine: ask again once it has woken, which gives back what the caller held.
  power @0 (on :Bool, wake :Bool) -> ();

  # The monitors that are lit now and take two channels of LPCM at 48 kHz, by port. Generations
  # start at 1, move whenever the list changes, and 0 reads now; a matching generation waits for a
  # change. One wait per connection; a second returns kNotReady. Disconnecting cancels the wait.
  monitors @1 (since :UInt32) -> (monitors :List(Monitor), generation :UInt32);

  struct Monitor {
    # The port it is on, counted from the display engine's port A.
    port @0 :UInt8;
    # The name its EDID gives, or its connector's.
    name @1 :Text;
    # Its maker and product, "DEL-D070".
    model @2 :Text;
    # Moves each time it is lit again, which empties what the codec's pin was set to.
    lit @3 :UInt32;
  }
}
