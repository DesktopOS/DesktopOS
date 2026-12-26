"""A USB device played to QEMU's usb-redir, for the simulated devices beside this file.

They speak the usbredir protocol (https://gitlab.freedesktop.org/spice/usbredir) to QEMU, which connects over TCP and
shows the guest the device.
"""

from __future__ import annotations

import asyncio
import struct
from dataclasses import dataclass

# The protocol's packet types, the ones used here.
HELLO = 0
DEVICE_CONNECT = 1
DEVICE_DISCONNECT = 2
RESET = 3
INTERFACE_INFO = 4
EP_INFO = 5
SET_CONFIGURATION = 6
GET_CONFIGURATION = 7
CONFIGURATION_STATUS = 8
SET_ALT_SETTING = 9
GET_ALT_SETTING = 10
ALT_SETTING_STATUS = 11
START_ISO_STREAM = 12
STOP_ISO_STREAM = 13
ISO_STREAM_STATUS = 14
START_INTERRUPT_RECEIVING = 15
STOP_INTERRUPT_RECEIVING = 16
INTERRUPT_RECEIVING_STATUS = 17
CANCEL_DATA_PACKET = 21
CONTROL_PACKET = 100
BULK_PACKET = 101
ISO_PACKET = 102
INTERRUPT_PACKET = 103

SUCCESS = 0
CANCELLED = 1
IO_ERROR = 3
STALL = 4

# Capabilities: the device's version in its connect packet, and the three QEMU needs behind an xHCI controller, which
# are packet sizes in its endpoints', 64-bit identifiers and 32-bit bulk lengths.
CAPABILITIES = 1 << 1 | 1 << 4 | 1 << 5 | 1 << 6

# A packet's type, length and identifier. The hello, which comes before either side knows the other's capabilities, has
# a 32-bit identifier.
HEADER = struct.Struct("<IIQ")
HELLO_HEADER = struct.Struct("<III")

TYPE_CONTROL = 0
TYPE_ISO = 1
TYPE_BULK = 2
TYPE_INTERRUPT = 3
TYPE_NONE = 255

SPEED_FULL = 1
SPEED_HIGH = 2


@dataclass
class Endpoint:
    address: int
    kind: int
    interval: int
    interface: int
    packet: int


