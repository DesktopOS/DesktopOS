# Installing to the internal disk (proposal)

This is a plan, not a description of the tree. What exists today is described in
[services/storage.md](../services/storage.md#the-system-and-home-volumes) and
[boot.md](boot.md):

- The system volume is chosen by its seal, preferring a RAM disk among
  identical copies, and another build's is an ordinary volume.
- `home=` names the home volume. Removing it withdraws `/Home` without stopping
  the system.
- `tools/mkdesktopfs.py --uuid random` formats a partition in place, from Linux
  or macOS.
- The [NVMe driver](../drivers/README.md#nvme) is in the boot archive, and Volumes
  reads partition tables on disks with 512- to 4096-byte blocks. So a home on a
  partition of the laptop's SSD, which it shares with Linux, works today.
- Every recognized volume is mounted under `/Volumes` as writable as its device
  allows, Linux's EFI system partition included. That is a decision, not a gap.
- A desktopfs volume may be smaller than its partition; only a partition smaller
  than the volume is refused (`DesktopFormat` in
  [desktopformat.cpp](../services/desktopfs/desktopformat.cpp)).

The goal: while network booted, run one command that copies the running build
onto the SSD, so that the next boot comes from the SSD with no network. An update
is the same command, run from a network boot of the newer build.

## The installed layout

- **The EFI system partition is Linux's.** The loader, `Kernel`, `Boot.img` and
  `CommandLine.txt` go in `\EFI\DesktopOS\`. `\EFI\BOOT\BOOTX64.EFI` is the
  firmware's fallback path, which Linux's own installation may be using, so the
  installer leaves it alone unless told the disk is ours alone.
- **System slots.** Two partitions of at least the system volume's size (64 MiB
  today; 256 MiB each leaves room), created empty from Linux and given the GPT
  partition name `DesktopOS System`:

  ```sh
  sudo sgdisk -n 0:0:+256M -c 0:"DesktopOS System" /dev/nvme0n1
  ```

  The seal already decides which volume is the system volume, so two builds'
  volumes can sit side by side and `Boot.img` picks one. The installer writes the
  slot that the installed `Boot.img` does *not* name, and changes the ESP last,
  so the installed build keeps booting until the new one is complete. With one
  slot the installer overwrites it, and the SSD cannot boot until it finishes;
  recovering from that is another network boot.
- **The home** stays the partition `home=` names today. The installer carries
  the running command line over, so a network boot with a persistent home
  installs a system that uses the same home.

## How the running system reaches the boot files

A network boot reads `BOOTX64.EFI`, `Kernel` and `Boot.img` over TFTP and keeps
none of them as files. `Boot.img` cannot live on the system volume, since it
names that volume's seal, and the kernel's ELF file is not retained once its
segments are placed.

`ninja netboot` will serve a third RAM disk, `RamDisk2.img`: the build's boot
partition, a FAT volume holding exactly the files the loader fetched. It costs
about 9.4 MB more transfer (half a second at the laptop's measured 20 MB/s) and
as much memory, and needs no change to the loader, kernel or any service. The
running system mounts it under `/Volumes` like any other volume.

The installer finds the boot files by the seal, not by a label: the FAT volume
whose `Boot.img` names the seal of the running `/Desktop`. The same rule finds a
stick's ESP when booted from a stick, so installing from a stick works too.

Handing the files from the loader to the kernel was the alternative. It needs
new `BootInfo` fields, a kernel device and a service to serve them, and the loader
would have to keep the kernel's file as well as placing it.

## The loader reads files beside itself

The loader reads `Kernel`, `Boot.img`, `CommandLine.txt`, `RamDisk0.img` to
`RamDisk3.img` and writes `BootLog.txt` in the directory of its own image, from
`EFI_LOADED_IMAGE_PROTOCOL.FilePath`, rather than from `\Desktop\System\`. A
network boot already works this way, taking the boot file's directory from the
DHCP reply. So `\EFI\DesktopOS\BOOTX64.EFI` reads `\EFI\DesktopOS\Kernel`, and a
stick's `\EFI\BOOT\BOOTX64.EFI` reads `\EFI\BOOT\Kernel`.

This moves the files on sticks and `Boot.disk`: `mkfatimage` invocations in
[meson.build](../meson.build), the `mcopy` path in `tools/run.py`,
`tools/deploy.py`, and the command-line and kept-log documentation. A stick
written before must be rewritten.

## Volumes: partition identity and exclusive access

- **`VolumeRegistry.describe`** reports, beside the medium, the disk a partition
  is on, the partition scheme, and for GPT the partition's unique GUID, type GUID
  and name. The installer finds slots by name and the ESP by type
  (`C12A7328-F81F-11D2-BA4B-00A0C93EC93B`) on the same disk. The unique GUID is
  what Linux shows as `PARTUUID`, so a slot can also be named explicitly.
- **`VolumeRegistry.claim`** returns a Block channel for a partition and
  withdraws the partition from the membership `watch` reports for as long as the
  channel is open. The VFS sees it removed and withdraws its mount through the
  surprise-removal path, so no filesystem is caching blocks that are being
  rewritten beneath it (see
  [block cache and removable media](../services/storage.md#block-cache-and-removable-media)).
  Closing the channel restores it, and the VFS probes what was written.

Any program can already open any partition for writing through
`VolumeRegistry.open`; `claim` does not change that. Restricting raw access to a
right is a separate gap.

## The installer

`install`, a program in `/Desktop/Apps` beside the statistics utilities.

```sh
install --list
install [--slot PARTUUID] [--command-line TEXT] [--removable] [--dry-run]
```

`--list` prints every partition: its disk, medium, size, GPT name and unique
GUID, what is on it, and which is the running system volume, the home, an ESP, a
slot, and which slot the installed `Boot.img` names.

An install:

1. **Finds its sources.** The running system volume is the source of the mount at
   `/Desktop`. The boot files come from the FAT volume whose `Boot.img` names its
   seal.
2. **Chooses its targets.** The slot is `--slot`, else the `DesktopOS System`
   partition the ESP's installed `Boot.img` does not name. The ESP is the one on
   the slot's disk.
3. **Refuses** a slot that is on a RAM disk, holds the running system volume or
   the home, is smaller than the volume, or holds anything but nothing or a
   sealed desktopfs volume.
4. **Writes the slot.** It claims the slot, copies the volume's own block count
   from its superblock, not the whole source partition, flushes, reads it back and
   compares, and releases the claim.
5. **Writes the ESP.** It writes `\EFI\DesktopOS.new\` with `BOOTX64.EFI`,
   `Kernel`, `Boot.img`, and `CommandLine.txt` holding `--command-line` or else
   the running command line (`systemCommandLine`), flushes, and reads it back.
   Then it removes `\EFI\DesktopOS.old\`, renames `\EFI\DesktopOS\` to it, and
   renames `\EFI\DesktopOS.new\` into place. FAT's rename refuses to replace, so
   the directory swap is the smallest window available: a stop between the two
   renames leaves no `\EFI\DesktopOS\`, the firmware moves on to its next boot
   entry, and a network boot recovers. `--removable` also writes
   `\EFI\BOOT\BOOTX64.EFI` and its files, for a disk nothing else boots from.
6. **Says what is left:** the firmware boot entry, if none names
   `\EFI\DesktopOS\BOOTX64.EFI`.

`--dry-run` does steps 1 to 3 and prints what 4 and 5 would write.

## The firmware boot entry

The kernel does not call UEFI runtime services, so the installer cannot create a
`Boot####` variable. Create it once from Linux:

```sh
sudo efibootmgr --create --disk /dev/nvme0n1 --part 1 --label DesktopOS \
  --loader '\EFI\DesktopOS\BOOTX64.EFI'
```

Every later install keeps that path, so the entry stays valid. The firmware's
one-time boot menu can also select the file. Runtime variable services in the
kernel would remove this step and are a separate piece of work.

## Where the boot came from

With identical copies of the system volume on the SSD and on a stick, the
namespace uses the first found. That could be the stick, so pulling the stick
would stop the system. The fix is for the loader to record where it booted from:

- `BootInfo` gains the partition GUID from the loaded image's `HardDrive`
  device path node, or nothing for a network boot.
- The kernel publishes it.
- The namespace prefers, in order: a RAM disk, then a copy on the disk the loader
  came from, then anything else, using the partition identity `describe` reports.

A network boot with the same build installed on the SSD needs none of this, since
the RAM disk already wins.

## Testing

- **QEMU, two boots.** `tools/run.py --network` with a blank NVMe disk attached,
  partitioned as the laptop's will be: an ESP and two slots. The first boot's
  suite runs `install --removable`, since edk2's fresh variable store names no
  boot entry, and stops. The second boot has no network and that disk alone, and
  passes the suite. A third boot, installing again, checks that the other slot is
  chosen and that the first still boots if the ESP is left unchanged.
- **The suite** checks the refusals: a RAM-disk slot, the running system volume's
  partition, and a slot too small.
- **The laptop.** Back up the ESP from Linux first (`sudo dd if=/dev/nvme0n1p1
  of=esp.img`). The FAT driver has so far written only to volumes this tree made;
  this is its first write to a Linux-made FAT32 volume holding other systems'
  files, and it has to create a long name (`DesktopOS`) and rename a directory
  there.

## Phases

Each is tested and committed on its own.

1. The loader reads files beside itself; sticks, `Boot.disk`, `run.py` and
   `deploy.py` follow. The suite on both device sets, `--ram-disk` and
   `--network`.
2. `VolumeRegistry.describe` reports partition identity, and `claim` withdraws a
   partition while held. Suite tests for both.
3. `ninja netboot` serves the boot partition as `RamDisk2.img`.
4. `install --list`, then the write path, and the two-boot QEMU test.
5. The laptop: `efibootmgr`, an install, and a boot from the SSD.
6. Where the boot came from.
