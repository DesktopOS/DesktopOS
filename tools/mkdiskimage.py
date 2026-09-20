#!/usr/bin/env python3
"""Compose one bootable GPT disk from volumes that are already built.

A machine that boots from a single device needs its EFI system partition and its
volumes on that device. This writes the partition table and relays the payloads
tools/mkdesktopfs.py already produced, rather than building them a second time --
each of those is a disk with one partition at an offset, so what is copied is the
volume inside it.

    tools/mkdiskimage.py --output Desktop.usb \\
        --entry /EFI/BOOT/BOOTX64.EFI BOOTX64.EFI \\
        --entry /Desktop/System/Kernel kernel/Kernel \\
        --volume Desktop.img --volume Data.img

Writes a JSON description of the layout beside the image, which is what
tools/deploy.py rewrites a single partition from without recomputing where it goes."""

from __future__ import annotations

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from desktopfs import BLOCK_SIZE, MAGIC, SUPERBLOCK
from gpt import (
    GPT_RESERVED_SECTORS,
    GPT_TYPE_DATA,
    GPT_TYPE_ESP,
    SECTOR_SIZE,
    Partition,
    guid_partition_table,
)
from mkfatimage import PARTITION_TYPE_ESP, Volume

# Partitions start on a megabyte. Nothing here requires it -- the table records sectors -- but it is
# what every other partitioning tool does, and a flash device that erases in blocks of that size
# writes very much better for it.
ALIGNMENT = 1024 * 1024

# What the EFI system partition holds, and what it is called. FAT32 needs 65525 clusters, and
# mkfatimage formats one sector per cluster, so this cannot go far below 48 MiB.
DEFAULT_ESP_SIZE = 48 * 1024 * 1024

# Where a volume begins inside the image mkdesktopfs wrote, which is its --partition-offset.
DEFAULT_VOLUME_OFFSET = 1024 * 1024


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

        _, _, block_size, blocks, identity, label = SUPERBLOCK.unpack(superblock)[:6]
        if block_size != BLOCK_SIZE:
            raise SystemExit(f"mkdiskimage: {path} uses {block_size}-byte blocks, not {BLOCK_SIZE}")

        # The volume's own length, not the file's: the image may be padded, and what belongs on the
        # partition is what the superblock says the volume is.
        self.size = blocks * block_size
        self.label = label.rstrip(b"\0").decode("ascii", "replace")
        self.serial = identity.hex()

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
    parser.add_argument("--volume-offset", type=int, default=DEFAULT_VOLUME_OFFSET, help="(default: %(default)d)")
    parser.add_argument("--esp-size", type=int, default=DEFAULT_ESP_SIZE, help="(default: %(default)d)")
    parser.add_argument("--esp-label", default="BOOT")
    parser.add_argument("--esp-serial", default="424f4f54", help="(default: %(default)s, which is BOOT)")
    parser.add_argument("--map", help="where to write the layout as JSON (default: the output plus .map.json)")
    options = parser.parse_args()

    if options.esp_size % ALIGNMENT:
        sys.stderr.write(f"mkdiskimage: the EFI system partition must be a multiple of {ALIGNMENT} bytes\n")
        return 1

    volumes = [Volume_(path, options.volume_offset) for path in options.volume]

    # The EFI system partition first, because firmware boots the disk and not a partition of it, and
    # a disk whose first partition is the one it boots from is what every tool expects to see.
    layout = []
    at = ALIGNMENT
    partitions = [
        Partition(
            at // SECTOR_SIZE,
            options.esp_size // SECTOR_SIZE,
            GPT_TYPE_ESP,
            options.esp_label,
            options.esp_serial,
            bootable=True,
            mbr_kind=PARTITION_TYPE_ESP,
        )
    ]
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

    for volume in volumes:
        at = align(at)
        sectors = (volume.size + SECTOR_SIZE - 1) // SECTOR_SIZE
        partitions.append(Partition(at // SECTOR_SIZE, sectors, GPT_TYPE_DATA, volume.label, volume.serial))
        layout.append(
            {
                "label": volume.label,
                "kind": "desktopfs",
                "offset": at,
                "size": volume.size,
                "source": os.path.basename(volume.path),
                "sourceOffset": volume.offset,
            }
        )
        at += volume.size

    # Room for the backup header and array behind the last partition, and a whole megabyte so that
    # the disk's size is as round as everything inside it.
    size = align(at + GPT_RESERVED_SECTORS * SECTOR_SIZE + SECTOR_SIZE)
    table = guid_partition_table(size // SECTOR_SIZE, partitions, options.esp_serial)

    directory = os.path.dirname(options.output)
    if directory:
        os.makedirs(directory, exist_ok=True)

    with open(options.output, "wb") as handle:
        handle.truncate(0)
        handle.truncate(size)
        for lba, data in table:
            handle.seek(lba * SECTOR_SIZE)
            handle.write(data)

    esp = Volume(options.output, ALIGNMENT, options.esp_label, options.esp_serial)
    esp.format(options.esp_size // SECTOR_SIZE)
    for image_path, source in options.entry:
        with open(source, "rb") as handle:
            esp.write(image_path, handle.read())

    with open(options.output, "r+b") as handle:
        for volume, entry in zip(volumes, layout[1:]):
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
