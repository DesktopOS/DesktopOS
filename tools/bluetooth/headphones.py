#!/usr/bin/env python3
"""Bluetooth headphones for the test suite: a Classic (BR/EDR) audio sink.

They run on Bumble as a controller of RootCanal of their own, as the mouse does (mouse.py), so the
guest finds them by inquiry, pairs with them by secure simple pairing and reaches them over a
simulated radio. No real headphones' data is behind them: a class of device and an extended inquiry
response that say headphones, and an SDP record for an A2DP sink. They pair as Just Works, having
neither a display nor keys.

The suite steers them over TCP, one command a line, each answered by one line starting "ok" or
"error":

    state                  connected, encrypted and bonded, as 0 or 1
    sleep                  disconnects, and answers neither inquiry nor a connection
    wake                   connects to the host they are bonded to, as headphones switched on do, or
                           waits to be found and paired with when there is none
    unbond                 forgets the host

    tools/bluetooth/headphones.py --controller tcp-client:127.0.0.1:PORT --control PORT

tools/run.py starts it in test mode and passes the control port to the suite.
"""

from __future__ import annotations

import argparse
import asyncio
import logging
import struct
import sys

from bumble import a2dp, hci, keys
from bumble.core import AdvertisingData, PhysicalTransport
from bumble.device import Connection, Device, DeviceConfiguration
from bumble.pairing import PairingConfig, PairingDelegate
from bumble.transport import open_transport

NAME = "Test Headphones"

# Rendering and audio services, the audio/video major class, headphones.
CLASS_OF_DEVICE = 0x240418
AUDIO_SINK = 0x110B
SINK_RECORD = 0x00010001


class Headphones:
    def __init__(self, device: Device) -> None:
        self.device = device
        self.connection: Connection | None = None
        self.host: hci.Address | None = None
        device.sdp_service_records = {SINK_RECORD: a2dp.make_audio_sink_service_sdp_records(SINK_RECORD)}
        device.inquiry_response = bytes(
            AdvertisingData(
                [
                    (AdvertisingData.COMPLETE_LOCAL_NAME, NAME.encode()),
                    (AdvertisingData.COMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS, struct.pack("<H", AUDIO_SINK)),
                ]
            )
        )
        device.pairing_config_factory = lambda connection: PairingConfig(
            sc=True,
            mitm=False,
            bonding=True,
            delegate=PairingDelegate(io_capability=PairingDelegate.IoCapability.NO_OUTPUT_NO_INPUT),
        )
        device.on("connection", self.connected)

    def connected(self, connection: Connection) -> None:
        self.connection = connection
        self.host = connection.peer_address
        connection.on("disconnection", lambda reason: self.disconnected())

    def disconnected(self) -> None:
        self.connection = None

    async def bonded(self) -> bool:
        return bool(self.device.keystore and await self.device.keystore.get_all())

    async def listen(self, on: bool) -> None:
        await self.device.set_discoverable(on)
        await self.device.set_connectable(on)

    async def reconnect(self) -> None:
        connection = await self.device.connect(self.host, transport=PhysicalTransport.BR_EDR)
        await connection.authenticate()
        await connection.encrypt()

    async def command(self, line: str) -> str:
        words = line.split()
        if words == ["state"]:
            encrypted = bool(self.connection and self.connection.encryption)
            return (
                f"ok connected={int(self.connection is not None)} encrypted={int(encrypted)}"
                f" bonded={int(await self.bonded())}"
            )
        if words == ["sleep"]:
            await self.listen(False)
            if self.connection:
                await self.connection.disconnect()
            return "ok"
        if words == ["wake"]:
            if self.connection:
                return "ok"
            await self.listen(True)
            if self.host is not None and await self.bonded():
                await asyncio.wait_for(self.reconnect(), 20)
            return "ok"
        if words == ["unbond"]:
            await self.device.keystore.delete_all()
            return "ok"
        return "error unknown command"

    async def serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            while line := await reader.readline():
                try:
                    answer = await self.command(line.decode(errors="replace"))
                except Exception as error:
                    answer = f"error {type(error).__name__} {error}"
                writer.write((answer + "\n").encode())
                await writer.drain()
        finally:
            writer.close()


async def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--controller", required=True, help="the HCI transport, as Bumble names one")
    parser.add_argument("--control", type=int, default=0, help="the TCP port the suite steers it on; 0 picks one")
    options = parser.parse_args()

    logging.basicConfig(level=logging.WARNING)
    async with await open_transport(options.controller) as transport:
        config = DeviceConfiguration()
        config.name = NAME
        config.class_of_device = CLASS_OF_DEVICE
        config.classic_enabled = True
        config.le_enabled = False
        device = Device.from_config_with_hci(config, transport.source, transport.sink)
        device.keystore = keys.MemoryKeyStore()
        headphones = Headphones(device)
        await device.power_on()
        await headphones.listen(True)

        server = await asyncio.start_server(headphones.serve, "127.0.0.1", options.control)
        port = server.sockets[0].getsockname()[1]
        print(f"ready {port}", flush=True)
        async with server:
            await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
