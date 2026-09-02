@0x81e22b68442b555e;

using Rpc = import "/base/rpc/desktop.capnp";

# What the partitions of every disk on this machine are called, and how to reach one.
#
# A volume speaks the Block class in drivers/block.capnp and nothing else: it is a disk with a
# beginning and an end, and a caller that has one cannot address a sector outside it. So there is no
# volume interface here -- what a volume is, is where a Block channel comes from.
interface VolumeRegistry {
  # Every partition found, in the order the disks were enumerated. Names are `volume/0`, `volume/1`,
  # the way the Device Manager names `block/0` -- a position rather than a description, because a
  # partition table says nothing about what is in a partition.
  list @0 () -> (volumes :List(Text));

  # A channel speaking Block, addressed within the named partition. kNotFound is a name nothing
  # answers to.
  #
  # A channel of its own for every caller, for the reason the Loader's ServiceRegistry gives: a
  # channel end is one endpoint, and two callers holding it would read each other's replies.
  open @1 (name :Text) -> (volume :UInt32 $Rpc.handle(channel));

  # Generation zero returns immediately. A current generation waits until disk membership changes,
  # then returns the complete current set so additions and removals cannot be missed.
  watch @2 (generation :UInt64) -> (generation :UInt64, volumes :List(Text));
}
