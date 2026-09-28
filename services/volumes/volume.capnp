@0x81e22b68442b555e;

using Rpc = import "/base/rpc/desktop.capnp";
using Block = import "/block.capnp";

# What the partitions of every disk on this machine are called, and how to reach one.
#
# A volume speaks the Block class in drivers/block.capnp and nothing else: it is a disk with a
# beginning and an end, and a caller that has one cannot address a sector outside it. So there is no
# volume interface here -- what a volume is, is where a Block channel comes from.
interface VolumeRegistry {
  # Every partition found, in disk enumeration order. Names are `volume/0`, `volume/1`, like the
  # Device Manager's `block/0`: positions rather than descriptions, since a partition table says
  # nothing about a partition's contents.
  list @0 () -> (volumes :List(Text));

  # A channel speaking Block, addressed within the named partition. kNotFound if no partition has
  # the name.
  #
  # Each caller gets its own channel, for the reason the Loader's ServiceRegistry gives: two callers
  # sharing an endpoint would read each other's replies.
  open @1 (name :Text) -> (volume :UInt32 $Rpc.handle(channel));

  # Generation zero returns immediately. A current generation waits until disk membership changes,
  # then returns the complete current set so additions and removals cannot be missed.
  watch @2 (generation :UInt64) -> (generation :UInt64, volumes :List(Text));

  # What kind of device the named partition is on, its disk's Block medium. kNotFound if no
  # partition has the name.
  describe @3 (name :Text) -> (medium :Block.Medium);
}
