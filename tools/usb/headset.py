#!/usr/bin/env python3
"""A USB headset for the test suite, on QEMU's usb-redir (usbredir.py).

It is a high-speed device of the USB Audio Class 2.0 (drivers/usbaudio.md#testing-under-qemu): headphones that take
24-bit stereo in 32 bits at the pace of the headset's own clock, which their feedback endpoint tells, and a 24-bit
microphone in mono. Both run on one clock, of 48 or 96 kHz, 0.2% fast against the bus. It comes up muted and turned
down.

What plays is checked to count: the left channel of a frame one more than of the frame before, in 16 bits, and the
right one its complement, with silence anywhere between. The microphone records such a count, in 16 bits as well.

The suite steers it over TCP, one command a line, each answered by one line starting "ok" or "error":

    state          "playing RATE FRAMES PACKETS SILENT WRONG", or "idle": since playback started, the frames that
                   were not silence, the packets, the frames of silence, and those out of order
    controls       "MUTE LEFT RIGHT": the headphones' mute, and their volumes in 1/256 dB
    lose COUNT     has the next COUNT packets of the microphone fail, as noise on the bus does
    plug, unplug   puts the device there, and takes it away. It begins unplugged.

    tools/usb/headset.py [--device PORT] [--control PORT]

It prints "ready DEVICE CONTROL", the ports, once it listens. tools/run.py starts it in test mode.
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import struct
import sys

from usbredir import (
    HEADER,
    IO_ERROR,
    ISO_PACKET,
    ISO_STREAM_STATUS,
    STALL,
    START_ISO_STREAM,
    STOP_ISO_STREAM,
    SUCCESS,
    TYPE_ISO,
    Device,
    Endpoint,
)

VENDOR, PRODUCT = 0x1209, 0xCA10
NAME = "Simulated Headset"

RATES = (48000, 96000)
FAST = 1.002

# How often what the headset sends goes out, a batch for the time that passed.
TICK = 0.01

# The endpoints: what plays, its feedback, and the microphone, with the interface of each, the bytes of a packet and
# bInterval, whose intervals are 1, 8 and 8 microframes.
PLAY, FEEDBACK, RECORD = 0x01, 0x81, 0x82
ENDPOINTS = {
    PLAY: Endpoint(PLAY, TYPE_ISO, 1, 1, 13 * 8),
    FEEDBACK: Endpoint(FEEDBACK, TYPE_ISO, 4, 1, 4),
    RECORD: Endpoint(RECORD, TYPE_ISO, 4, 2, 98 * 3),
}

# The units: a clock, the terminals of both streams, a mixer that adds the microphone to what plays, the headphones'
# feature unit, and the microphone's selector.
CLOCK, USB_IN, MICROPHONE, MIXER, FEATURE, HEADPHONES, SELECTOR, USB_OUT = 0x10, 1, 5, 7, 2, 3, 8, 6
HEADSET_TERMINAL, USB_TERMINAL = 0x0402, 0x0101

LOWEST, HIGHEST, STEP = -60 * 256, 6 * 256, 128


def descriptor(*parts: bytes) -> bytes:
    body = b"".join(parts)
    return bytes((len(body) + 1,)) + body


def control_interface() -> bytes:
    units = b"".join(
        (
            descriptor(struct.pack("<BBBBBBB", 0x24, 0x0A, CLOCK, 3, 7, 0, 0)),
            descriptor(struct.pack("<BBBHBBBIBHB", 0x24, 2, USB_IN, USB_TERMINAL, 0, CLOCK, 2, 3, 0, 0, 0)),
            descriptor(struct.pack("<BBBHBBBIBHB", 0x24, 2, MICROPHONE, HEADSET_TERMINAL, 0, CLOCK, 1, 0, 0, 0, 0)),
            descriptor(bytes((0x24, 4, MIXER, 2, MICROPHONE, USB_IN, 2)), struct.pack("<IBBB", 3, 0, 0, 0)),
            descriptor(struct.pack("<BBBBIIIB", 0x24, 6, FEATURE, MIXER, 3, 0xC, 0xC, 0)),
            descriptor(struct.pack("<BBBHBBBHB", 0x24, 3, HEADPHONES, HEADSET_TERMINAL, 0, FEATURE, CLOCK, 0, 0)),
            descriptor(bytes((0x24, 5, SELECTOR, 1, MICROPHONE, 0, 0))),
            descriptor(struct.pack("<BBBHBBBHB", 0x24, 3, USB_OUT, USB_TERMINAL, 0, SELECTOR, CLOCK, 0, 0)),
        )
    )
    return descriptor(struct.pack("<BBHBHB", 0x24, 1, 0x0200, 4, 9 + len(units), 0)) + units


def streaming(interface: int, terminal: int, channels: int, sample: int, endpoints: list[Endpoint]) -> bytes:
    parts = [
        bytes((9, 4, interface, 0, 0, 1, 2, 0x20, 0)),
        bytes((9, 4, interface, 1, len(endpoints), 1, 2, 0x20, 0)),
        descriptor(struct.pack("<BBBBBIBIB", 0x24, 1, terminal, 0, 1, 1, channels, (1 << channels) - 1, 0)),
        descriptor(bytes((0x24, 2, 1, sample, 24))),
    ]
    for endpoint in endpoints:
        attributes = 0x11 if endpoint.address == FEEDBACK else 0x05
        parts.append(struct.pack("<BBBBHB", 7, 5, endpoint.address, attributes, endpoint.packet, endpoint.interval))
        if endpoint.address != FEEDBACK:
            parts.append(descriptor(struct.pack("<BBBBBH", 0x25, 1, 0, 0, 0, 0)))
    return b"".join(parts)


def configuration() -> bytes:
    body = b"".join(
        (
            bytes((8, 11, 0, 3, 1, 0, 0x20, 0)),
            bytes((9, 4, 0, 0, 0, 1, 1, 0x20, 0)),
            control_interface(),
            streaming(1, USB_IN, 2, 4, [ENDPOINTS[PLAY], ENDPOINTS[FEEDBACK]]),
            streaming(2, USB_OUT, 1, 3, [ENDPOINTS[RECORD]]),
        )
    )
    return struct.pack("<BBHBBBBB", 9, 2, 9 + len(body), 3, 1, 0, 0x80, 50) + body


class Headset(Device):
    CLASS = (0xEF, 2, 1)
    INTERFACES = ((1, 1, 0x20), (1, 2, 0x20), (1, 2, 0x20))

    def __init__(self) -> None:
        described = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0200, *self.CLASS, 64, VENDOR, PRODUCT, 0x0100, 1, 2, 0, 1)
        super().__init__(VENDOR, PRODUCT, described, configuration(), NAME)
        self.settings = {1: 1, 2: 1}
        self.plugged = False
        self.sending: dict[int, asyncio.Task] = {}
        self.lose = 0
        self.power_on()

    def power_on(self) -> None:
        self.rate = RATES[0]
        self.muted = 1
        self.volumes = {1: LOWEST, 2: LOWEST}
        self.playing = False
        self.count_from_nothing()

    def count_from_nothing(self) -> None:
        self.frames = self.packets = self.silent = self.wrong = 0
        self.expected: int | None = None

    def connect(self) -> None:
        self.power_on()
        super().connect()

    # The streams.

    def endpoints(self) -> list[Endpoint]:
        return [endpoint for endpoint in ENDPOINTS.values() if self.setting(endpoint.interface)]

    def finish(self, address: int) -> None:
        if address == PLAY:
            self.playing = False
        elif task := self.sending.pop(address, None):
            task.cancel()

    def stop(self) -> None:
        for address in ENDPOINTS:
            self.finish(address)

    def leave(self, interface: int) -> None:
        for endpoint in ENDPOINTS.values():
            if endpoint.interface == interface:
                self.finish(endpoint.address)

    def handle(self, kind: int, identifier: int, body: bytes) -> None:
        if kind == START_ISO_STREAM:
            address = body[0]
            okay = address in ENDPOINTS and self.setting(ENDPOINTS[address].interface)
            self.send(ISO_STREAM_STATUS, identifier, bytes((SUCCESS if okay else STALL, address)))
            if not okay:
                return
            self.finish(address)
            if address == PLAY:
                self.count_from_nothing()
                self.playing = True
            else:
                sender = self.feedback() if address == FEEDBACK else self.recorded()
                self.sending[address] = asyncio.get_running_loop().create_task(sender)
        elif kind == STOP_ISO_STREAM:
            self.finish(body[0])
            self.send(ISO_STREAM_STATUS, identifier, bytes((SUCCESS, body[0])))
        elif kind == ISO_PACKET and body[0] == PLAY and self.playing:
            self.play(body[4:])

    def play(self, packet: bytes) -> None:
        self.packets += 1
        if len(packet) % 8:
            self.wrong += 1
            return
        for left, right in struct.iter_unpack("<ii", packet):
            if not left and not right:
                self.silent += 1
                continue
            count = (left >> 16) & 0xFFFF
            whole = not (left | right) & 0xFFFF and (right >> 16) & 0xFFFF == count ^ 0xFFFF
            if not whole or self.expected not in (None, count):
                self.wrong += 1
            self.expected = (count + 1) & 0xFFFF
            self.frames += 1

    async def send_paced(self, address: int, make) -> None:
        """A packet every millisecond, of what `make` returns, sent a tick's worth at a time."""
        loop = asyncio.get_running_loop()
        began = loop.time()
        sent = 0
        while True:
            parts = []
            while sent < (loop.time() - began) * 1000:
                status, payload = make()
                body = struct.pack("<BBH", address, status, len(payload)) + payload
                parts.append(HEADER.pack(ISO_PACKET, len(body), 0) + body)
                sent += 1
            if self.writer and parts:
                self.writer.write(b"".join(parts))
                await self.writer.drain()
            await asyncio.sleep(TICK)

    async def feedback(self) -> None:
        """The frames the headphones play in a microframe, in 16.16."""

        def make() -> tuple[int, bytes]:
            return SUCCESS, struct.pack("<I", round(self.rate * FAST / 8000 * 65536))

        await self.send_paced(FEEDBACK, make)

    async def recorded(self) -> None:
        packets = count = 0

        def make() -> tuple[int, bytes]:
            nonlocal packets, count
            packets += 1
            due = int(packets * self.rate * FAST / 1000)
            payload = b"".join(struct.pack("<BH", 0, frame & 0xFFFF) for frame in range(count, due))
            count = due
            if self.lose:
                self.lose -= 1
                return IO_ERROR, b""
            return SUCCESS, payload

        await self.send_paced(RECORD, make)

    # The class's requests: the current value or the range of a clock's rate, a mute, a volume and a selector.

    def request(self, kind: int, request: int, value: int, index: int, data: bytes) -> bytes | None:
        unit, control, channel = index >> 8, value >> 8, value & 0xFF
        if kind not in (0x21, 0xA1) or index & 0xFF or request not in (1, 2):
            return None
        setting, ranged = kind == 0x21, request == 2
        if (unit, value) == (CLOCK, 0x0100):
            if ranged and not setting:
                return struct.pack("<H", len(RATES)) + b"".join(struct.pack("<III", rate, rate, 0) for rate in RATES)
            if setting and not ranged and len(data) == 4 and int.from_bytes(data, "little") in RATES:
                self.rate = int.from_bytes(data, "little")
                return b""
            return None if setting else struct.pack("<I", self.rate)
        if (unit, value) == (FEATURE, 0x0100) and not ranged:
            if setting and len(data) == 1:
                self.muted = data[0]
                return b""
            return None if setting else bytes((self.muted,))
        if (unit, control) == (FEATURE, 2) and channel in self.volumes:
            if ranged and not setting:
                return struct.pack("<HhhH", 1, LOWEST, HIGHEST, STEP)
            if setting and not ranged and len(data) == 2:
                self.volumes[channel] = struct.unpack("<h", data)[0]
                return b""
            return None if setting else struct.pack("<h", self.volumes[channel])
        if (unit, value) == (SELECTOR, 0x0100) and not ranged:
            return (b"" if data == b"\x01" else None) if setting else b"\x01"
        return None

    # The suite's commands.

    def steered(self, words: list[str]) -> str:
        if words == ["state"]:
            if self.playing:
                return f"ok playing {self.rate} {self.frames} {self.packets} {self.silent} {self.wrong}"
            return "ok idle"
        if words == ["controls"]:
            return f"ok {self.muted} {self.volumes[1]} {self.volumes[2]}"
        if len(words) == 2 and words[0] == "lose" and words[1].isdigit():
            self.lose = int(words[1])
            return "ok"
        if words == ["plug"]:
            self.plug()
            return "ok"
        if words == ["unplug"]:
            self.unplug()
            return "ok"
        return "error unknown command"


async def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--device", type=int, default=0, help="where QEMU finds the headset (any free port)")
    parser.add_argument("--control", type=int, default=0, help="where the suite connects (any free port)")
    arguments = parser.parse_args()
    headset = Headset()

    async def steer(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        with contextlib.suppress(ConnectionError):
            while line := await reader.readline():
                writer.write((headset.steered(line.decode("utf-8", "replace").split()) + "\n").encode())
                await writer.drain()
        writer.close()

    servers = [
        await asyncio.start_server(headset.serve, "127.0.0.1", arguments.device),
        await asyncio.start_server(steer, "127.0.0.1", arguments.control),
    ]
    print("ready", *(server.sockets[0].getsockname()[1] for server in servers), flush=True)
    await asyncio.gather(*(server.serve_forever() for server in servers))


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
