#!/usr/bin/env python3
"""A phone offering a passkey, as far as Bluetooth shows it: it broadcasts LE advertisements carrying service data, as
a phone does for FIDO's hybrid transport once it has scanned a browser's QR code (drivers/bluetooth.md#passkeys-from-a-
phone). It runs on Bumble as another controller of RootCanal, the virtual controller the guest's Bluetooth driver
reaches, as tools/bluetooth/mouse.py does. It advertises nothing until told to, never connects and has no keys, so
what it broadcasts is whatever it is given: data a browser cannot decrypt, unless it is made with the QR code's key.
Steered over TCP, one command a line, each answered by one line starting "ok" or "error":
    advertise UUID HEX [UUID HEX ...]   broadcasts, non-connectable, service data HEX for each 16-bit UUID, such as
                                        fff9 (FIDO's) and 20 bytes, replacing what it broadcast before; all
                                        of it in the 31 bytes a legacy advertisement holds
    quiet                               stops broadcasting

    tools/bluetooth/phone.py --controller tcp-client:127.0.0.1:PORT --control PORT
"""

from __future__ import annotations

import argparse
import asyncio
import logging
import struct
import sys

from bumble import hci
from bumble.core import AdvertisingData
from bumble.device import AdvertisingType, Device, DeviceConfiguration
from bumble.transport import open_transport

NAME = "Test Phone"
ADDRESS = "C0:DE:5C:00:00:04"

# A phone broadcasts about every 100 ms while it offers a passkey.
INTERVAL = 100


class Phone:
    def __init__(self, device: Device) -> None:
        self.device = device

    async def advertise(self, entries: list[tuple[int, bytes]]) -> None:
        if self.device.is_advertising:
            await self.device.stop_advertising()
        # No flags, so that a hybrid advertisement's 24 bytes leave room for another UUID's data in the 31 a legacy
        # advertisement holds.
        fields = [(AdvertisingData.SERVICE_DATA_16_BIT_UUID, struct.pack("<H", uuid) + data) for uuid, data in entries]
        await self.device.start_advertising(
            advertising_type=AdvertisingType.UNDIRECTED,
            own_address_type=hci.OwnAddressType.RANDOM,
            advertising_data=bytes(AdvertisingData(fields)),
            advertising_interval_min=INTERVAL,
            advertising_interval_max=INTERVAL,
        )

    async def command(self, line: str) -> str:
        words = line.split()
        if not words:
            return "error empty"
        if words[0] == "advertise" and len(words) >= 3 and len(words) % 2 == 1:
            entries = [(int(words[i], 16), bytes.fromhex(words[i + 1])) for i in range(1, len(words), 2)]
            await self.advertise(entries)
            return "ok"
        if words[0] == "quiet":
            if self.device.is_advertising:
                await self.device.stop_advertising()
            return "ok"
        return "error unknown command"

    async def serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            while line := await reader.readline():
                try:
                    answer = await self.command(line.decode(errors="replace"))
                except Exception as error:
                    answer = f"error {error}"
                writer.write((answer + "\n").encode())
                await writer.drain()
        finally:
            writer.close()


async def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--controller", required=True, help="the HCI transport, as Bumble names one")
    parser.add_argument("--control", type=int, default=0, help="the TCP port it is steered on; 0 picks one")
    options = parser.parse_args()
    logging.basicConfig(level=logging.WARNING)

    async with await open_transport(options.controller) as transport:
        config = DeviceConfiguration()
        config.name = NAME
        config.address = hci.Address(ADDRESS)
        config.gap_service_enabled = False
        device = Device.from_config_with_hci(config, transport.source, transport.sink)
        phone = Phone(device)
        await device.power_on()

        server = await asyncio.start_server(phone.serve, "127.0.0.1", options.control)
        port = server.sockets[0].getsockname()[1]
        print(f"ready {port}", flush=True)
        async with server:
            await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
