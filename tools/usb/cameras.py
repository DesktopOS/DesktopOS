#!/usr/bin/env python3
"""USB cameras for the test suite, on QEMU's usb-redir.

Each is a device of the USB Video Class that this program plays by speaking the usbredir protocol
(https://gitlab.freedesktop.org/spice/usbredir) to QEMU, which connects over TCP and shows the guest the device. There
are two (drivers/camera.md#testing-under-qemu):

    color     isochronous, Motion JPEG at 1280x720 and 640x480 and YUYV at 320x240, UVC 1.1
    infrared  bulk, 8-bit luma at 320x240, UVC 1.5

Their pictures are eight color bars, white, yellow, cyan, green, magenta, red, blue and black, over a row of sixteen
cells that count the pictures in binary, the highest bit first, white for one. The infrared camera's bars are grays.
The JPEG pictures leave out the Huffman tables, as many cameras' do.

The suite steers them over TCP, one command a line after the camera's name, each answered by one line starting "ok" or
"error":

    color state          "streaming WIDTH HEIGHT PICTURES" with the pictures sent since it started, or "idle"
    color lose COUNT     has the next COUNT isochronous packets fail, as noise on the bus does
    color silence        stops sending pictures, until the guest starts the camera again
    color unplug         takes the device away
    color plug           puts it back

    tools/usb/cameras.py [--color PORT] [--infrared PORT] [--control PORT]

It prints "ready COLOR INFRARED CONTROL", the ports, once it listens. tools/run.py starts it in test mode, and
tools/drive.py with --camera.
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import struct
import sys
from dataclasses import dataclass, field

# usbredir's packet types, the ones used here.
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
CANCEL_DATA_PACKET = 21
CONTROL_PACKET = 100
BULK_PACKET = 101
ISO_PACKET = 102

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
TYPE_NONE = 255
SPEED_HIGH = 2

MICROFRAMES_PER_SECOND = 8000

# How often isochronous packets are sent, a batch for the time that passed.
TICK = 0.01

# White, yellow, cyan, green, magenta, red, blue and black at three quarters, as BT.601's luma, blue difference and red
# difference over the full range, which is JPEG's.
BARS = [
    (191, 128, 128),
    (169, 32, 143),
    (134, 160, 32),
    (112, 65, 48),
    (79, 191, 207),
    (57, 96, 223),
    (22, 223, 113),
    (0, 128, 128),
]
WHITE = (235, 128, 128)
BLACK = (0, 128, 128)
COUNTER_CELLS = 16


def cells(row: int, height: int, count: int) -> list[tuple[int, int, int]]:
    """The colors across a row of the picture, equally wide: the bars, or the counter in the bottom quarter."""
    if row < height * 3 // 4:
        return BARS
    return [WHITE if count >> (COUNTER_CELLS - 1 - bit) & 1 else BLACK for bit in range(COUNTER_CELLS)]


class Jpeg:
    """Pictures of flat 8 by 8 blocks as baseline JPEG, 4:2:2: a block is its DC coefficient and an end of block. Each
    row of blocks is a restart interval, so it is coded alone and the rows that repeat are coded once."""

    # The DC codes of ITU-T T.81's typical tables (K.3), luma's then chroma's, and their end-of-block codes.
    DC = (
        ("00", "010", "011", "100", "101", "110", "1110", "11110", "111110", "1111110", "11111110", "111111110"),
        ("00", "01", "10", "110", "1110", "11110", "111110", "1111110", "11111110", "111111110", "1111111110"),
    )
    END = ("1010", "00")

    def __init__(self, width: int, height: int) -> None:
        self.width = width
        self.height = height
        self.across = width // 16
        table = bytes([8] + [1] * 63)
        self.header = b"".join(
            (
                b"\xff\xd8",
                b"\xff\xdb\x00\x43\x00" + table,
                b"\xff\xdb\x00\x43\x01" + table,
                b"\xff\xdd\x00\x04" + struct.pack(">H", self.across),
                b"\xff\xc0\x00\x11\x08" + struct.pack(">HH", height, width),
                b"\x03\x01\x21\x00\x02\x11\x01\x03\x11\x01",
                b"\xff\xda\x00\x0c\x03\x01\x00\x02\x11\x03\x11\x00\x3f\x00",
            )
        )
        self.coded: dict[tuple[tuple[int, int, int], ...], bytes] = {}

    def block(self, table: int, difference: int) -> str:
        size = abs(difference).bit_length()
        bits = self.DC[table][size]
        if size:
            bits += format(difference if difference > 0 else difference + (1 << size) - 1, f"0{size}b")
        return bits + self.END[table]

    def row(self, colors: list[tuple[int, int, int]]) -> bytes:
        key = tuple(colors)
        if key not in self.coded:
            if len(self.coded) > 64:
                self.coded.clear()
            bits = []
            last = [0, 0, 0]
            for unit in range(self.across):
                # A flat block's DC coefficient is eight times its level less 128, over the table's 8.
                color = colors[unit * len(colors) // self.across]
                levels = [component - 128 for component in color]
                bits.append(self.block(0, levels[0] - last[0]))
                bits.append(self.block(0, 0))
                bits.append(self.block(1, levels[1] - last[1]))
                bits.append(self.block(1, levels[2] - last[2]))
                last = levels
            text = "".join(bits)
            text += "1" * (-len(text) % 8)
            data = int(text, 2).to_bytes(len(text) // 8, "big")
            self.coded[key] = data.replace(b"\xff", b"\xff\x00")
        return self.coded[key]

    def picture(self, count: int) -> bytes:
        parts = [self.header]
        rows = self.height // 8
        for row in range(rows):
            parts.append(self.row(cells(row * 8, self.height, count)))
            if row + 1 < rows:
                parts.append(bytes((0xFF, 0xD0 | row & 7)))
        parts.append(b"\xff\xd9")
        return b"".join(parts)


def limited(color: tuple[int, int, int]) -> tuple[int, int, int]:
    """A full-range color over video's narrower range, which uncompressed video has."""
    luma, blue, red = color
    return (16 + luma * 219 // 255, 128 + (blue - 128) * 224 // 255, 128 + (red - 128) * 224 // 255)


def yuyv_picture(width: int, height: int, count: int) -> bytes:
    def line(row: int) -> bytes:
        colors = [limited(color) for color in cells(row, height, count)]
        pairs = width // 2 // len(colors)
        return b"".join(bytes((luma, blue, luma, red)) * pairs for luma, blue, red in colors)

    bars = height * 3 // 4
    return line(0) * bars + line(bars) * (height - bars)


def gray_picture(width: int, height: int, count: int) -> bytes:
    def line(row: int) -> bytes:
        colors = cells(row, height, count)
        return b"".join(bytes((luma,)) * (width // len(colors)) for luma, _, _ in colors)

    bars = height * 3 // 4
    return line(0) * bars + line(bars) * (height - bars)


@dataclass
class Frame:
    """One size of one format, as the frame descriptor and the probe control number it."""

    format: int
    index: int
    kind: str
    width: int
    height: int
    intervals: list[int]
    largest: int


@dataclass
class Model:
    name: str
    vendor: int
    product: int
    version: int
    bulk: bool
    frames: list[Frame]
    # The isochronous endpoint's bytes a microframe, by alternate setting from 1, or a bulk one's packet.
    packets: list[int]
    # The most a payload holds: a whole number of packets, so that the end of one is told by its length alone.
    payload: int
    formats: bytes = b""
    descriptor: bytes = field(default=b"", init=False)
    configuration: bytes = field(default=b"", init=False)


def frame_descriptor(subtype: int, frame: Frame) -> bytes:
    return struct.pack(
        "<BBBBBHHIIIIB",
        26 + 4 * len(frame.intervals),
        0x24,
        subtype,
        frame.index,
        0,
        frame.width,
        frame.height,
        frame.largest * 8 * 5,
        frame.largest * 8 * 30,
        frame.largest,
        frame.intervals[0],
        len(frame.intervals),
    ) + struct.pack(f"<{len(frame.intervals)}I", *frame.intervals)


def guid(code: bytes) -> bytes:
    """An uncompressed format's identifier: a code of four bytes before the part they share."""
    return code + bytes.fromhex("00001000800000aa00389b71")


COLOR_MATCHING = bytes((6, 0x24, 0x0D, 1, 1, 4))


def color_camera() -> Model:
    jpeg = [
        Frame(1, 1, "mjpeg", 1280, 720, [333333], 1280 * 720 * 2),
        Frame(1, 2, "mjpeg", 640, 480, [333333, 666666], 640 * 480 * 2),
    ]
    raw = [Frame(2, 1, "yuyv", 320, 240, [333333, 1000000], 320 * 240 * 2)]
    formats = bytes((11, 0x24, 0x06, 1, len(jpeg), 1, 1, 0, 0, 0, 0))
    formats += b"".join(frame_descriptor(0x07, frame) for frame in jpeg) + COLOR_MATCHING
    formats += bytes((27, 0x24, 0x04, 2, len(raw))) + guid(b"YUY2") + bytes((16, 1, 0, 0, 0, 0))
    formats += b"".join(frame_descriptor(0x05, frame) for frame in raw) + COLOR_MATCHING
    return Model("Simulated Camera", 0x1209, 0xCA01, 0x0110, False, jpeg + raw, [256, 512, 1024], 1024, formats)


def infrared_camera() -> Model:
    gray = [Frame(1, 1, "gray", 320, 240, [666666], 320 * 240)]
    formats = bytes((27, 0x24, 0x04, 1, len(gray))) + guid(bytes((50, 0, 0, 0))) + bytes((8, 1, 0, 0, 0, 0))
    formats += b"".join(frame_descriptor(0x05, frame) for frame in gray) + COLOR_MATCHING
    return Model("Simulated Infrared Camera", 0x1209, 0xCA02, 0x0150, True, gray, [512], 8192, formats)


ENDPOINT = 0x81


def describe(model: Model) -> None:
    """Fills in the device and configuration descriptors: a control interface with a camera terminal and an output
    terminal, and the streaming interface it lists."""
    model.descriptor = struct.pack(
        "<BBHBBBBHHHBBBB", 18, 1, 0x0200, 0xEF, 2, 1, 64, model.vendor, model.product, 0x0100, 1, 2, 0, 1
    )
    units = bytes((18, 0x24, 0x02, 1, 0x01, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0))
    units += bytes((9, 0x24, 0x03, 2, 0x01, 0x01, 0, 1, 0))
    header = struct.pack("<BBBHHIBB", 13, 0x24, 0x01, model.version, 13 + len(units), 48000000, 1, 1)
    count = len({frame.format for frame in model.frames})
    inputs = struct.pack(
        "<BBBBHBBBBBBB", 13 + count, 0x24, 0x01, count, 13 + count + len(model.formats), ENDPOINT, 0, 2, 0, 0, 0, 1
    ) + bytes(count)
    protocol = 1 if model.version >= 0x0150 else 0
    parts = [
        bytes((8, 11, 0, 2, 0x0E, 3, protocol, 0)),
        bytes((9, 4, 0, 0, 0, 0x0E, 1, protocol, 0)),
        header,
        units,
        bytes((9, 4, 1, 0, 1 if model.bulk else 0, 0x0E, 2, protocol, 0)),
        inputs,
        model.formats,
    ]
    if model.bulk:
        parts.append(struct.pack("<BBBBHB", 7, 5, ENDPOINT, 2, model.packets[0], 0))
    else:
        for setting, packet in enumerate(model.packets, 1):
            parts.append(bytes((9, 4, 1, setting, 1, 0x0E, 2, protocol, 0)))
            parts.append(struct.pack("<BBBBHB", 7, 5, ENDPOINT, 5, packet, 1))
    body = b"".join(parts)
    model.configuration = struct.pack("<BBHBBBBB", 9, 2, 9 + len(body), 2, 1, 0, 0x80, 250) + body


class Camera:
    def __init__(self, model: Model) -> None:
        self.model = model
        self.writer: asyncio.StreamWriter | None = None
        self.plugged = True
        self.setting = 0
        self.probe = self.proposed(model.frames[0], model.frames[0].intervals[0])
        self.committed: tuple[Frame, int] | None = None
        self.sending: asyncio.Task | None = None
        self.bulk: list[tuple[int, int]] = []
        self.wanted = asyncio.Event()
        self.lose = 0
        self.silent = False
        self.pictures = 0
        self.coders: dict[tuple[int, int], Jpeg] = {}

    # The protocol.

    def send(self, kind: int, identifier: int, body: bytes) -> None:
        if self.writer:
            header = HELLO_HEADER if kind == HELLO else HEADER
            self.writer.write(header.pack(kind, len(body), identifier) + body)

    def endpoints(self) -> bytes:
        types = [TYPE_NONE] * 32
        intervals = [0] * 32
        interfaces = [0] * 32
        packets = [0] * 32
        types[0] = types[16] = TYPE_CONTROL
        packets[0] = packets[16] = 64
        if self.model.bulk or self.setting:
            types[17] = TYPE_BULK if self.model.bulk else TYPE_ISO
            intervals[17] = 0 if self.model.bulk else 1
            interfaces[17] = 1
            packets[17] = self.model.packets[0 if self.model.bulk else self.setting - 1]
        return bytes(types + intervals + interfaces) + struct.pack("<32H", *packets)

    def connect(self) -> None:
        protocol = 1 if self.model.version >= 0x0150 else 0
        self.setting = 0
        self.send(
            INTERFACE_INFO,
            0,
            struct.pack("<I", 2)
            + bytes((0, 1)).ljust(32, b"\0")
            + bytes((0x0E, 0x0E)).ljust(32, b"\0")
            + bytes((1, 2)).ljust(32, b"\0")
            + bytes((protocol, protocol)).ljust(32, b"\0"),
        )
        self.send(EP_INFO, 0, self.endpoints())
        self.send(
            DEVICE_CONNECT,
            0,
            struct.pack("<BBBBHHH", SPEED_HIGH, 0xEF, 2, 1, self.model.vendor, self.model.product, 0x0100),
        )

    async def serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        self.writer = writer
        self.send(HELLO, 0, b"DesktopOS simulated camera".ljust(64, b"\0") + struct.pack("<I", CAPABILITIES))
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
            self.setting = 0
        elif kind == SET_CONFIGURATION:
            self.stop()
            self.setting = 0
            self.send(EP_INFO, 0, self.endpoints())
            self.send(CONFIGURATION_STATUS, identifier, bytes((SUCCESS, body[0])))
        elif kind == GET_CONFIGURATION:
            self.send(CONFIGURATION_STATUS, identifier, bytes((SUCCESS, 1)))
        elif kind == SET_ALT_SETTING:
            interface, setting = body[0], body[1]
            okay = setting == 0 or (interface == 1 and not self.model.bulk and setting <= len(self.model.packets))
            if okay and interface == 1:
                self.stop()
                self.setting = setting
                self.send(EP_INFO, 0, self.endpoints())
            self.send(ALT_SETTING_STATUS, identifier, bytes((SUCCESS if okay else STALL, interface, setting)))
        elif kind == GET_ALT_SETTING:
            self.send(ALT_SETTING_STATUS, identifier, bytes((SUCCESS, body[0], self.setting if body[0] else 0)))
        elif kind == START_ISO_STREAM:
            okay = self.setting and self.committed
            self.send(ISO_STREAM_STATUS, identifier, bytes((SUCCESS if okay else STALL, body[0])))
            if okay:
                self.start(self.isochronous())
        elif kind == STOP_ISO_STREAM:
            self.stop()
            self.send(ISO_STREAM_STATUS, identifier, bytes((SUCCESS, body[0])))
        elif kind == CONTROL_PACKET:
            self.control(identifier, body[:10], body[10:])
        elif kind == BULK_PACKET:
            endpoint, _, length = struct.unpack_from("<BBH", body)
            if endpoint == ENDPOINT:
                self.bulk.append((identifier, length))
                self.wanted.set()
                if not self.sending and self.committed:
                    self.start(self.payloads())
        elif kind == CANCEL_DATA_PACKET:
            for waiting in list(self.bulk):
                if waiting[0] == identifier:
                    self.bulk.remove(waiting)
                    self.send(BULK_PACKET, identifier, struct.pack("<BBHIH", ENDPOINT, CANCELLED, 0, 0, 0))
            if not self.bulk:
                self.stop()

    # The device's requests.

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
                return self.model.descriptor
            if value == 0x0200:
                return self.model.configuration
            if value == 0x0300:
                return bytes((4, 3, 0x09, 0x04))
            if value >> 8 == 3:
                text = {1: "DesktopOS", 2: f"{self.model.name}: {self.model.name}"}.get(value & 0xFF, "")
                coded = text.encode("utf-16-le")
                return bytes((2 + len(coded), 3)) + coded
            return None
        if kind == 0x80 and request == 0:
            return b"\0\0"
        if kind == 0x02 and request == 1:
            # An endpoint's halt cleared, which is how a bulk camera is stopped.
            self.stop()
            return b""
        if kind in (0x00, 0x01) and request in (1, 3):
            return b""
        if index & 0xFF == 1 and value in (0x0100, 0x0200):
            return self.negotiate(kind, request, value, data)
        return None

    def proposed(self, frame: Frame, interval: int) -> bytes:
        length = 26 if self.model.version < 0x0110 else 34 if self.model.version < 0x0150 else 48
        control = struct.pack(
            "<HBBIHHHHHII", 1, frame.format, frame.index, interval, 0, 0, 0, 0, 32, frame.largest, self.payload(frame)
        )
        return control.ljust(length, b"\0")

    def payload(self, frame: Frame) -> int:
        if self.model.bulk:
            return self.model.payload
        # Motion JPEG fits the smallest setting but one, and uncompressed video needs the largest.
        return 512 if frame.kind == "mjpeg" else 1024

    def negotiate(self, kind: int, request: int, value: int, data: bytes) -> bytes | None:
        if kind == 0xA1 and request in (0x81, 0x82, 0x83, 0x87):
            return self.probe
        if kind != 0x21 or request != 0x01 or len(data) < 26:
            return None
        chosen = [frame for frame in self.model.frames if (frame.format, frame.index) == (data[2], data[3])]
        if not chosen:
            return None
        frame = chosen[0]
        asked = struct.unpack_from("<I", data, 4)[0]
        interval = min(frame.intervals, key=lambda each: abs(each - asked))
        self.probe = self.proposed(frame, interval)
        if value == 0x0200:
            self.committed = (frame, interval)
            self.silent = False
        return b""

    # The pictures.

    def picture(self, frame: Frame, count: int) -> bytes:
        if frame.kind == "yuyv":
            return yuyv_picture(frame.width, frame.height, count)
        if frame.kind == "gray":
            return gray_picture(frame.width, frame.height, count)
        size = (frame.width, frame.height)
        return self.coders.setdefault(size, Jpeg(*size)).picture(count)

    def start(self, sender) -> None:
        self.stop(keep=True)
        self.pictures = 0
        self.sending = asyncio.get_running_loop().create_task(sender)

    def stop(self, keep: bool = False) -> None:
        if self.sending:
            self.sending.cancel()
            self.sending = None
        if not keep:
            self.bulk.clear()

    async def isochronous(self) -> None:
        """A packet every microframe, sent a tick's worth at a time: a payload while there is a picture to send, and
        empty between one picture and the next."""
        frame, interval = self.committed
        packet = self.model.packets[self.setting - 1]
        loop = asyncio.get_running_loop()
        began = loop.time()
        sent = 0
        data = b""
        at = 0
        while True:
            due = int((loop.time() - began) * MICROFRAMES_PER_SECOND) + 1
            parts = []
            while sent < due:
                # The next picture begins at its time, or once the one before is sent.
                due_now = sent * 10_000_000 >= self.pictures * interval * MICROFRAMES_PER_SECOND
                if at >= len(data) and due_now and not self.silent:
                    data = self.picture(frame, self.pictures)
                    at = 0
                    self.pictures += 1
                payload = b""
                if at < len(data):
                    room = packet - 12
                    last = at + room >= len(data)
                    flags = 0x80 | (self.pictures & 1) | (2 if last else 0)
                    payload = bytes((12, flags)) + bytes(10) + data[at : at + room]
                    at += room
                status = SUCCESS
                if self.lose:
                    self.lose -= 1
                    status, payload = IO_ERROR, b""
                body = struct.pack("<BBH", ENDPOINT, status, len(payload)) + payload
                parts.append(HEADER.pack(ISO_PACKET, len(body), 0) + body)
                sent += 1
            if self.writer and parts:
                self.writer.write(b"".join(parts))
                await self.writer.drain()
            await asyncio.sleep(TICK)

    async def payloads(self) -> None:
        """Payloads of the size negotiated, each filling the transfers the guest has queued."""
        frame, interval = self.committed
        loop = asyncio.get_running_loop()
        began = loop.time()
        while True:
            wait = began + self.pictures * interval / 10_000_000 - loop.time()
            if wait > 0:
                await asyncio.sleep(wait)
            if self.silent:
                await asyncio.sleep(TICK)
                began = loop.time()
                continue
            data = self.picture(frame, self.pictures)
            self.pictures += 1
            room = self.model.payload - 2
            for at in range(0, len(data), room):
                flags = 0x80 | (self.pictures & 1) | (2 if at + room >= len(data) else 0)
                payload = bytes((2, flags)) + data[at : at + room]
                while payload:
                    while not self.bulk:
                        self.wanted.clear()
                        await self.wanted.wait()
                    identifier, length = self.bulk.pop(0)
                    part, payload = payload[:length], payload[length:]
                    header = struct.pack("<BBHIH", ENDPOINT, SUCCESS, len(part), 0, 0)
                    self.send(BULK_PACKET, identifier, header + part)
            if self.writer:
                await self.writer.drain()

    # The suite's commands.

    def steered(self, words: list[str]) -> str:
        if words == ["state"]:
            if self.sending and self.committed:
                frame = self.committed[0]
                return f"ok streaming {frame.width} {frame.height} {self.pictures}"
            return "ok idle"
        if len(words) == 2 and words[0] == "lose" and words[1].isdigit():
            self.lose = int(words[1])
            return "ok"
        if words == ["silence"]:
            self.silent = True
            return "ok"
        if words == ["unplug"]:
            self.plugged = False
            self.stop()
            self.send(DEVICE_DISCONNECT, 0, b"")
            return "ok"
        if words == ["plug"]:
            self.plugged = True
            self.connect()
            return "ok"
        return "error unknown command"


async def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--color", type=int, default=0, help="where QEMU finds the color camera (any free port)")
    parser.add_argument("--infrared", type=int, default=0, help="where QEMU finds the infrared one (any free port)")
    parser.add_argument("--control", type=int, default=0, help="where the suite connects (any free port)")
    arguments = parser.parse_args()

    models = {"color": color_camera(), "infrared": infrared_camera()}
    for model in models.values():
        describe(model)
    cameras = {name: Camera(model) for name, model in models.items()}

    async def steer(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        with contextlib.suppress(ConnectionError):
            while line := await reader.readline():
                name, *words = line.decode("utf-8", "replace").split() or [""]
                answer = cameras[name].steered(words) if name in cameras else "error unknown camera"
                writer.write((answer + "\n").encode())
                await writer.drain()
        writer.close()

    servers = [
        await asyncio.start_server(cameras["color"].serve, "127.0.0.1", arguments.color),
        await asyncio.start_server(cameras["infrared"].serve, "127.0.0.1", arguments.infrared),
        await asyncio.start_server(steer, "127.0.0.1", arguments.control),
    ]
    print("ready", *(server.sockets[0].getsockname()[1] for server in servers), flush=True)
    await asyncio.gather(*(server.serve_forever() for server in servers))


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
