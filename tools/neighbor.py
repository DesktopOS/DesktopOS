"""Another machine on the guest's link, as the suite's useLocalNames and useSmb need one
(services/network.md#testing-local-names).

QEMU's user network is a link with nobody else on it, which carries nothing sent to a group to the guest. Two of QEMU's
network filters put a machine there: one copies every frame the guest sends to this, and one gives the guest every frame
this sends. It has an address of its own, answers ARP and multicast DNS for its name and the SMB server it says it has,
and asks the guest about its names as a resolver that knows only plain DNS does. tools/run.py makes one for a test run.
"""

from __future__ import annotations

import contextlib
import os
import queue
import socket
import struct
import subprocess
import threading

A, PTR, TXT, AAAA, SRV = 1, 12, 16, 28, 33
KINDS = {"a": A, "ptr": PTR, "aaaa": AAAA, "srv": SRV}

# What it is called, and its own address on the link. The address it gives for its name is this machine's, as the guest
# sees it, where the SMB fixture is.
NAME = "neighbor.local"
SERVICE = "The Neighbor"
HARDWARE = bytes.fromhex("020000000077")
ADDRESS = socket.inet_aton("10.0.2.77")
SERVER = socket.inet_aton("10.0.2.2")

MULTICAST_DNS = 5353
GROUP = socket.inet_aton("224.0.0.251")
GROUP_HARDWARE = bytes.fromhex("01005e0000fb")
BROADCAST = b"\xff" * 6

IPV4, ARP, UDP = 0x0800, 0x0806, 17


def name_bytes(labels: list[str]) -> bytes:
    return b"".join(bytes([len(label.encode())]) + label.encode() for label in labels) + b"\0"


def record(labels: list[str], kind: int, data: bytes, flush: bool) -> bytes:
    return name_bytes(labels) + struct.pack(">HHIH", kind, 0x8001 if flush else 1, 120, len(data)) + data


def announcement(port: int) -> bytes:
    """What the neighbor says: its address, and the SMB server it has at `port`."""
    host = NAME.split(".")
    listed = ["_smb", "_tcp", "local"]
    instance = [SERVICE, *listed]
    records = [
        record(listed, PTR, name_bytes(instance), False),
        record(instance, SRV, struct.pack(">HHH", 0, 0, port) + name_bytes(host), True),
        record(instance, TXT, b"\0", True),
        record(host, A, SERVER, True),
    ]
    return struct.pack(">HHHHHH", 0, 0x8400, 0, len(records), 0, 0) + b"".join(records)


def read_name(message: bytes, at: int) -> tuple[str, int]:
    labels: list[str] = []
    while message[at]:
        labels.append(message[at + 1 : at + 1 + message[at]].decode(errors="replace"))
        at += 1 + message[at]
    return ".".join(labels), at + 1


def asked(message: bytes) -> list[str]:
    """The names a query asks about, in lower case, or none for an answer. The guest compresses no names."""
    _, flags, questions = struct.unpack(">HHH", message[:6])
    names = []
    at = 12
    for _ in range(0 if flags & 0x8000 else questions):
        name, at = read_name(message, at)
        names.append(name.lower())
        at += 4
    return names


def describe(message: bytes) -> list[str]:
    """Each record of an answer on a line: the name, the kind and what it says."""
    questions, *counts = struct.unpack(">HHHH", message[4:12])
    at = 12
    for _ in range(questions):
        _, at = read_name(message, at)
        at += 4
    lines = []
    for _ in range(sum(counts)):
        owner, at = read_name(message, at)
        kind, _, _, length = struct.unpack(">HHIH", message[at : at + 10])
        at += 10
        data = message[at : at + length]
        if kind in (A, AAAA):
            said = socket.inet_ntop(socket.AF_INET if kind == A else socket.AF_INET6, data)
        elif kind == PTR:
            said = read_name(message, at)[0]
        elif kind == SRV:
            said = f"{read_name(message, at + 6)[0]}:{struct.unpack('>H', data[4:6])[0]}"
        else:
            said = data.hex()
        at += length
        lines.append(f"{owner} {next((name for name, value in KINDS.items() if value == kind), kind)} {said}")
    return lines


def checksum(data: bytes) -> int:
    total = sum(struct.unpack(f">{len(data) // 2}H", data))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return ~total & 0xFFFF


