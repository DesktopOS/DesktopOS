#!/usr/bin/env python3
"""Compose one bootable GPT disk from volumes that are already built.

A machine booting from a single device needs its EFI system partition and its
volumes on that device. This writes the partition table and copies the volumes
tools/mkdesktopfs.py already built rather than rebuilding them; each of those images
is a disk with one partition at an offset, so the volume inside it is copied.

    tools/mkdiskimage.py --output Desktop.usb \\
        --entry /EFI/BOOT/BOOTX64.EFI BOOTX64.EFI \\
        --entry /EFI/BOOT/Kernel kernel/Kernel \\
        --volume Desktop.img --volume Data.img

With --no-esp, the disk holds only its volumes, as a virtual machine's disk for
its data volume does beside the one it boots:

    tools/mkdiskimage.py --output User.disk --no-esp --disk-serial 55534552 \\
        --volume Data.img --first-boot

A sealed volume, which is only as large as what it holds, is given a partition of
--slot-size so that a later build's fits in the same place. Writes a JSON
description of the layout beside the image, which tools/deploy.py uses to rewrite a
single partition without recomputing its location: each partition's offset and size,
and for a volume, how much of the partition it fills."""

from __future__ import annotations

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from desktopfs import BLOCK_SIZE, MAGIC, SUPERBLOCK
from gpt import (
    GPT_FIRST_BOOT,
    GPT_RESERVED_SECTORS,
    GPT_TYPE_DATA,
    GPT_TYPE_ESP,
    GPT_TYPE_SYSTEM,
    SECTOR_SIZE,
    Partition,
    guid_partition_table,
)
from mkfatimage import PARTITION_TYPE_ESP, Volume

# Partitions start on a 1 MB boundary. The table records sectors, so nothing requires it, but every partitioning tool
# does it, and flash devices that erase in blocks of that size write much faster for it.
ALIGNMENT = 1024 * 1024

# The EFI system partition's contents and name. FAT32 needs 65525 clusters and mkfatimage formats one sector per
# cluster, so this cannot be much below 48 MB.
DEFAULT_ESP_SIZE = 48 * 1024 * 1024

# Where a volume starts inside the image mkdesktopfs wrote: its --partition-offset.
DEFAULT_VOLUME_OFFSET = 1024 * 1024

# The partition a sealed volume is given. A sealed volume is only as large as what it holds, so its partition is larger,
# leaving room for later builds: tools/deploy.py writes a new system volume into the partition a disk already has.
DEFAULT_SLOT_SIZE = 256 * 1024 * 1024


def align(value: int) -> int:
    return (value + ALIGNMENT - 1) & ~(ALIGNMENT - 1)


