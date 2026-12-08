# Booting from the internal disk: what remains (proposal)

This is a plan, not a description of the tree. A PC installs the build it is
running onto an internal disk with `sysinstall` and boots from it; that is
described in [boot.md](boot.md#installing-to-a-disk) and tested under QEMU by
`tools/run.py test x86_64 --headless --install`. The laptop runs from its SSD
this way, and updates itself with `sysinstall --update`. What follows is not done.

## Where the boot came from

With identical copies of the system volume on the SSD and on a stick, the
namespace uses the first found. That could be the stick, so pulling the stick
would stop the system. The loader already records the unique GUID of the
partition it was read from, which `systemBootSource` reports (see
[falling back](boot.md#falling-back)). What remains is for the namespace to prefer,
in order: a RAM disk, then a copy on the disk the loader came from, then anything
else, using the partition identity `VolumeRegistry.describe` reports.

A network boot with the same build installed on the SSD needs none of this, since
the RAM disk already wins.

## Smaller gaps

- **The firmware boot entry.** Runtime variable services in the kernel would let
  `sysinstall` make the `Boot####` entry itself instead of leaving it to
  `efibootmgr` from Linux.
- **Raw access.** A program given `volumes`, which only the system grants, can open or claim
  any partition, the running system's and the boot partitions included. Changing a
  disk's partitions takes `volumes:partition` as well.
- **A refused page faults a mapping's writer.** `write` copies into a file's pages
  with `pagesetWrite` ([files.cpp](../library/base-cpp/files.cpp)), so a page the
  file system refuses is an error from `write`. A program that stores into a file
  through `mmap` takes a page fault instead.
- **Tests.** The `--install` test installs twice, the second time into the other
  slot from the second boot, and its third boot falls back to the build the first
  install wrote, but no boot starts what the second install wrote.
- **Updating only what changed.** A fetched build whose seal is already in a slot
  but whose kernel differs is installed whole, into the other slot. Writing only
  the EFI system partition would do, since that slot already holds its volume.
