#!/usr/bin/env python3
"""A Bluetooth adapter for the test suite, on QEMU's usb-redir (usbredir.py).

It has the interfaces the HCI USB transport gives one (Core 5.3, Vol 4, Part B), and carries what crosses them to and
from a controller that speaks H4 over TCP, RootCanal's (drivers/bluetooth.md#testing-under-qemu). Commands are class
requests, events come on an interrupt endpoint, ACL data goes over bulk ones, and voice over isochronous ones, whose
packets are as long as the alternate setting has them. It loses one voice packet in LOSE on the way to the guest, as
noise on a bus does.

    tools/usb/bluetooth.py --controller PORT [--usb PORT]

It prints "ready PORT", where QEMU finds it, once it listens. tools/run.py starts it with --bluetooth usb.
"""

from __future__ import annotations

import argparse
import asyncio
import logging
import struct
import sys
from collections import deque

from usbredir import (
    BULK_PACKET,
    CANCEL_DATA_PACKET,
    CANCELLED,
    INTERRUPT_PACKET,
    INTERRUPT_RECEIVING_STATUS,
    IO_ERROR,
    ISO_PACKET,
    ISO_STREAM_STATUS,
    SPEED_FULL,
    STALL,
    START_INTERRUPT_RECEIVING,
    START_ISO_STREAM,
    STOP_INTERRUPT_RECEIVING,
    STOP_ISO_STREAM,
    SUCCESS,
    TYPE_BULK,
    TYPE_INTERRUPT,
    TYPE_ISO,
    Device,
    Endpoint,
)

EVENTS_IN = 0x81
ACL_OUT = 0x02
ACL_IN = 0x82
VOICE_OUT = 0x03
VOICE_IN = 0x83
PACKET = 64

# The voice endpoints' packets by alternate setting from 1, and the payload of the HCI packets each brings (Part B,
# 2.1.1): what fits a whole number of the setting's packets with its header of three bytes, and the last one mSBC's
# packets whole.
VOICE_PACKETS = (9, 17, 25, 33, 49, 63)
VOICE_PAYLOADS = (24, 48, 72, 96, 144, 60)

LOSE = 700

# H4's kinds of packet, with the length of each header and where in it the length that follows is.
COMMAND = 1
ACL = 2
VOICE = 3
EVENT = 4
ISO = 5
HEADERS = {ACL: (4, "<2xH"), VOICE: (3, "<2xB"), EVENT: (2, "<xB"), ISO: (4, "<2xH")}


def interface(number: int, setting: int, endpoints: list[tuple[int, int, int, int]]) -> bytes:
    parts = [bytes((9, 4, number, setting, len(endpoints), 0xE0, 1, 1, 0))]
    parts += [struct.pack("<BBBBHB", 7, 5, *endpoint) for endpoint in endpoints]
    return b"".join(parts)


def describe() -> tuple[bytes, bytes]:
    """The device and configuration descriptors."""
    device = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0200, 0xE0, 1, 1, 64, 0x1209, 0xCA03, 0x0100, 1, 2, 0, 1)
    body = interface(0, 0, [(EVENTS_IN, 3, PACKET, 1), (ACL_OUT, 2, PACKET, 0), (ACL_IN, 2, PACKET, 0)])
    for setting, packet in enumerate((0, *VOICE_PACKETS)):
        body += interface(1, setting, [(VOICE_OUT, 1, packet, 1), (VOICE_IN, 1, packet, 1)])
    return device, struct.pack("<BBHBBBBB", 9, 2, 9 + len(body), 2, 1, 0, 0xE0, 50) + body


