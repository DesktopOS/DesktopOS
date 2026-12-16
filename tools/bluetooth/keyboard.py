#!/usr/bin/env python3
"""A Bluetooth LE keyboard for the test suite, which pairs by a passkey.

It runs on Bumble as another controller of RootCanal, beside the simulated mouse (mouse.py), so the guest scans for
it, pairs with it and reads it over a simulated radio. It is a plain HID over GATT keyboard: a boot-style report 1 of
modifiers and six keys, an output report 1 for its lights, and a consumer control report 2 for its volume, brightness
and media keys, which names the one held. It asks for protection against impersonation, as a
keyboard does, so pairing goes by LE Secure Connections passkey entry: the host shows a passkey, which the suite reads
from the driver and types here with `type`. With `display 1` it has a display as well, and pairs by numeric
comparison, accepting the number it is shown and recording it for the suite to compare.

The suite steers it over TCP, one command a line, each answered by one line starting "ok" or "error":

    state                  connected, encrypted, authenticated, subscribed and bonded, as 0 or 1
    asked                  whether a pairing waits for a passkey typed here, and the last number compared
    type PASSKEY           types the passkey a pairing waits for, then Return
    display 0|1            whether it has a display, for the next pairing
    report MODIFIERS KEY   sends one input report, with KEY in the first slot; 0 0 releases everything
    control USAGE          sends one consumer control report, as 0xe2 for mute; 0 releases it
    lights                 its lights as the host last wrote them: 2 is Caps Lock; they go out on disconnecting
    disconnect             drops the link, after which it advertises again, as when it wakes
    forget                 drops its bonds and disconnects, so it pairs afresh

    tools/bluetooth/keyboard.py --controller tcp-client:127.0.0.1:PORT --control PORT

tools/run.py starts it in test mode and passes the control port to the suite.
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import logging
import struct
import sys

from bumble import gatt, hci, keys
from bumble.core import AdvertisingData
from bumble.device import AdvertisingType, Connection, Device, DeviceConfiguration
from bumble.pairing import PairingConfig, PairingDelegate
from bumble.transport import open_transport

NAME = "Test Keyboard"
ADDRESS = "C0:DE:5C:00:00:02"
APPEARANCE = 0x03C1

# Report 1: eight modifier bits, a reserved byte and six key slots in; five lights out. Report 2: one 16-bit consumer
# page usage.
REPORT_MAP = bytes.fromhex(
    "05010906a1018501"  # a keyboard, report 1
    "050719e029e71500250175019508810295017508810195057501050819012905910295017503910195067508"
    "150025650507190029658100c0"
    "050c0901a101850219012aa002150126a00295017510"  # consumer controls, report 2
    "8100c0"
)
assert len(REPORT_MAP) == 90

KEYBOARD_REPORT = 0x01
CONSUMER_REPORT = 0x02
INPUT = 0x01
OUTPUT = 0x02


def report_characteristic(report_id: int, kind: int, properties, size: int) -> gatt.Characteristic:
    reference = gatt.Descriptor(
        gatt.GATT_REPORT_REFERENCE_DESCRIPTOR, gatt.Descriptor.Permissions.READABLE, bytes([report_id, kind])
    )
    return gatt.Characteristic(
        gatt.GATT_REPORT_CHARACTERISTIC,
        properties,
        gatt.Characteristic.Permissions.READ_REQUIRES_AUTHENTICATION
        | gatt.Characteristic.Permissions.WRITE_REQUIRES_AUTHENTICATION,
        bytes(size),
        [reference],
    )


class Keypad(PairingDelegate):
    """The keyboard's side of pairing: it takes a passkey typed on it, or compares one it shows."""

    def __init__(self, keyboard: Keyboard, display: bool) -> None:
        super().__init__(
            io_capability=(
                PairingDelegate.IoCapability.DISPLAY_OUTPUT_AND_KEYBOARD_INPUT
                if display
                else PairingDelegate.IoCapability.KEYBOARD_INPUT_ONLY
            )
        )
        self.keyboard = keyboard

    async def accept(self) -> bool:
        return True

    async def confirm(self, auto: bool = False) -> bool:
        return True

    async def compare_numbers(self, number: int, digits: int) -> bool:
        self.keyboard.compared = number
        return True

    async def get_number(self) -> int | None:
        self.keyboard.typed = asyncio.get_running_loop().create_future()
        try:
            return await self.keyboard.typed
        finally:
            self.keyboard.typed = None

    async def display_number(self, number: int, digits: int) -> None:
        self.keyboard.compared = number


