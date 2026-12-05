#!/usr/bin/env python3
"""Turn the Bluetooth driver's HCI dump in a captured log into a btsnoop file.
The driver logs each HCI packet when the boot command line says `bthci=1` (drivers/bluetooth.md#one-driver-every-
controller); Wireshark and `btmon -r` read what this writes. The dump holds pairing's keys, so keep it with the work."""

from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

# `hci`, microseconds on the monotonic clock, `<` to the controller or `>` from it, the packet's kind with `+` on a
# continuation line, and its bytes. Anything before `hci`, such as a level and tag, is ignored.
LINE = re.compile(r"\bhci (\d+) ([<>]) ([ceasi])(\+?) ([0-9a-f]*)\s*$")

# btsnoop's datalink for packets led by their H4 type byte, and those bytes by kind.
DATALINK_H4 = 1002
H4_TYPES = {"c": 0x01, "a": 0x02, "s": 0x03, "e": 0x04, "i": 0x05}

# btsnoop counts microseconds from the start of year 0; the dump's clock starts at boot, which this places at the
# Unix epoch, so times are right relative to one another.
EPOCH = 0x00E03AB44A676000


def packets(lines):
    """Yield (time, received, kind, bytes) for each packet, its continuation lines joined."""
    current = None
    for line in lines:
        found = LINE.search(line)
        if not found:
            continue
        time, direction, kind, continued, data = found.groups()
        if continued:
            if current is not None and current[2] == kind:
                current[3].extend(bytes.fromhex(data))
            continue
        if current is not None:
            yield current
        current = (int(time), direction == ">", kind, bytearray(bytes.fromhex(data)))
    if current is not None:
        yield current


def write(packets_found, out) -> int:
    out.write(b"btsnoop\0" + struct.pack(">II", 1, DATALINK_H4))
    count = 0
    for time, received, kind, data in packets_found:
        record = bytes([H4_TYPES[kind]]) + bytes(data)
        flags = (1 if received else 0) | (2 if kind in "ce" else 0)
        out.write(struct.pack(">IIIIQ", len(record), len(record), flags, 0, EPOCH + time))
        out.write(record)
        count += 1
    return count


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("log", type=Path, help="a captured console or kept log")
    parser.add_argument("output", type=Path, help="the btsnoop file to write")
    arguments = parser.parse_args()

    with arguments.log.open(encoding="utf-8", errors="replace") as log, arguments.output.open("wb") as out:
        count = write(packets(log), out)
    if not count:
        print(f"{arguments.log} has no HCI dump; boot with bthci=1 on the command line.", file=sys.stderr)
        return 1
    print(f"Wrote {count} packets to {arguments.output}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
