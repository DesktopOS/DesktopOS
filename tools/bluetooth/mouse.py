#!/usr/bin/env python3
"""A Bluetooth LE mouse for the test suite, laid out as a Logitech MX Master 3S.

It runs on Bumble as a second controller of RootCanal, the virtual controller the guest's Bluetooth
driver reaches, so the guest scans for it, pairs with it and reads it over a simulated radio. Its
services, report map and report references are the real mouse's, read from the laptop's Linux
(drivers/bluetooth.md#the-mouse); its address and keys are its own. Of Logitech's HID++ 2.0, which
the real mouse speaks through report 0x11, it answers only the root feature's GetProtocolVersion, as
the real mouse does, with version 4.5 and the ping byte back, which a program reading the vendor
collection checks (drivers/i2c.md#programs).

The suite steers it over TCP, one command a line, each answered by one line starting "ok" or
"error":

    state                  connected, encrypted, subscribed and bonded, as 0 or 1
    report BUTTONS DX DY WHEEL PAN
                           sends one input report: a button mask, then signed distances
    battery PERCENT        sets the Battery Level, notifying it while connected
    sleep                  disconnects and stops advertising
    wake                   advertises again: directed at the host it is bonded to, else for anyone

    tools/bluetooth/mouse.py --controller tcp-client:127.0.0.1:PORT --control PORT

tools/run.py starts it in test mode and passes the control port to the suite.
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

NAME = "MX Master 3S"
ADDRESS = "C0:DE:5C:00:00:01"
APPEARANCE = 0x03C2

# The report map the mouse sends: report 2, a mouse with 16 buttons, 12-bit X and Y, the wheel and
# AC Pan; then report 0x11, Logitech's HID++ in each direction.
REPORT_MAP = bytes.fromhex(
    "05010902a10185020901a1009510750115002501050919012910810205011601"
    "f826ff07750c95020930093181061581257f75089501093881069501050c0a38"
    "028106c0c00643ff0a0202a101851175089513150026ff000902810009029100"
    "c0"
)
assert len(REPORT_MAP) == 97

MOUSE_REPORT = 0x02
HIDPP_REPORT = 0x11
INPUT = 0x01
OUTPUT = 0x02


def mouse_report(buttons: int, dx: int, dy: int, wheel: int, pan: int) -> bytes:
    """Report 2's body: 16 button bits, X and Y as 12-bit two's complement, then the wheels."""
    x = max(-2047, min(2047, dx)) & 0xFFF
    y = max(-2047, min(2047, dy)) & 0xFFF
    axes = x | (y << 12)
    return struct.pack("<H", buttons & 0xFFFF) + axes.to_bytes(3, "little") + struct.pack("<bb", wheel, pan)


def hidpp_answer(request: bytes) -> bytes | None:
    """The HID++ report the mouse answers a request's body with, or nothing: the root feature (index 0)'s
    GetProtocolVersion (function 1, in the high nibble beside the software ID) answers 4.5 and the ping byte."""
    if len(request) < 6 or request[1] != 0x00 or (request[2] >> 4) != 1:
        return None
    return bytes([request[0], 0x00, request[2], 4, 5, request[5]]).ljust(19, b"\0")


def report_characteristic(report_id: int, kind: int, properties, value=None) -> gatt.Characteristic:
    reference = gatt.Descriptor(
        gatt.GATT_REPORT_REFERENCE_DESCRIPTOR, gatt.Descriptor.Permissions.READABLE, bytes([report_id, kind])
    )
    if value is None:
        value = bytes(7 if report_id == MOUSE_REPORT else 19)
    return gatt.Characteristic(
        gatt.GATT_REPORT_CHARACTERISTIC,
        properties,
        gatt.Characteristic.Permissions.READ_REQUIRES_ENCRYPTION
        | gatt.Characteristic.Permissions.WRITE_REQUIRES_ENCRYPTION,
        value,
        [reference],
    )


class Mouse:
    def __init__(self, device: Device) -> None:
        self.device = device
        self.connection: Connection | None = None
        self.encrypted = False
        self.host: hci.Address | None = None

        readable = gatt.Characteristic.Permissions.READABLE
        encrypted = gatt.Characteristic.Permissions.READ_REQUIRES_ENCRYPTION
        properties = gatt.Characteristic.Properties
        # 7.5 to 11.25 ms, peripheral latency 44, supervision timeout 2.16 s.
        preferred = struct.pack("<HHHH", 6, 9, 44, 216)
        self.input = report_characteristic(MOUSE_REPORT, INPUT, properties.READ | properties.NOTIFY)
        self.hidpp = report_characteristic(HIDPP_REPORT, INPUT, properties.READ | properties.NOTIFY)
        self.battery = gatt.Characteristic(
            gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC, properties.READ | properties.NOTIFY, readable, bytes([60])
        )
        services = [
            gatt.Service(
                gatt.GATT_GENERIC_ACCESS_SERVICE,
                [
                    gatt.Characteristic(gatt.GATT_DEVICE_NAME_CHARACTERISTIC, properties.READ, readable, NAME.encode()),
                    gatt.Characteristic(
                        gatt.GATT_APPEARANCE_CHARACTERISTIC, properties.READ, readable, struct.pack("<H", APPEARANCE)
                    ),
                    gatt.Characteristic(
                        gatt.GATT_PERIPHERAL_PREFERRED_CONNECTION_PARAMETERS_CHARACTERISTIC,
                        properties.READ,
                        readable,
                        preferred,
                    ),
                ],
            ),
            gatt.Service(
                gatt.GATT_DEVICE_INFORMATION_SERVICE,
                [
                    # Vendor source 2 (USB), Logitech, the MX Master 3S over Bluetooth, version 3.
                    gatt.Characteristic(
                        gatt.GATT_PNP_ID_CHARACTERISTIC,
                        properties.READ,
                        readable,
                        struct.pack("<BHHH", 2, 0x046D, 0xB034, 3),
                    )
                ],
            ),
            gatt.Service(gatt.GATT_BATTERY_SERVICE, [self.battery]),
            gatt.Service(
                gatt.GATT_HUMAN_INTERFACE_DEVICE_SERVICE,
                [
                    # HID 1.11, no country, remote wake and normally connectable.
                    gatt.Characteristic(
                        gatt.GATT_HID_INFORMATION_CHARACTERISTIC,
                        properties.READ,
                        encrypted,
                        bytes([0x11, 0x01, 0x00, 0x03]),
                    ),
                    gatt.Characteristic(gatt.GATT_REPORT_MAP_CHARACTERISTIC, properties.READ, encrypted, REPORT_MAP),
                    self.input,
                    self.hidpp,
                    report_characteristic(
                        HIDPP_REPORT,
                        OUTPUT,
                        properties.READ | properties.WRITE | properties.WRITE_WITHOUT_RESPONSE,
                        gatt.CharacteristicValue(read=lambda _: bytes(19), write=self.hidpp_written),
                    ),
                    gatt.Characteristic(
                        gatt.GATT_HID_CONTROL_POINT_CHARACTERISTIC,
                        properties.WRITE_WITHOUT_RESPONSE,
                        gatt.Characteristic.Permissions.WRITE_REQUIRES_ENCRYPTION,
                        bytes([0]),
                    ),
                    # Report mode.
                    gatt.Characteristic(
                        gatt.GATT_PROTOCOL_MODE_CHARACTERISTIC,
                        properties.READ | properties.WRITE_WITHOUT_RESPONSE,
                        encrypted | gatt.Characteristic.Permissions.WRITE_REQUIRES_ENCRYPTION,
                        bytes([1]),
                    ),
                ],
            ),
        ]
        device.add_services(services)

        # Just Works with LE Secure Connections, bonding, as the mouse pairs. Its identity is the
        # static address it advertises from, not its controller's public address.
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

    async def bonded(self) -> bool:
        return bool(self.device.keystore and await self.device.keystore.get_all())

    async def hidpp_written(self, _connection: Connection, value: bytes) -> None:
        answer = hidpp_answer(bytes(value))
        if answer is not None and self.connection:
            await self.device.notify_subscribers(self.hidpp, answer)

    def subscribed(self) -> bool:
        if not self.connection:
            return False
        # Bumble keys subscriptions by the connection, then by the CCCD's characteristic.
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
        if words[0] == "report" and len(words) == 6:
            if not self.connection:
                return "error not connected"
            buttons, dx, dy, wheel, pan = (int(word, 0) for word in words[1:])
            await self.device.notify_subscribers(self.input, mouse_report(buttons, dx, dy, wheel, pan))
            return "ok"
        if words[0] == "battery" and len(words) == 2:
            level = int(words[1], 0)
            if not 0 <= level <= 100:
                return "error out of range"
            self.battery.value = bytes([level])
            if self.connection:
                await self.device.notify_subscribers(self.battery, self.battery.value)
            return "ok"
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
    parser.add_argument("--control", type=int, default=0, help="the TCP port the suite steers it on; 0 picks one")
    options = parser.parse_args()

    logging.basicConfig(level=logging.WARNING)
    async with await open_transport(options.controller) as transport:
        config = DeviceConfiguration()
        config.name = NAME
        config.address = hci.Address(ADDRESS)
        config.gap_service_enabled = False
        device = Device.from_config_with_hci(config, transport.source, transport.sink)
        device.keystore = keys.MemoryKeyStore()
        mouse = Mouse(device)
        await device.power_on()
        await mouse.advertise()

        server = await asyncio.start_server(mouse.serve, "127.0.0.1", options.control)
        port = server.sockets[0].getsockname()[1]
        print(f"ready {port}", flush=True)
        async with server:
            await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