class Volume_:
    """One desktopfs volume read out of the image that holds it."""

    def __init__(self, path: str, offset: int) -> None:
        self.path = path
        self.offset = offset

        with open(path, "rb") as handle:
            record = handle.read(SECTOR_SIZE)
            handle.seek(offset)
            superblock = handle.read(SUPERBLOCK.size)

        if len(record) < SECTOR_SIZE or record[510:512] != b"\x55\xaa":
            raise SystemExit(f"mkdiskimage: {path} does not start with a master boot record")

        if len(superblock) < SUPERBLOCK.size or superblock[:8] != MAGIC:
            raise SystemExit(f"mkdiskimage: {path} holds no desktopfs volume at {offset}, so --volume-offset is wrong")

        _, _, block_size, blocks, identity, label, *_, sealed = SUPERBLOCK.unpack(superblock)
        if block_size != BLOCK_SIZE:
            raise SystemExit(f"mkdiskimage: {path} uses {block_size}-byte blocks, not {BLOCK_SIZE}")

        # The volume's length from its superblock, not the file's: the image may be padded.
        self.size = blocks * block_size
        self.label = label.rstrip(b"\0").decode("ascii", "replace")
        self.serial = identity.hex()
        self.sealed = any(sealed)

        if os.path.getsize(path) < offset + self.size:
            raise SystemExit(f"mkdiskimage: {path} is shorter than the {self.size}-byte volume it describes")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", required=True, help="disk image to produce")
    parser.add_argument(
        "--entry",
        nargs=2,
        action="append",
        default=[],
        metavar=("PATH", "FILE"),
        help="a file to place on the EFI system partition, at PATH",
    )
    parser.add_argument(
        "--volume",
        action="append",
        default=[],
        metavar="IMAGE",
        help="a desktopfs image whose volume becomes a partition, in the order given",
    )
    parser.add_argument(
        "--empty",
        nargs=2,
        action="append",
        default=[],
        metavar=("NAME", "SIZE"),
        help="an empty partition of SIZE bytes with this GPT name, after the volumes, as a system slot is made"
        " before anything is installed in it",
    )
    parser.add_argument(
        "--slot",
        action="append",
        default=[],
        metavar="SIZE",
        help="an empty system slot of SIZE bytes after those, known by its type alone, as macOS makes one",
    )
    parser.add_argument(
        "--first-boot",
        action="store_true",
        help="give the last volume's partition the first-boot GUID, so that it takes the rest of a larger disk the"
        " image is written to when the system first finds it (services/storage.md#a-first-boot)",
    )
    parser.add_argument("--volume-offset", type=int, default=DEFAULT_VOLUME_OFFSET, help="(default: %(default)d)")
    parser.add_argument(
        "--slot-size",
        type=int,
        default=DEFAULT_SLOT_SIZE,
        help="the partition each sealed volume is given, which has to hold it (default: %(default)d)",
    )
    parser.add_argument(
        "--no-esp",
        action="store_true",
        help="give the disk no EFI system partition, so that it holds only its volumes and boots nothing",
    )
    parser.add_argument("--esp-size", type=int, default=DEFAULT_ESP_SIZE, help="(default: %(default)d)")
    parser.add_argument("--esp-label", default="BOOT")
    parser.add_argument("--esp-serial", default="424f4f54", help="(default: %(default)s, which is BOOT)")
    parser.add_argument(
        "--disk-serial",
        help="the serial the disk's GUID derives from (default: --esp-serial). Two disks one machine is given each need"
        " their own",
    )
    parser.add_argument(
        "--extra-esp",
        nargs=2,
        action="append",
        default=[],
        metavar=("LABEL", "SERIAL"),
        help="another, empty EFI system partition of --esp-size after the first, as a machine with two systems may"
        " have; SERIAL is its volume serial, from which its unique GUID derives",
    )
    parser.add_argument("--map", help="where to write the layout as JSON (default: the output plus .map.json)")
    options = parser.parse_args()

    if options.esp_size % ALIGNMENT or options.slot_size % ALIGNMENT:
        sys.stderr.write(f"mkdiskimage: the EFI system partition and slots must be multiples of {ALIGNMENT} bytes\n")
        return 1
    if options.no_esp and (options.entry or options.extra_esp):
        sys.stderr.write("mkdiskimage: --entry and --extra-esp need the EFI system partition --no-esp leaves out\n")
        return 1

    volumes = [Volume_(path, options.volume_offset) for path in options.volume]
    for volume in volumes:
        if volume.sealed and volume.size > options.slot_size:
            sys.stderr.write(
                f"mkdiskimage: {volume.path} is {volume.size} bytes, more than the {options.slot_size}-byte slot\n"
            )
            return 1

    # The EFI system partition first, unless the disk has none: firmware boots the disk, and tools expect the boot
    # partition first.
    layout = []
    partitions = []
    at = ALIGNMENT
    if not options.no_esp:
        partitions.append(
            Partition(
                at // SECTOR_SIZE,
                options.esp_size // SECTOR_SIZE,
                GPT_TYPE_ESP,
                options.esp_label,
                options.esp_serial,
                bootable=True,
                mbr_kind=PARTITION_TYPE_ESP,
            )
        )
        layout.append(
            {
                "label": options.esp_label,
                "kind": "esp",
                "offset": at,
                "size": options.esp_size,
                "source": None,
                "sourceOffset": 0,
            }
        )
        at += options.esp_size

    extra = []
    for label, serial in options.extra_esp:
        partitions.append(Partition(at // SECTOR_SIZE, options.esp_size // SECTOR_SIZE, GPT_TYPE_ESP, label, serial))
        layout.append(
            {"label": label, "kind": "esp", "offset": at, "size": options.esp_size, "source": None, "sourceOffset": 0}
        )
        extra.append(Volume(options.output, at, label, serial))
        at += options.esp_size

    if options.first_boot and (not volumes or volumes[-1].sealed or options.empty or options.slot):
        sys.stderr.write("mkdiskimage: --first-boot needs a writable volume last, with no empty partition after it\n")
        return 1

    volume_layout = []
    for index, volume in enumerate(volumes):
        at = align(at)
        size = options.slot_size if volume.sealed else volume.size
        sectors = (size + SECTOR_SIZE - 1) // SECTOR_SIZE
        first_boot = options.first_boot and index == len(volumes) - 1
        partitions.append(
            Partition(
                at // SECTOR_SIZE,
                sectors,
                GPT_TYPE_DATA,
                volume.label,
                volume.serial,
                unique=GPT_FIRST_BOOT if first_boot else None,
            )
        )
        volume_layout.append(
            {
                "label": volume.label,
                "kind": "desktopfs",
                "offset": at,
                "size": size,
                "volumeSize": volume.size,
                "source": os.path.basename(volume.path),
                "sourceOffset": volume.offset,
            }
        )
        layout.append(volume_layout[-1])
        at += size

    empty = [(GPT_TYPE_DATA, name, size_text) for name, size_text in options.empty]
    empty += [(GPT_TYPE_SYSTEM, "", size_text) for size_text in options.slot]
    for index, (kind, name, size_text) in enumerate(empty):
        at = align(at)
        size = int(size_text)
        partitions.append(Partition(at // SECTOR_SIZE, size // SECTOR_SIZE, kind, name, f"empty{index}"))
        layout.append({"label": name, "kind": "empty", "offset": at, "size": size, "source": None, "sourceOffset": 0})
        at += size

    # Room after the last partition for the backup header and array, rounded up to a whole megabyte.
    size = align(at + GPT_RESERVED_SECTORS * SECTOR_SIZE + SECTOR_SIZE)
    table = guid_partition_table(size // SECTOR_SIZE, partitions, options.disk_serial or options.esp_serial)

    directory = os.path.dirname(options.output)
    if directory:
        os.makedirs(directory, exist_ok=True)

    with open(options.output, "wb") as handle:
        handle.truncate(0)
        handle.truncate(size)
        for lba, data in table:
            handle.seek(lba * SECTOR_SIZE)
            handle.write(data)

    if not options.no_esp:
        esp = Volume(options.output, ALIGNMENT, options.esp_label, options.esp_serial)
        esp.format(options.esp_size // SECTOR_SIZE)
        for image_path, source in options.entry:
            with open(source, "rb") as handle:
                esp.write(image_path, handle.read())
    for volume in extra:
        volume.format(options.esp_size // SECTOR_SIZE)

    with open(options.output, "r+b") as handle:
        for volume, entry in zip(volumes, volume_layout):
            with open(volume.path, "rb") as source:
                source.seek(volume.offset)
                handle.seek(entry["offset"])
                remaining = volume.size
                while remaining:
                    chunk = source.read(min(remaining, 4 * 1024 * 1024))
                    if not chunk:
                        raise SystemExit(f"mkdiskimage: {volume.path} ended early")
                    handle.write(chunk)
                    remaining -= len(chunk)

    with open(options.map or options.output + ".map.json", "w", encoding="utf-8") as into:
        json.dump({"size": size, "sector": SECTOR_SIZE, "partitions": layout}, into, indent=2)
        into.write("\n")

    return 0


if __name__ == "__main__":
    sys.exit(main())
