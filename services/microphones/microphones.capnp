@0xd1c7a0b35e9f2846;

using Rpc = import "/base/rpc/desktop.capnp";

# The microphone service. A program opens "microphone" to record, and the bar names the ones that do.
# The system's own programs open "microphone.control" to mute the microphones and set their level,
# which no installed application may, so that none unmutes itself. See services/microphones.md.

interface Microphones {
  struct Microphone {
    # Names the microphone to `start`, and across restarts.
    identity @0 :Text;
    # What to call it, told apart from any other of the same name.
    name @1 :Text;
  }

  # The microphones there are now, a device's in the order it prefers them, and the identity of the
  # one a program that names none records from, empty with none. Generations start at 1 and move when
  # either changes; 0 reads now, and a matching generation waits for a change. One outstanding wait
  # per connection; a second returns kNotReady.
  list @0 (since :UInt32)
      -> (microphones :List(Microphone), chosen :Text, generation :UInt32);

  # Starts recording, as signed 16-bit little-endian samples at `sampleRate`, 8000 to 192000, for one
  # or two channels, in periods of `periodFrames` that last 5 to 100 milliseconds. With an empty
  # `identity` it follows the microphone the person chose, and with one it stays with that for as
  # long as there is one. A device records from one of its microphones at a time, so a program shares
  # the one another program has it record from.
  #
  # The sound goes in `pages`, `places` places of `placeSize` bytes each, which are this connection's
  # alone, charged to the caller, and may only be read. One recording a connection at a time:
  # kInvalid while it has one, or for a rate, count or length out of range. kNotFound with no
  # microphone or an identity not listed, and kNotReady if the device would not start.
  start @1 (identity :Text, sampleRate :UInt32, channels :UInt32, periodFrames :UInt32)
      -> (pages :UInt32 $Rpc.handle(pageset), placeSize :UInt32, places :UInt32);

  # Waits for the next period, and gives back the place of the last. A caller that is slow loses the
  # oldest. `position` is how many frames came before this period, lost ones included, and `time`
  # when its first was taken, in microseconds on the monotonic clock. `muted` says the person muted
  # the microphones, and the samples are zero. While a recording moves to another microphone, and
  # while the machine sleeps, it only waits longer.
  #
  # kInvalid with nothing started, kCanceled once it is stopped or no microphone is left, and
  # kTimedOut when the device stopped sending.
  next @2 () -> (place :UInt32, frames :UInt32, time :UInt64, position :UInt64, muted :Bool);

  # Stops this connection's recording, and the device with its last. Closing the connection does too.
  stop @3 () -> ();
}

interface MicrophoneControl {
  # The level, from 0 to 100, where 50 is the microphone's own and 0 silence; whether the
  # microphones are muted; and the programs recording now, as Provider.connect names them.
  # Generations are as `Microphones.list` has them.
  state @0 (since :UInt32)
      -> (level :Float64, muted :Bool, programs :List(Text), generation :UInt32);

  # Finite levels are clamped. Setting one leaves the mute as it is.
  setLevel @1 (level :Float64) -> ();
  setMuted @2 (muted :Bool) -> ();

  # Inverts the mute, and shows on the bar what it left, for a key.
  toggleMuted @3 () -> ();

  # The microphone to record from while it is connected, by its identity: kNotFound for one not
  # listed. It is saved.
  choose @4 (identity :Text) -> ();
}
