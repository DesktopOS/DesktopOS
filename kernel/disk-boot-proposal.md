# Booting from the internal disk (proposal)

This is a plan, not a description of the tree. What exists today is described in
[services/storage.md](../services/storage.md#the-system-and-home-volumes) and
[boot.md](boot.md):

- The system volume is chosen by identity and seal, preferring a RAM disk among
  identical copies, and another build's is an ordinary volume.
- `home=` names the home volume. Removing it withdraws `/Home` without stopping
  the system.
- `tools/mkdesktopfs.py --uuid random` formats a partition in place, from Linux
  or macOS.

What remains is reaching the laptop's NVMe SSD, which it shares with Linux, and
then booting from it.

## 1. An NVMe driver

`drivers/nvme`, bound to PCI class `01:08:02`: one admin queue pair and one I/O
queue pair, MSI-X or MSI interrupts through the PCI bus library, and the Block
interface with the `nvme` medium. QEMU's `-device nvme` tests it. It belongs in
the `--hardware` device set on x86-64, where the SSD is what the laptop has.

It belongs in the boot archive only once the system volume can be on the SSD
(step 3). A home volume on it attaches after the rescan like any late volume.

Volumes reads partition tables only on disks with 512-byte logical blocks. An
NVMe namespace may be formatted with 4096-byte blocks, where the GPT header is at
byte 4096, so that restriction has to go with this step.

## 2. Unnamed volumes on internal disks

Every recognized volume is mounted under `/Volumes` as writable as its device
allows. Once the SSD is reachable, that includes Linux's EFI system partition.
**Open decision:** mount volumes read-only unless something names them (`home=`,
or a later setting), or read-only only on non-removable media. Either needs the
Block medium, which exists, and possibly a removable flag.

## 3. Booting from the SSD

- **The EFI system partition.** Share Linux's rather than add a second. The
  loader and its files go in `\EFI\DesktopOS\`, and the loader reads `Kernel`,
  `Boot.img` and `CommandLine.txt` from its own directory rather than from
  `\Desktop\System\` at the volume root. The loader knows its directory from
  `EFI_LOADED_IMAGE_PROTOCOL.FilePath`. A firmware boot entry, made with
  `efibootmgr` from Linux, or the firmware's boot menu, selects it.
- **The system partition.** A partition holding the sealed volume, written from
  `Desktop.img` at its partition offset. The archive names that volume's seal, so
  the partition and the files in `\EFI\DesktopOS\` must always be written
  together.
- **An install tool.** `tools/install.py`, run on Linux from a checkout and a
  build copied to it: it copies the loader, kernel and archive to the ESP
  directory, writes the system partition, and puts `home=` on the command line.
  An update is the same command. This matches formatting the home from Linux,
  and needs nothing new in the OS.

## 4. Where the boot came from

With identical copies of the system volume on the SSD and on a stick, the
namespace uses the first found. That could be the stick, so pulling the stick
would stop the system. The fix is for the loader to record where it booted from:

- `BootInfo` gains the partition GUID from the loaded image's `HardDrive`
  device path node, or nothing for a network boot.
- The kernel publishes it.
- Volumes reports each partition's unique GUID and disk.
- The namespace prefers, in order: a RAM disk, then a copy on the disk the loader
  came from, then anything else.

This also lets the test suite learn whether there is a boot partition, instead of
being told `bootvolume=none`.