class Adapter(Device):
    TITLE = b"DesktopOS simulated Bluetooth adapter"
    SPEED = SPEED_FULL
    CLASS = (0xE0, 1, 1)
    INTERFACES = ((0xE0, 1, 1), (0xE0, 1, 1))

    def __init__(self, controller: asyncio.StreamWriter) -> None:
        super().__init__(0x1209, 0xCA03, *describe(), "Simulated Bluetooth Adapter")
        self.settings = {1: len(VOICE_PACKETS)}
        self.controller = controller
        self.listening = False
        # Events and ACL data the guest has yet to ask for, and the transfers that wait for ACL data.
        self.events: deque[bytes] = deque()
        self.data: deque[bytes] = deque()
        self.waiting: deque[tuple[int, int]] = deque()
        # What of a packet of ACL data and of voice came from the guest so far, and voice on its way there: samples,
        # then the USB packets of whole HCI ones.
        self.outgoing = b""
        self.spoken = b""
        self.handle_of_voice = b"\0\0"
        self.heard = b""
        self.parts: deque[bytes] = deque()
        self.sent = 0
        self.speaking: asyncio.Task[None] | None = None

    def endpoints(self) -> list[Endpoint]:
        packet = VOICE_PACKETS[self.setting() - 1] if self.setting() else 0
        return [
            Endpoint(EVENTS_IN, TYPE_INTERRUPT, 1, 0, PACKET),
            Endpoint(ACL_OUT, TYPE_BULK, 0, 0, PACKET),
            Endpoint(ACL_IN, TYPE_BULK, 0, 0, PACKET),
            Endpoint(VOICE_OUT, TYPE_ISO, 1, 1, packet),
            Endpoint(VOICE_IN, TYPE_ISO, 1, 1, packet),
        ]

    def stop(self) -> None:
        if self.speaking:
            self.speaking.cancel()
            self.speaking = None
        self.spoken = self.heard = b""
        self.parts.clear()

    # From the guest.

    def request(self, kind: int, request: int, value: int, index: int, data: bytes) -> bytes | None:
        if kind != 0x20 or request != 0:
            return None
        self.controller.write(bytes((COMMAND,)) + data)
        return b""

    def handle(self, kind: int, identifier: int, body: bytes) -> None:
        if kind == START_INTERRUPT_RECEIVING:
            self.listening = True
            self.send(INTERRUPT_RECEIVING_STATUS, identifier, bytes((SUCCESS, body[0])))
            self.tell()
        elif kind == STOP_INTERRUPT_RECEIVING:
            self.listening = False
            self.send(INTERRUPT_RECEIVING_STATUS, identifier, bytes((SUCCESS, body[0])))
        elif kind == BULK_PACKET:
            endpoint, _, low, _, high = struct.unpack_from("<BBHIH", body)
            length = low | high << 16
            if endpoint == ACL_IN:
                self.waiting.append((identifier, length))
                self.tell()
            else:
                self.outgoing = self.forward(ACL, self.outgoing + body[10:])
                self.send(BULK_PACKET, identifier, struct.pack("<BBHIH", endpoint, SUCCESS, low, 0, high))
        elif kind == CANCEL_DATA_PACKET:
            for transfer in list(self.waiting):
                if transfer[0] == identifier:
                    self.waiting.remove(transfer)
                    self.send(BULK_PACKET, identifier, struct.pack("<BBHIH", ACL_IN, CANCELLED, 0, 0, 0))
        elif kind == START_ISO_STREAM:
            self.send(ISO_STREAM_STATUS, identifier, bytes((SUCCESS if self.setting() else STALL, body[0])))
            if self.setting() and body[0] == VOICE_IN and not self.speaking:
                self.speaking = asyncio.create_task(self.speak())
        elif kind == STOP_ISO_STREAM:
            if body[0] == VOICE_IN:
                self.stop()
            self.send(ISO_STREAM_STATUS, identifier, bytes((SUCCESS, body[0])))
        elif kind == ISO_PACKET and body[0] == VOICE_OUT:
            packet = body[4:]
            if len(packet) > VOICE_PACKETS[self.setting() - 1]:
                logging.warning("a voice packet of %d bytes is longer than its endpoint's", len(packet))
            self.spoken = self.forward(VOICE, self.spoken + packet)

    def forward(self, kind: int, data: bytes) -> bytes:
        """Gives the controller each whole packet, and answers what is left."""
        header, layout = HEADERS[kind]
        while len(data) >= header:
            whole = header + struct.unpack_from(layout, data)[0]
            if len(data) < whole:
                break
            self.controller.write(bytes((kind,)) + data[:whole])
            data = data[whole:]
        return data

    # To the guest.

    async def listen(self, reader: asyncio.StreamReader) -> None:
        while True:
            kind = (await reader.readexactly(1))[0]
            header, layout = HEADERS[kind]
            packet = await reader.readexactly(header)
            packet += await reader.readexactly(struct.unpack(layout, packet)[0])
            if kind == EVENT:
                self.events += (packet[at : at + PACKET] for at in range(0, len(packet), PACKET))
            elif kind == ACL:
                self.data.append(packet)
            elif kind == VOICE and self.setting():
                self.hear(packet)
            self.tell()

    def tell(self) -> None:
        while self.listening and self.events:
            part = self.events.popleft()
            self.send(INTERRUPT_PACKET, 0, struct.pack("<BBH", EVENTS_IN, SUCCESS, len(part)) + part)
        while self.waiting and self.data:
            identifier, length = self.waiting.popleft()
            packet = self.data.popleft()
            if len(packet) > length:
                self.data.appendleft(packet[length:])
                packet = packet[:length]
            header = struct.pack("<BBHIH", ACL_IN, SUCCESS, len(packet) & 0xFFFF, 0, len(packet) >> 16)
            self.send(BULK_PACKET, identifier, header + packet)

    def hear(self, packet: bytes) -> None:
        """Takes voice from the air, whose packets are of its own lengths, and cuts it as the setting has it."""
        self.handle_of_voice = packet[:2]
        self.heard += packet[3:]
        payload = VOICE_PAYLOADS[self.setting() - 1]
        size = VOICE_PACKETS[self.setting() - 1]
        while len(self.heard) >= payload:
            whole = self.handle_of_voice + bytes((payload,)) + self.heard[:payload]
            self.heard = self.heard[payload:]
            self.parts += (whole[at : at + size] for at in range(0, len(whole), size))

    async def speak(self) -> None:
        """A packet each millisecond, of voice while there is any."""
        loop = asyncio.get_running_loop()
        began = loop.time()
        ticks = 0
        while True:
            while ticks < (loop.time() - began) * 1000:
                ticks += 1
                part = self.parts.popleft() if self.parts else b""
                self.sent += bool(part)
                lost = bool(part) and self.sent % LOSE == 0
                status = IO_ERROR if lost else SUCCESS
                part = b"" if lost else part
                self.send(ISO_PACKET, 0, struct.pack("<BBH", VOICE_IN, status, len(part)) + part)
            await asyncio.sleep(0.002)


async def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--controller", type=int, required=True, help="the port of the controller, which speaks H4")
    parser.add_argument("--usb", type=int, default=0, help="where QEMU finds the adapter (any free port)")
    arguments = parser.parse_args()

    logging.basicConfig(level=logging.WARNING)
    reader, writer = await asyncio.open_connection("127.0.0.1", arguments.controller)
    adapter = Adapter(writer)
    server = await asyncio.start_server(adapter.serve, "127.0.0.1", arguments.usb)
    print("ready", server.sockets[0].getsockname()[1], flush=True)
    await asyncio.gather(server.serve_forever(), adapter.listen(reader))


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except (KeyboardInterrupt, asyncio.IncompleteReadError):
        sys.exit(0)