class Device:
    """One device, its class's part in what overrides these."""

    # What the hello calls it, its speed, its class, subclass and protocol, and the same of each interface.
    TITLE = b"DesktopOS simulated device"
    SPEED = SPEED_HIGH
    CLASS = (0, 0, 0)
    INTERFACES: tuple[tuple[int, int, int], ...] = ()

    def __init__(self, vendor: int, product: int, descriptor: bytes, configuration: bytes, name: str) -> None:
        self.vendor = vendor
        self.product = product
        self.descriptor = descriptor
        self.configuration = configuration
        self.name = name
        self.writer: asyncio.StreamWriter | None = None
        self.plugged = True
        # The highest alternate setting of each interface that has any but 0, and the one it is in.
        self.settings: dict[int, int] = {}
        self.selected: dict[int, int] = {}

    # For the class's part.

    def endpoints(self) -> list[Endpoint]:
        """The endpoints of the settings selected, but for the control endpoint."""
        raise NotImplementedError

    def stop(self) -> None:
        """The streams or transfers under way are over."""
        raise NotImplementedError

    def leave(self, interface: int) -> None:
        """The interface is about to be put in a setting, which ends its streams."""
        self.stop()

    def handle(self, kind: int, identifier: int, body: bytes) -> None:
        """A packet that is not the same for every device."""
        raise NotImplementedError

    def request(self, kind: int, request: int, value: int, index: int, data: bytes) -> bytes | None:
        """The class's control requests: the answer, or nothing to refuse one."""
        raise NotImplementedError

    # The protocol.

    def setting(self, interface: int = 1) -> int:
        return self.selected.get(interface, 0)

    def send(self, kind: int, identifier: int, body: bytes) -> None:
        if self.writer:
            header = HELLO_HEADER if kind == HELLO else HEADER
            self.writer.write(header.pack(kind, len(body), identifier) + body)

    def tell_endpoints(self) -> None:
        types = [TYPE_NONE] * 32
        intervals = [0] * 32
        interfaces = [0] * 32
        packets = [0] * 32
        types[0] = types[16] = TYPE_CONTROL
        packets[0] = packets[16] = 64
        for endpoint in self.endpoints():
            at = (endpoint.address & 15) + (16 if endpoint.address & 0x80 else 0)
            types[at] = endpoint.kind
            intervals[at] = endpoint.interval
            interfaces[at] = endpoint.interface
            packets[at] = endpoint.packet
        self.send(EP_INFO, 0, bytes(types + intervals + interfaces) + struct.pack("<32H", *packets))

    def connect(self) -> None:
        self.selected = {}
        count = len(self.INTERFACES)
        info = struct.pack("<I", count) + bytes(range(count)).ljust(32, b"\0")
        for field in range(3):
            info += bytes(interface[field] for interface in self.INTERFACES).ljust(32, b"\0")
        self.send(INTERFACE_INFO, 0, info)
        self.tell_endpoints()
        device = struct.pack("<BBBBHHH", self.SPEED, *self.CLASS, self.vendor, self.product, 0x0100)
        self.send(DEVICE_CONNECT, 0, device)

    async def serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        self.writer = writer
        self.send(HELLO, 0, self.TITLE.ljust(64, b"\0") + struct.pack("<I", CAPABILITIES))
        try:
            header = HELLO_HEADER
            while True:
                kind, length, identifier = header.unpack(await reader.readexactly(header.size))
                header = HEADER
                body = await reader.readexactly(length)
                self.received(kind, identifier, body)
                await writer.drain()
        except (asyncio.IncompleteReadError, ConnectionError):
            pass
        finally:
            self.stop()
            if self.writer is writer:
                self.writer = None
            writer.close()

    def received(self, kind: int, identifier: int, body: bytes) -> None:
        if kind == HELLO:
            if self.plugged:
                self.connect()
        elif kind == RESET:
            self.stop()
            self.selected = {}
        elif kind == SET_CONFIGURATION:
            self.stop()
            self.selected = {}
            self.tell_endpoints()
            self.send(CONFIGURATION_STATUS, identifier, bytes((SUCCESS, body[0])))
        elif kind == GET_CONFIGURATION:
            self.send(CONFIGURATION_STATUS, identifier, bytes((SUCCESS, 1)))
        elif kind == SET_ALT_SETTING:
            interface, setting = body[0], body[1]
            highest = self.settings.get(interface, 0)
            okay = setting <= highest
            if okay and highest:
                self.leave(interface)
                self.selected[interface] = setting
                self.tell_endpoints()
            self.send(ALT_SETTING_STATUS, identifier, bytes((SUCCESS if okay else STALL, interface, setting)))
        elif kind == GET_ALT_SETTING:
            self.send(ALT_SETTING_STATUS, identifier, bytes((SUCCESS, body[0], self.setting(body[0]))))
        elif kind == CONTROL_PACKET:
            self.control(identifier, body[:10], body[10:])
        else:
            self.handle(kind, identifier, body)

    def control(self, identifier: int, header: bytes, data: bytes) -> None:
        endpoint, request, kind, _, value, index, length = struct.unpack("<BBBBHHH", header)
        answer = self.answer(kind, request, value, index, data)
        status = STALL if answer is None else SUCCESS
        answer = (answer or b"")[:length]
        taken = len(answer) if kind & 0x80 else len(data)
        self.send(
            CONTROL_PACKET,
            identifier,
            struct.pack("<BBBBHHH", endpoint, request, kind, status, value, index, taken)
            + (answer if kind & 0x80 else b""),
        )

    def answer(self, kind: int, request: int, value: int, index: int, data: bytes) -> bytes | None:
        if kind == 0x80 and request == 6:
            if value == 0x0100:
                return self.descriptor
            if value == 0x0200:
                return self.configuration
            if value == 0x0300:
                return bytes((4, 3, 0x09, 0x04))
            if value >> 8 == 3:
                text = {1: "DesktopOS", 2: self.name}.get(value & 0xFF, "")
                coded = text.encode("utf-16-le")
                return bytes((2 + len(coded), 3)) + coded
            return None
        if kind == 0x80 and request == 0:
            return b"\0\0"
        if kind == 0x02 and request == 1:
            # An endpoint's halt cleared, which is how a bulk stream is stopped.
            self.stop()
            return b""
        if kind in (0x00, 0x01) and request in (1, 3):
            return b""
        return self.request(kind, request, value, index, data)

    # Taking the device away and putting it back.

    def unplug(self) -> None:
        self.plugged = False
        self.stop()
        self.send(DEVICE_DISCONNECT, 0, b"")

    def plug(self) -> None:
        self.plugged = True
        self.connect()