class Keyboard:
    def __init__(self, device: Device) -> None:
        self.device = device
        self.connection: Connection | None = None
        self.display = False
        self.typed: asyncio.Future[int] | None = None
        self.compared: int | None = None
        # Advertising starts both when a link ends and when told to forget, which may overlap.
        self.advertising = asyncio.Lock()

        readable = gatt.Characteristic.Permissions.READABLE
        authenticated = gatt.Characteristic.Permissions.READ_REQUIRES_AUTHENTICATION
        properties = gatt.Characteristic.Properties
        self.input = report_characteristic(KEYBOARD_REPORT, INPUT, properties.READ | properties.NOTIFY, 8)
        self.controls = report_characteristic(CONSUMER_REPORT, INPUT, properties.READ | properties.NOTIFY, 2)
        # Its lights, as the host last wrote them.
        self.lights = report_characteristic(
            KEYBOARD_REPORT, OUTPUT, properties.READ | properties.WRITE | properties.WRITE_WITHOUT_RESPONSE, 1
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
                    # Vendor source 2 (USB), a vendor and product of no real keyboard.
                    gatt.Characteristic(
                        gatt.GATT_PNP_ID_CHARACTERISTIC,
                        properties.READ,
                        readable,
                        struct.pack("<BHHH", 2, 0xFFFF, 1, 1),
                    )
                ],
            ),
            gatt.Service(
                gatt.GATT_BATTERY_SERVICE,
                [
                    gatt.Characteristic(
                        gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC,
                        properties.READ | properties.NOTIFY,
                        readable,
                        bytes([90]),
                    )
                ],
            ),
            gatt.Service(
                gatt.GATT_HUMAN_INTERFACE_DEVICE_SERVICE,
                [
                    # HID 1.11, no country, remote wake and normally connectable.
                    gatt.Characteristic(
                        gatt.GATT_HID_INFORMATION_CHARACTERISTIC,
                        properties.READ,
                        authenticated,
                        bytes([0x11, 0x01, 0x00, 0x03]),
                    ),
                    gatt.Characteristic(
                        gatt.GATT_REPORT_MAP_CHARACTERISTIC, properties.READ, authenticated, REPORT_MAP
                    ),
                    self.input,
                    self.controls,
                    self.lights,
                    gatt.Characteristic(
                        gatt.GATT_HID_CONTROL_POINT_CHARACTERISTIC,
                        properties.WRITE_WITHOUT_RESPONSE,
                        gatt.Characteristic.Permissions.WRITE_REQUIRES_AUTHENTICATION,
                        bytes([0]),
                    ),
                    gatt.Characteristic(
                        gatt.GATT_PROTOCOL_MODE_CHARACTERISTIC,
                        properties.READ | properties.WRITE_WITHOUT_RESPONSE,
                        authenticated | gatt.Characteristic.Permissions.WRITE_REQUIRES_AUTHENTICATION,
                        bytes([1]),
                    ),
                ],
            ),
        ]
        device.add_services(services)

        # LE Secure Connections with protection against impersonation, bonding, from its static address.
        device.pairing_config_factory = lambda connection: PairingConfig(
            sc=True,
            mitm=True,
            bonding=True,
            delegate=Keypad(self, self.display),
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
        connection.on("disconnection", lambda reason: self.disconnected())

    def disconnected(self) -> None:
        self.connection = None
        # Its lights go out with the link, as a keyboard's do when it sleeps.
        self.lights.value = bytes(1)
        if self.typed and not self.typed.done():
            self.typed.cancel()
        # Advertising again, as a keyboard does, so a pairing that failed can be tried again.
        asyncio.get_running_loop().create_task(self.advertise())

    async def bonded(self) -> bool:
        return bool(self.device.keystore and await self.device.keystore.get_all())

    def subscribed(self) -> bool:
        if not self.connection:
            return False
        subscribers = self.device.gatt_server.subscribers.get(self.connection, {})
        values = [subscribers.get(report.handle) for report in (self.input, self.controls)]
        return all(value and (value[0] & 0x01) for value in values)

    async def advertise(self) -> None:
        async with self.advertising:
            if self.device.is_advertising or self.connection:
                return
            await self.device.start_advertising(
                advertising_type=AdvertisingType.UNDIRECTED_CONNECTABLE_SCANNABLE,
                own_address_type=hci.OwnAddressType.RANDOM,
                advertising_data=self.advertising_data(),
            )

    async def command(self, line: str) -> str:
        words = line.split()
        if not words:
            return "error empty"
        if words[0] == "state":
            connection = self.connection
            return (
                f"ok connected={int(connection is not None)}"
                f" encrypted={int(bool(connection and connection.encryption))}"
                f" authenticated={int(bool(connection and connection.authenticated))}"
                f" subscribed={int(self.subscribed())} bonded={int(await self.bonded())}"
            )
        if words[0] == "asked":
            compared = -1 if self.compared is None else self.compared
            return f"ok passkey={int(self.typed is not None)} compared={compared}"
        if words[0] == "type" and len(words) == 2:
            if not self.typed or self.typed.done():
                return "error no pairing waits for a passkey"
            self.typed.set_result(int(words[1]))
            return "ok"
        if words[0] == "display" and len(words) == 2:
            self.display = words[1] == "1"
            self.compared = None
            return "ok"
        if words[0] == "report" and len(words) == 3:
            if not self.connection:
                return "error not connected"
            modifiers, key = (int(word, 0) for word in words[1:])
            await self.device.notify_subscribers(self.input, bytes([modifiers, 0, key, 0, 0, 0, 0, 0]))
            return "ok"
        if words[0] == "control" and len(words) == 2:
            if not self.connection:
                return "error not connected"
            await self.device.notify_subscribers(self.controls, struct.pack("<H", int(words[1], 0)))
            return "ok"
        if words[0] == "lights":
            return f"ok lights={self.lights.value[0] if self.lights.value else 0}"
        if words[0] == "disconnect":
            if self.connection:
                await self.connection.disconnect()
            return "ok"
        if words[0] == "forget":
            if self.device.keystore:
                await self.device.keystore.delete_all()
            if self.connection:
                # The host may be dropping the link already, as when it forgot the keyboard first.
                with contextlib.suppress(hci.HCI_Error):
                    await self.connection.disconnect()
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
        keyboard = Keyboard(device)
        await device.power_on()
        await keyboard.advertise()

        server = await asyncio.start_server(keyboard.serve, "127.0.0.1", options.control)
        port = server.sockets[0].getsockname()[1]
        print(f"ready {port}", flush=True)
        async with server:
            await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
