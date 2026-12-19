#!/usr/bin/env python3
"""A Bluetooth LE gamepad for checking programs that read game controllers, such as Chromium's Gamepad API.

It runs on Bumble as another controller of RootCanal, the virtual controller the guest's Bluetooth driver reaches,
as tools/bluetooth/mouse.py does, and pairs the same way, by Just Works. It is a plain HID gamepad with no real one's
data behind it: report 1 holds 16 buttons, X, Y, Z and Rz from 0 to 255, and a hat switch whose null state is
centered, and output report 2 is one byte that means nothing. No class driver of the OS claims it, so only programs
read it (drivers/i2c.md#programs), and Linux in a virtual machine has it (services/vms.md#game-controllers).

Steered over TCP, one command a line, each answered by one line starting "ok" or "error":

    state                         connected, encrypted, subscribed and bonded, as 0 or 1
    report BUTTONS X Y Z RZ HAT   sends one input report: a button mask, the axes, and the hat's direction from 0
                                  (up) to 7 clockwise, or 8 for centered
    written                       what output report 2 was last set to, or "none"
    sleep                         disconnects and stops advertising
    wake                          advertises again: directed at the host it is bonded to, else for anyone

    tools/bluetooth/gamepad.py --controller tcp-client:127.0.0.1:PORT --control PORT
"""

from __future__ import annotations

import argparse
import asyncio
import logging
import struct
import sys

from bumble import gatt, hci, keys
from bumble.core import AdvertisingData
from bumble.device import AdvertisingType, Connection, Device, DeviceConfiguration
from bumble.pairing import PairingConfig, PairingDelegate
from bumble.transport import open_transport

NAME = "Test Gamepad"
ADDRESS = "C0:DE:5C:00:00:03"
APPEARANCE = 0x03C4

# Report 1: a gamepad with 16 buttons, four 8-bit axes (X, Y, Z, Rz), a 4-bit hat switch with a null state and four
# bits of padding. Report 2: an output byte of the vendor's.
REPORT_MAP = bytes.fromhex(
    "05010905a101850105091901291015002501750195108102"
    "05010930093109320935150026ff00750895048102"
    "0939150025073500463b016514750495018142750495018103"
    "0600ff09208502150026ff00750895019102c0"
)
assert len(REPORT_MAP) == 89

GAMEPAD_REPORT = 0x01
VENDOR_REPORT = 0x02
INPUT = 0x01
OUTPUT = 0x02


def gamepad_report(buttons: int, x: int, y: int, z: int, rz: int, hat: int) -> bytes:
    """Report 1's body: 16 button bits, the four axes, then the hat in the low nibble."""
    axes = [max(0, min(255, value)) for value in (x, y, z, rz)]
    return struct.pack("<H", buttons & 0xFFFF) + bytes(axes) + bytes([(hat if 0 <= hat <= 7 else 8) & 0x0F])


