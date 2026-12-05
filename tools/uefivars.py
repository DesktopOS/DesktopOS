#!/usr/bin/env python3
"""Copy an edk2 variable store with variables added, so a machine under QEMU starts with them.

    uefivars.py TEMPLATE OUTPUT [--variable NAME VENDOR HEX]...

TEMPLATE is the store edk2 is packaged with, such as edk2-i386-vars.fd: a firmware volume whose
authenticated variable store follows its header. Each variable is added after the last one there,
non-volatile and readable before and after ExitBootServices, as edk2's variable driver writes one.
The build makes the test media's store this way, with a variable the loader passes on (see
services/acpi/acpi.md#firmware-variables)."""

from __future__ import annotations

import argparse
import struct
import sys
import uuid

# gEfiAuthenticatedVariableGuid, which an authenticated store's header starts with.
AUTHENTICATED_STORE = uuid.UUID("aaf32c78-947b-439a-a180-2e144ec37792")

# The store's header: GUID, size, format and state.
STORE_HEADER = struct.Struct("<16sIBBHI")
STORE_FORMATTED = 0x5A
STORE_HEALTHY = 0xFE

# AUTHENTICATED_VARIABLE_HEADER: start, state, attributes, monotonic count, time stamp, public key
# index, name size, data size and vendor.
VARIABLE_HEADER = struct.Struct("<HBxIQ16sIII16s")
VARIABLE_START = 0x55AA
VARIABLE_ADDED = 0x3F
NON_VOLATILE_BOOT_RUNTIME = 0x7


def align(offset: int) -> int:
    return (offset + 3) & ~3


def add(image: bytearray, name: str, vendor: uuid.UUID, value: bytes) -> None:
    (volume_header,) = struct.unpack_from("<H", image, 48)
    guid, size, store_format, state, _, _ = STORE_HEADER.unpack_from(image, volume_header)
    if uuid.UUID(bytes_le=guid) != AUTHENTICATED_STORE:
        sys.exit("uefivars: the template has no authenticated variable store")
    if store_format != STORE_FORMATTED or state != STORE_HEALTHY:
        sys.exit("uefivars: the template's variable store is not formatted and healthy")

    end = volume_header + size
    at = align(volume_header + STORE_HEADER.size)
    while struct.unpack_from("<H", image, at)[0] == VARIABLE_START:
        fields = VARIABLE_HEADER.unpack_from(image, at)
        at = align(at + VARIABLE_HEADER.size + fields[6] + fields[7])

    encoded = (name + "\0").encode("utf-16-le")
    record = VARIABLE_HEADER.pack(
        VARIABLE_START,
        VARIABLE_ADDED,
        NON_VOLATILE_BOOT_RUNTIME,
        0,
        bytes(16),
        0,
        len(encoded),
        len(value),
        vendor.bytes_le,
    )
    record += encoded + value
    if at + len(record) > end or any(byte != 0xFF for byte in image[at : at + len(record)]):
        sys.exit("uefivars: no room in the variable store")
    image[at : at + len(record)] = record


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("template")
    parser.add_argument("output")
    parser.add_argument("--variable", nargs=3, action="append", default=[], metavar=("NAME", "VENDOR", "HEX"))
    arguments = parser.parse_args()

    with open(arguments.template, "rb") as file:
        image = bytearray(file.read())
    for name, vendor, value in arguments.variable:
        add(image, name, uuid.UUID(vendor), bytes.fromhex(value))
    with open(arguments.output, "wb") as file:
        file.write(image)


if __name__ == "__main__":
    main()