def datagram(hardware: bytes, to: bytes, source: int, port: int, payload: bytes) -> bytes:
    """An Ethernet frame holding a UDP datagram of the neighbor's, with no UDP checksum, which IPv4 allows."""
    length = 20 + 8 + len(payload)
    header = struct.pack(">BBHHHBBH", 0x45, 0, length, 0, 0, 255, UDP, 0) + ADDRESS + to
    header = header[:10] + struct.pack(">H", checksum(header)) + header[12:]
    ethernet = hardware + HARDWARE + struct.pack(">H", IPV4)
    return ethernet + header + struct.pack(">HHHH", source, port, 8 + len(payload), 0) + payload


class Neighbor:
    """The neighbor of the guest whose user network is `netdev`, with an SMB server at `port`. `directory` holds the
    sockets QEMU reaches it at."""

    def __init__(self, directory: str, netdev: str, port: int) -> None:
        self.said = announcement(port)
        self.arguments: list[str] = []
        self.listeners = {}
        for name in ("heard", "said"):
            path = os.path.join(directory, name)
            self.listeners[name] = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.listeners[name].bind(path)
            self.listeners[name].listen(1)
            self.arguments += ["-chardev", f"socket,id=neighbor-{name},path={path},server=off"]
        # A filter's rx queue is what the guest sends, and its tx queue what the guest is sent.
        self.arguments += [
            "-object",
            f"filter-mirror,id=neighbor-mirror,netdev={netdev},queue=rx,outdev=neighbor-heard",
            "-object",
            f"filter-redirector,id=neighbor-redirector,netdev={netdev},queue=tx,indev=neighbor-said",
        ]
        self.sending: socket.socket | None = None
        self.answers: queue.Queue[bytes] = queue.Queue()
        self.port = 50000
        self.asking = threading.Lock()
        threading.Thread(target=self.run, daemon=True).start()

    @staticmethod
    def available(qemu: str) -> bool:
        listed = subprocess.run([qemu, "-object", "help"], capture_output=True, text=True, check=False).stdout
        return "filter-mirror" in listed and "filter-redirector" in listed

    def run(self) -> None:
        # One QEMU after another: a run that installs starts a new one for each boot.
        while True:
            heard, _ = self.listeners["heard"].accept()
            self.sending, _ = self.listeners["said"].accept()
            with heard, self.sending, heard.makefile("rb") as frames, contextlib.suppress(ConnectionError):
                while len(size := frames.read(4)) == 4:
                    self.hear(frames.read(struct.unpack(">I", size)[0]))
            self.sending = None

    def send(self, frame: bytes) -> None:
        if sending := self.sending:
            frame = frame.ljust(60, b"\0")
            sending.sendall(struct.pack(">I", len(frame)) + frame)

    def hear(self, frame: bytes) -> None:
        if len(frame) < 42:
            return
        kind = struct.unpack(">H", frame[12:14])[0]
        if kind == ARP:
            wanted = frame[38:42]
            if struct.unpack(">H", frame[20:22])[0] == 1 and wanted == ADDRESS:
                reply = frame[14:20] + struct.pack(">H", 2) + HARDWARE + ADDRESS + frame[22:32]
                self.send(frame[6:12] + HARDWARE + struct.pack(">H", ARP) + reply)
            return
        if kind != IPV4 or frame[14] != 0x45 or frame[23] != UDP:
            return
        port, length = struct.unpack(">HH", frame[36:40])
        payload = frame[42 : 34 + length]
        if frame[30:34] == GROUP and port == MULTICAST_DNS:
            mine = (NAME, "_smb._tcp.local", f"{SERVICE.lower()}._smb._tcp.local")
            if any(name in mine for name in asked(payload)):
                self.send(datagram(GROUP_HARDWARE, GROUP, MULTICAST_DNS, MULTICAST_DNS, self.said))
        elif frame[30:34] == ADDRESS and port == self.port:
            self.answers.put(payload)

    def ask(self, kind: str, name: str) -> list[str]:
        """The records the guest answers a question to the group with, or none if it does not answer."""
        question = name_bytes(name.split(".")) + struct.pack(">HH", KINDS[kind], 1)
        with self.asking:
            # A port of its own, so that a late answer to the last is not taken for this one's.
            self.port += 1
            while not self.answers.empty():
                self.answers.get()
            message = struct.pack(">HHHHHH", 7, 0, 1, 0, 0, 0) + question
            self.send(datagram(GROUP_HARDWARE, GROUP, self.port, MULTICAST_DNS, message))
            try:
                return describe(self.answers.get(timeout=1))
            except queue.Empty:
                return []
