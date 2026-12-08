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
  # sharing an endpoint would read each other's replies. It is a window the disk's driver serves
  # (Block.openWindow), so its transfers do not pass through this service.
  open @1 (name :Text) -> (volume :UInt32 $Rpc.handle(channel));

  # Generation zero returns immediately. A current generation waits until disk membership changes,
  # then returns the complete current set so additions and removals cannot be missed.
  watch @2 (generation :UInt64) -> (generation :UInt64, volumes :List(Text));

  # Where the named partition is, as its disk's partition table records it. kNotFound if no
  # partition has the name.
  describe @3 (name :Text) -> (description :Description);

  # A channel speaking Block, like open, that is the only way to reach the partition while it is
  # held. The partition leaves the membership list and watch report, so the VFS withdraws its mount
  # as it would a removed disk's, and channels opened earlier fail with kCanceled from then on.
  # Closing the channel returns the partition under a new name, which the VFS probes afresh, so it
  # sees what the holder wrote rather than what it had cached.
  #
  # For rewriting a partition whole, as installing a system volume does. kNotFound if no partition
  # has the name.
  claim @4 (name :Text) -> (volume :UInt32 $Rpc.handle(channel));

  # Every disk, whether or not it holds partitions, in enumeration order.
  disks @5 () -> (disks :List(Disk));

  # Replaces a disk's partition table with one holding exactly `partitions`. Only a caller given
  # `volumes:partition` may ask; another gets kAccessDenied.
  #
  # A partition the disk already has is named by its unique GUID. It has to start where it does and
  # be no shorter: nothing is moved or made smaller. Its name, its type and its end may change. Its
  # channels stay open, each as long as it was when it was opened. One that is not named goes, and
  # its channels fail with kCanceled from then on, as they do when it is claimed. One with no unique
  # GUID is new: it is given one, and is empty, whatever its blocks held before.
  #
  # With `fresh`, every partition the disk has goes, and the table is a new GUID partition table.
  # That is the only change a disk without one that this reads can be given.
  #
  # `table` is the one Disk gave, so a layout worked out from a table that has since changed is
  # refused. kNotFound if no disk has the name; kNotReady if the table has changed since; kBusy if a
  # partition that would go is claimed, or the disk's table is being changed; kNoCall for a disk
  # that cannot be written; and kInvalid for a layout the disk cannot have, which the log explains.
  layOut @6 (disk :Text, table :UInt64, fresh :Bool, partitions :List(Entry)) -> ();

  # A channel speaking Block, read only, over the whole of a disk: what a disk with no partitions
  # holds, which may be a file system in all of it, has no partition to open. kNotFound if no disk
  # has the name.
  openDisk @7 (disk :Text) -> (disk :UInt32 $Rpc.handle(channel));
}

enum Scheme {
  # A master boot record, as the test media and many removable disks carry.
  mbr @0;

  # A GUID partition table, which UEFI firmware boots from.
  gpt @1;

  # No table, as on blank or unformatted media.
  none @2;

  # A table this does not read, or a disk whose blocks are of a size whose tables are not read.
  unknown @3;
}

struct Description {
  # What kind of device the partition is on: its disk's Block medium.
  medium @0 :Block.Medium;

  # The disk's name in the Device Manager's block class, such as `block/0`, so partitions on one
  # disk can be told from those on another.
  disk @1 :Text;

  scheme @2 :Scheme;

  # Where the partition is on its disk, in the disk's blocks.
  firstBlock @3 :UInt64;
  blockCount @4 :UInt64;
  blockSize @5 :UInt32;

  # The MBR partition type byte. Zero for a GPT partition.
  mbrType @6 :UInt8;

  # For a GPT partition: its type GUID, its unique GUID (what Linux calls PARTUUID) and its name,
  # the GUIDs in lowercase canonical form, such as `c12a7328-f81f-11d2-ba4b-00a0c93ec93b` for an
  # EFI system partition. Empty for an MBR partition.
  typeGuid @7 :Text;
  uniqueGuid @8 :Text;
  name @9 :Text;

  # What the disk calls itself, for a person to know it by: its Block model, which a virtual disk
  # and a RAM disk have none of.
  model @10 :Text;
}

# One disk, as a whole.
struct Disk {
  # Its name in the Device Manager's block class, as Description.disk gives it.
  name @0 :Text;

  medium @1 :Block.Medium;
  model @2 :Text;
  blockSize @3 :UInt32;
  blockCount @4 :UInt64;
  readOnly @5 :Bool;

  # What kind of table it has: `none` for a disk with no table, and `unknown` for one whose table
  # this does not read.
  scheme @6 :Scheme;

  # The blocks partitions can take: from firstUsable up to, but not including, endUsable. Those of
  # a new table for a disk that has none. Both zero for a disk too small for one.
  firstUsable @7 :UInt64;
  endUsable @8 :UInt64;

  # Changes whenever its table does, for layOut.
  table @9 :UInt64;
}

# One partition of a layout.
struct Entry {
  # GUIDs in canonical form.
  uniqueGuid @0 :Text;
  typeGuid @1 :Text;
  name @2 :Text;
  firstBlock @3 :UInt64;
  blockCount @4 :UInt64;
}
