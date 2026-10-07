# Booting from the internal disk: what remains (proposal)

This is a plan, not a description of the tree. A PC installs the build it is
running onto an internal disk with `sysinstall` and boots from it; that is
described in [boot.md](boot.md#installing-to-a-disk) and tested under QEMU by
`tools/run.py test x86_64 --headless --install`. What follows is not done.

## On the laptop

Nothing has installed to the laptop's SSD yet. Back up its EFI system partition
from Linux first (`sudo dd if=/dev/nvme0n1p1 of=esp.img`): the FAT service has so
far written only to volumes this tree made, and the install is its first write to
a Linux-made FAT32 volume holding other systems' files, where it creates a long
name (`DesktopOS`) and renames a directory.

## Where the boot came from

With identical copies of the system volume on the SSD and on a stick, the
namespace uses the first found. That could be the stick, so pulling the stick
would stop the system. The fix is for the loader to record where it booted from:

- `BootInfo` gains the partition GUID from the loaded image's `HardDrive`
  device path node, or nothing for a network boot.
- The kernel publishes it.
- The namespace prefers, in order: a RAM disk, then a copy on the disk the loader
  came from, then anything else, using the partition identity
  `VolumeRegistry.describe` reports.

A network boot with the same build installed on the SSD needs none of this, since
the RAM disk already wins.

## Smaller gaps

- **The firmware boot entry.** Runtime variable services in the kernel would let
  `sysinstall` make the `Boot####` entry itself instead of leaving it to
  `efibootmgr` from Linux.
- **Raw access.** Any program can open or claim any partition through
  `VolumeRegistry`. Restricting that to a right is separate work.
- **A refused write kills the writer.** Files are written through mappings, so
  when a file system refuses to write a page back, the program that wrote it takes
  a page fault rather than an error from `write` or `fsync`. `sysinstall` met this
  when an NVMe read timed out under it.
- **Tests.** The two-boot test installs twice, the second time into the other
  slot from the second boot, but never boots what the second install wrote. A
  third boot would check that, and that the first build still boots when the ESP
  is left unchanged.
- **Updating only what changed.** A fetched build whose seal is already in a slot
  but whose kernel differs is installed whole, into the other slot. Writing only
  the EFI system partition would do, since that slot already holds its volume.