class Gamepad:
    def __init__(self, device: Device) -> None:
        self.device = device
        self.connection: Connection | None = None
        self.encrypted = False
        self.host: hci.Address | None = None
        self.written: int | None = None

        readable = gatt.Characteristic.Permissions.READABLE
        encrypted = gatt.Characteristic.Permissions.READ_REQUIRES_ENCRYPTION
        properties = gatt.Characteristic.Properties

        def reference(report: int, kind: int) -> gatt.Descriptor:
            permissions = gatt.Descriptor.Permissions.READABLE
            return gatt.Descriptor(gatt.GATT_REPORT_REFERENCE_DESCRIPTOR, permissions, bytes([report, kind]))

        self.input = gatt.Characteristic(
            gatt.GATT_REPORT_CHARACTERISTIC,
            properties.READ | properties.NOTIFY,
            gatt.Characteristic.Permissions.READ_REQUIRES_ENCRYPTION,
            gamepad_report(0, 128, 128, 128, 128, 8),
            [reference(GAMEPAD_REPORT, INPUT)],
        )
        output = gatt.Characteristic(
            gatt.GATT_REPORT_CHARACTERISTIC,
            properties.READ | properties.WRITE | properties.WRITE_WITHOUT_RESPONSE,
            gatt.Characteristic.Permissions.READ_REQUIRES_ENCRYPTION
            | gatt.Characteristic.Permissions.WRITE_REQUIRES_ENCRYPTION,
            gatt.CharacteristicValue(read=lambda connection: bytes([self.written or 0]), write=self.write),
            [reference(VENDOR_REPORT, OUTPUT)],
        )
        services = [
            gatt.Service(
                gatt.GATT_GENERIC_ACCESS_SERVICE,
                [
                    gatt.Characteristic(gatt.GATT_DEVICE_NAME_CHARACTERISTIC, properties.READ, readable, NAME.encode()),
                    gatt.Characteristic(
                        gatt.GATT_APPEARANCE_CHARACTERISTIC, properties.READ, readable, struct.pack("<H", APPEARANCE)
                    ),
                ],
            ),
            gatt.Service(
                gatt.GATT_DEVICE_INFORMATION_SERVICE,
                [
                    # Vendor source 2 (USB), a vendor and product no real gamepad has, version 1.
                    gatt.Characteristic(
                        gatt.GATT_PNP_ID_CHARACTERISTIC,
                        properties.READ,
                        readable,
                        struct.pack("<BHHH", 2, 0xFFFF, 0x0002, 1),
                    )
                ],
            ),
            gatt.Service(
                gatt.GATT_HUMAN_INTERFACE_DEVICE_SERVICE,
                [
                    # HID 1.11, no country, normally connectable.
                    gatt.Characteristic(
                        gatt.GATT_HID_INFORMATION_CHARACTERISTIC,
                        properties.READ,
                        encrypted,
                        bytes([0x11, 0x01, 0x00, 0x02]),
                    ),
                    gatt.Characteristic(gatt.GATT_REPORT_MAP_CHARACTERISTIC, properties.READ, encrypted, REPORT_MAP),
                    self.input,
                    output,
                    gatt.Characteristic(
                        gatt.GATT_HID_CONTROL_POINT_CHARACTERISTIC,
                        properties.WRITE_WITHOUT_RESPONSE,
                        gatt.Characteristic.Permissions.WRITE_REQUIRES_ENCRYPTION,
                        bytes([0]),
                    ),
                ],
            ),
        ]
        device.add_services(services)

        # Just Works with LE Secure Connections, bonding, from its static address, as the mouse pairs.
        device.pairing_config_factory = lambda connection: PairingConfig(
            sc=True,
            mitm=False,
            bonding=True,
            delegate=PairingDelegate(io_capability=PairingDelegate.IoCapability.NO_OUTPUT_NO_INPUT),
            identity_address_type=PairingConfig.AddressType.RANDOM,
        )
        device.on("connection", self.connected)

    def advertising_data(self) -> bytes:
        return bytes(
            AdvertisingData(
                [
                    (AdvertisingData.FLAGS, bytes([0x05])),
                    (AdvertisingData.APPEARANCE, struct.pack("<H", APPEARANCE)),
                    (AdvertisingData.INCOMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS, struct.pack("<H", 0x1812)),
                    (AdvertisingData.COMPLETE_LOCAL_NAME, NAME.encode()),
                ]
            )
        )

    def connected(self, connection: Connection) -> None:
        self.connection = connection
        self.encrypted = False
        self.host = connection.peer_address
        connection.on("disconnection", lambda reason: self.disconnected())
        connection.on("connection_encryption_change", lambda: self.encryption_changed(connection))

    def encryption_changed(self, connection: Connection) -> None:
        self.encrypted = bool(connection.encryption)

    def disconnected(self) -> None:
        self.connection = None
        self.encrypted = False

    def write(self, connection: Connection | None, value: bytes) -> None:
        self.written = value[0] if value else None

    async def bonded(self) -> bool:
        return bool(self.device.keystore and await self.device.keystore.get_all())

    def subscribed(self) -> bool:
        if not self.connection:
            return False
        subscribers = self.device.gatt_server.subscribers.get(self.connection, {})
        value = subscribers.get(self.input.handle)
        return bool(value and (value[0] & 0x01))

    async def advertise(self) -> None:
        if self.device.is_advertising:
            await self.device.stop_advertising()
        directed = self.host is not None and await self.bonded()
        await self.device.start_advertising(
            advertising_type=(
                AdvertisingType.DIRECTED_CONNECTABLE_LOW_DUTY
                if directed
                else AdvertisingType.UNDIRECTED_CONNECTABLE_SCANNABLE
            ),
            target=self.host if directed else None,
            own_address_type=hci.OwnAddressType.RANDOM,
            advertising_data=None if directed else self.advertising_data(),
        )

    async def command(self, line: str) -> str:
        words = line.split()
        if not words:
            return "error empty"
        if words[0] == "state":
            return (
                f"ok connected={int(self.connection is not None)} encrypted={int(self.encrypted)}"
                f" subscribed={int(self.subscribed())} bonded={int(await self.bonded())}"
            )
        if words[0] == "report" and len(words) == 7:
            if not self.connection:
                return "error not connected"
            values = [int(word, 0) for word in words[1:]]
            self.input.value = gamepad_report(*values)
            await self.device.notify_subscribers(self.input, self.input.value)
            return "ok"
        if words[0] == "written":
            return f"ok {'none' if self.written is None else self.written}"
        if words[0] == "sleep":
            if self.device.is_advertising:
                await self.device.stop_advertising()
            if self.connection:
                await self.connection.disconnect()
            return "ok"
        if words[0] == "wake":
            if self.connection:
                return "ok"
            await self.advertise()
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
        device.keystore = keys.MemoryKeyStore()
        gamepad = Gamepad(device)
        await device.power_on()
        await gamepad.advertise()

        server = await asyncio.start_server(gamepad.serve, "127.0.0.1", options.control)
        port = server.sockets[0].getsockname()[1]
        print(f"ready {port}", flush=True)
        async with server:
            await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
