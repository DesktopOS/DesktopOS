"""Decode traced RPC messages and report them as a program's calls, with what services did to answer each.

The guest records each message as it crosses a channel (library/trace.md#messages): a TraceMessage, the message
header and a prefix of its Cap'n Proto payload. This reads those records against the description of every schema the
build writes (build/<arch>/rpc-schemas.json, from tools/capnpc-desktop.py --describe), pairs each call with its reply
by channel and transaction, nests the calls a service made under the call it was answering, and prints them.

The decoder reads the Cap'n Proto wire format itself rather than through pycapnp, since a payload is often cut short:
what the prefix holds is shown, and what it does not is shown as "…"."""

from __future__ import annotations

import json
import os
import re
import struct
from collections import defaultdict
from dataclasses import dataclass, field

# common-include/desktop/trace_record.h: TraceMessage, then the message header, then a TraceMessageHandle for each
# handle described, then the payload prefix.
CAPTURE = struct.Struct("<QQIiBBBBI")
HANDLE = struct.Struct("<QII")

# user-include/base/rpc/envelope.h: MessageHeader.
HEADER = struct.Struct("<IIQQHBBi")
MAGIC = 0x44525003

KIND_CALL = 0
KIND_REPLY = 1
KIND_ONE_WAY = 2

FLAG_ERROR = 1 << 0

# TraceMessage.flags.
WITHHELD = 1 << 0
TRACED = 1 << 1

# kTraceFlowCaptured: the mark on a flow a traced program started or adopted. Flows are compared without it.
FLOW_MARK = 1 << 63

# common-include/base/system/handle.h's ObjectType, by value, as a handle is named in a message.
OBJECT_TYPES = [
    "none",
    "address space",
    "channel",
    "pageset",
    "port",
    "process",
    "thread",
    "timer",
    "vmar",
    "system",
    "interrupt",
    "pager",
    "pressure",
    "event",
    "exception",
    "suspension",
    "device",
    "attention",
]

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ERRORS_HEADER = os.path.join(ROOT, "common-include", "base", "system", "systemcall.h")

# How much of a value a line shows.
TEXT_LIMIT = 64
DATA_LIMIT = 16
LIST_LIMIT = 8
DEPTH_LIMIT = 8

HANDLE_PRESENT = 0xFFFFFFFF


def error_names(path: str = ERRORS_HEADER) -> dict[int, str]:
    """SystemCallError's names by value, read from its declaration so a new status needs no change here."""
    try:
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
    except OSError:
        return {}

    body = text[text.find("enum class SystemCallError") :]
    body = body[: body.find("};")]
    return {int(value): name for name, value in re.findall(r"\b(k[A-Za-z]+)\s*=\s*(-?\d+)", body)}


ERRORS = error_names()


def status_name(status: int) -> str:
    return ERRORS.get(status, f"status {status}")


@dataclass
class Message:
    """One kMessage record: a message as one end wrote or read it."""

    timestamp: int
    process: int
    thread: int
    channel: int
    peer: int
    length: int
    write_status: int
    read: bool
    withheld: bool
    traced: bool
    handle_count: int
    handles: list[tuple[int, int, int]]
    txid: int
    interface: int
    flow: int
    ordinal: int
    kind: int
    flags: int
    status: int
    payload: bytes

    @property
    def flow_id(self) -> int:
        return self.flow & ~FLOW_MARK

    @property
    def error(self) -> bool:
        return bool(self.flags & FLAG_ERROR)


def parse(timestamp: int, process: int, thread: int, data: bytes) -> Message | None:
    """A kMessage record's data, or None if it is too short to hold what it claims."""
    fixed = CAPTURE.size + HEADER.size
    if len(data) < fixed:
        return None

    channel, peer, length, write_status, direction, flags, handle_count, described, _ = CAPTURE.unpack_from(data, 0)
    txid, magic, interface, flow, ordinal, kind, message_flags, status = HEADER.unpack_from(data, CAPTURE.size)
    if magic != MAGIC or len(data) < fixed + described * HANDLE.size:
        return None

    handles = [HANDLE.unpack_from(data, fixed + index * HANDLE.size) for index in range(described)]
    payload = data[fixed + described * HANDLE.size :]
    return Message(
        timestamp,
        process,
        thread,
        channel,
        peer,
        length,
        write_status,
        direction == 1,
        bool(flags & WITHHELD),
        bool(flags & TRACED),
        handle_count,
        handles,
        txid,
        interface,
        flow,
        ordinal,
        kind,
        message_flags,
        status,
        payload,
    )


class Schemas:
    """The build's description of every interface, struct and enum, by ID."""

    def __init__(self, description: dict):
        self.interfaces = {int(key, 16): value for key, value in description.get("interfaces", {}).items()}
        self.structs = {int(key, 16): value for key, value in description.get("structs", {}).items()}
        self.enums = {int(key, 16): value for key, value in description.get("enums", {}).items()}

    @classmethod
    def load(cls, path: str) -> Schemas:
        with open(path, encoding="utf-8") as handle:
            return cls(json.load(handle))

    def method(self, interface: int, ordinal: int) -> tuple[str, dict | None]:
        """The method's "Interface.method" name and description, or a name made of the numbers for one unknown."""
        described = self.interfaces.get(interface)
        if described is None:
            return f"{interface:#x}.@{ordinal}", None
        methods = described["methods"]
        if ordinal >= len(methods):
            return f"{described['name']}.@{ordinal}", None
        return f"{described['name']}.{methods[ordinal]['name']}", methods[ordinal]


class Missing(Exception):
    """A read past what the record captured: the payload was cut short there."""


class Malformed(Exception):
    """A read the message's own framing does not allow."""


@dataclass
class StructRef:
    segment: int
    data: int
    data_words: int
    pointer: int
    pointers: int


@dataclass
class ListRef:
    segment: int
    start: int
    size: int
    count: int
    # For a composite list, each element's data and pointer words.
    data_words: int = 0
    pointers: int = 0


class Wire:
    """A Cap'n Proto message in stream framing, of which only `payload` was captured out of `length` bytes."""

    def __init__(self, payload: bytes, length: int):
        self.payload = payload
        if len(payload) < 4:
            raise Missing()

        count = struct.unpack_from("<I", payload, 0)[0] + 1
        if count > 512:
            raise Malformed()

        table = ((count + 2) // 2) * 8
        if len(payload) < 4 + 4 * count:
            raise Missing()

        sizes = struct.unpack_from(f"<{count}I", payload, 4)
        self.segments = []
        at = table
        for size in sizes:
            self.segments.append((at, size))
            at += size * 8

        if at > max(length, len(payload)):
            raise Malformed()

    def word(self, segment: int, index: int) -> int:
        if segment >= len(self.segments):
            raise Malformed()
        start, size = self.segments[segment]
        if index < 0 or index >= size:
            raise Malformed()
        return self.bytes_at(start + index * 8, 8, as_int=True)

    def bytes_at(self, at: int, count: int, as_int: bool = False):
        if at + count > len(self.payload):
            raise Missing()
        chunk = self.payload[at : at + count]
        return int.from_bytes(chunk, "little") if as_int else chunk

    def segment_bytes(self, segment: int, word: int, count: int) -> bytes:
        if segment >= len(self.segments):
            raise Malformed()
        start, size = self.segments[segment]
        if word < 0 or (word * 8 + count) > size * 8:
            raise Malformed()
        return self.bytes_at(start + word * 8, count)

    def partial_bytes(self, segment: int, word: int, count: int) -> tuple[bytes, bool]:
        """Up to `count` bytes, as many as were captured, and whether that is all of them."""
        try:
            return self.segment_bytes(segment, word, count), True
        except Missing:
            start, _ = self.segments[segment]
            return self.payload[start + word * 8 :], False

    def root(self) -> StructRef | None:
        found = self.follow(0, 0)
        if found is not None and not isinstance(found, StructRef):
            raise Malformed()
        return found

    def follow(self, segment: int, index: int):
        """The object the pointer at word `index` of `segment` points at: a StructRef, a ListRef, "capability", or
        None for a null pointer."""
        value = self.word(segment, index)
        if value == 0:
            return None

        kind = value & 3
        if kind == 2:
            double = (value >> 2) & 1
            pad = (value >> 3) & 0x1FFFFFFF
            target = value >> 32
            if not double:
                return self.resolve(self.word(target, pad), target, pad + 1)

            landing = self.word(target, pad)
            tag = self.word(target, pad + 1)
            if (landing & 7) != 2:
                raise Malformed()
            return self.resolve(tag, landing >> 32, (landing >> 3) & 0x1FFFFFFF, offset=False)

        return self.resolve(value, segment, index + 1)

    @staticmethod
    def signed30(value: int) -> int:
        value &= 0x3FFFFFFF
        return value - (1 << 30) if value & (1 << 29) else value

    def resolve(self, pointer: int, segment: int, after: int, offset: bool = True):
        kind = pointer & 3
        start = after + (self.signed30(pointer >> 2) if offset else 0)
        if kind == 0:
            data_words = (pointer >> 32) & 0xFFFF
            pointers = pointer >> 48
            return StructRef(segment, start, data_words, start + data_words, pointers)
        if kind == 1:
            size = (pointer >> 32) & 7
            count = pointer >> 35
            if size == 7:
                tag = self.word(segment, start)
                return ListRef(segment, start + 1, 7, self.signed30(tag >> 2), (tag >> 32) & 0xFFFF, tag >> 48)
            return ListRef(segment, start, size, count)
        if kind == 3:
            return "capability"
        raise Malformed()


# Bits per element of a list by its element size code, with pointers as 64.
LIST_BITS = [0, 1, 8, 16, 32, 64, 64]

SCALARS = {
    "bool": 1,
    "int8": 8,
    "int16": 16,
    "int32": 32,
    "int64": 64,
    "uint8": 8,
    "uint16": 16,
    "uint32": 32,
    "uint64": 64,
    "float32": 32,
    "float64": 64,
    "enum": 16,
}


def quoted(text: bytes, more: bool = False, limit: int = TEXT_LIMIT) -> str:
    decoded = text.decode("utf-8", "replace")
    cut = more or len(decoded) > limit
    decoded = decoded[:limit]
    escaped = decoded.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t")
    escaped = "".join(c if c.isprintable() or c in "\\" else f"\\x{ord(c):02x}" for c in escaped)
    return f'"{escaped}"' + ("…" if cut else "")


class Decoder:
    """Renders a message's payload as Cap'n Proto's text format, against a schema description."""

    def __init__(self, schemas: Schemas):
        self.schemas = schemas

    def render(self, message: Message, struct_id: int, queue: list[tuple[int, int, int]]) -> str:
        """The root struct of `message`'s payload, as "(field = value, …)". Its handle fields take the handles in
        `queue` in the order the schema declares them, leaving the rest there."""
        if message.withheld:
            return "<secret>"
        if message.length == 0:
            return "()"

        try:
            wire = Wire(message.payload, message.length)
            root = wire.root()
        except Missing:
            return "(…)"
        except Malformed:
            return "<malformed>"

        if root is None:
            return "()"
        return self.struct(wire, root, struct_id, 0, queue)

    def struct(self, wire: Wire, where: StructRef, struct_id: int, depth: int, handles=None) -> str:
        described = self.schemas.structs.get(struct_id)
        if described is None:
            return "<unknown struct>"
        if depth > DEPTH_LIMIT:
            return "(…)"

        parts = []
        try:
            active = None
            if described["discriminantCount"]:
                active = self.bits(wire, where, described["discriminantOffset"] * 16, 16)

            for field_described in described["fields"]:
                discriminant = field_described["discriminant"]
                if discriminant is not None and discriminant != active:
                    continue

                parts.append(f"{field_described['name']} = {self.field(wire, where, field_described, depth, handles)}")
        except Missing:
            parts.append("…")
        except Malformed:
            parts.append("<malformed>")

        return "(" + ", ".join(parts) + ")"

    def field(self, wire: Wire, where: StructRef, described: dict, depth: int, handles) -> str:
        if "group" in described:
            return self.struct(wire, where, int(described["group"], 16), depth + 1)

        kind = described["type"]
        offset = described["offset"]
        default = described.get("default")

        if handles is not None and "handle" in described:
            return self.handle_field(wire, where, kind, offset, handles)

        name = kind["kind"]
        if name == "void":
            return "void"
        if name in SCALARS:
            width = SCALARS[name]
            return self.scalar(name, self.bits(wire, where, offset * width, width), default, kind)

        if offset >= where.pointers:
            return "null"
        return self.pointer(wire, where.segment, where.pointer + offset, kind, depth)

    def handle_field(self, wire: Wire, where: StructRef, kind: dict, offset: int, handles) -> str:
        if kind["kind"] == "uint32":
            return self.handle_marker(self.bits(wire, where, offset * 32, 32), handles)

        if offset >= where.pointers:
            return "[]"
        found = wire.follow(where.segment, where.pointer + offset)
        if found is None:
            return "[]"
        if not isinstance(found, ListRef) or found.size != 4:
            raise Malformed()

        items = []
        for index in range(found.count):
            marker = self.list_bits(wire, found, index, 32)
            items.append(self.handle_marker(marker, handles))
        return "[" + ", ".join(items) + "]"

    @staticmethod
    def handle_marker(marker: int, handles) -> str:
        if marker == 0:
            return "none"
        if marker != HANDLE_PRESENT:
            return f"<marker {marker:#x}>"
        if not handles:
            return "<handle>"
        identity, kind, _rights = handles.pop(0)
        type_name = OBJECT_TYPES[kind] if kind < len(OBJECT_TYPES) else f"object type {kind}"
        return f"{type_name} #{identity}" if identity else type_name

    @staticmethod
    def bits(wire: Wire, where: StructRef, offset: int, width: int) -> int:
        """`width` bits at bit `offset` of a struct's data section, or zero past its end, where a sender built with an
        older schema wrote nothing."""
        if offset + width > where.data_words * 64:
            return 0
        byte = offset // 8
        raw = wire.segment_bytes(where.segment, where.data + byte // 8, (byte % 8) + max(1, width // 8))
        value = int.from_bytes(raw[byte % 8 :], "little")
        if width == 1:
            return (value >> (offset % 8)) & 1
        return value & ((1 << width) - 1)

    def scalar(self, name: str, raw: int, default, kind: dict) -> str:
        if name == "bool":
            return "true" if raw ^ int(bool(default)) else "false"
        if name.startswith("float"):
            pack = "<f" if name == "float32" else "<d"
            bits = "<I" if name == "float32" else "<Q"
            default_bits = struct.unpack(bits, struct.pack(pack, float(default or 0)))[0]
            value = struct.unpack(pack, struct.pack(bits, raw ^ default_bits))[0]
            return repr(value)
        if name == "enum":
            value = raw ^ int(default or 0)
            enumerants = self.schemas.enums.get(int(kind["id"], 16), {}).get("enumerants", [])
            return enumerants[value] if value < len(enumerants) else str(value)

        width = SCALARS[name]
        value = raw ^ (int(default or 0) & ((1 << width) - 1))
        if name.startswith("int") and value & (1 << (width - 1)):
            value -= 1 << width
        return str(value)

    def pointer(self, wire: Wire, segment: int, index: int, kind: dict, depth: int) -> str:
        found = wire.follow(segment, index)
        name = kind["kind"]
        if found is None:
            return "null"
        if found == "capability":
            return "capability"
        if name == "anyPointer":
            return "<pointer>"

        if name == "struct":
            if not isinstance(found, StructRef):
                raise Malformed()
            return self.struct(wire, found, int(kind["id"], 16), depth + 1)

        if not isinstance(found, ListRef):
            raise Malformed()

        if name == "text":
            if found.size != 2:
                raise Malformed()
            # The count includes the terminating NUL.
            length = max(found.count - 1, 0)
            shown = min(length, TEXT_LIMIT * 4)
            raw, whole = wire.partial_bytes(found.segment, found.start, shown)
            return quoted(raw[:shown], more=(length > shown) or not whole)

        if name == "data":
            if found.size != 2:
                raise Malformed()
            shown = min(found.count, DATA_LIMIT)
            raw, _ = wire.partial_bytes(found.segment, found.start, shown)
            raw = raw[:shown]
            if found.count > len(raw):
                return f"<{raw.hex()}… {found.count} bytes>"
            return f"<{raw.hex()}>"

        if name == "list":
            return self.list(wire, found, kind["element"], depth)

        return "<pointer>"

    @staticmethod
    def list_bits(wire: Wire, found: ListRef, index: int, width: int) -> int:
        bit = index * LIST_BITS[found.size]
        byte = bit // 8
        raw = wire.segment_bytes(found.segment, found.start + byte // 8, (byte % 8) + max(1, width // 8))
        value = int.from_bytes(raw[byte % 8 :], "little")
        if width == 1:
            return (value >> (bit % 8)) & 1
        return value & ((1 << width) - 1)

    def list(self, wire: Wire, found: ListRef, element: dict, depth: int) -> str:
        name = element["kind"]
        items = []
        shown = min(found.count, LIST_LIMIT)
        try:
            for index in range(shown):
                items.append(self.element(wire, found, index, element, depth))
        except Missing:
            items.append("…")
            return "[" + ", ".join(items) + "]"

        if found.count > shown:
            items.append(f"… {found.count - shown} more")
        if name == "void":
            return f"[{found.count} void]"
        return "[" + ", ".join(items) + "]"

    def element(self, wire: Wire, found: ListRef, index: int, element: dict, depth: int) -> str:
        name = element["kind"]
        if name == "struct":
            if found.size == 7:
                stride = found.data_words + found.pointers
                start = found.start + index * stride
                where = StructRef(found.segment, start, found.data_words, start + found.data_words, found.pointers)
            elif found.size == 6:
                where = StructRef(found.segment, found.start + index, 0, found.start + index, 1)
            elif 2 <= found.size <= 5:
                # A list of data-only structs encoded without a tag, each element its first data word or less.
                raise Malformed()
            else:
                raise Malformed()
            return self.struct(wire, where, int(element["id"], 16), depth + 1)

        if name in SCALARS:
            width = SCALARS[name]
            if found.size == 7:
                where = StructRef(
                    found.segment, found.start + index * (found.data_words + found.pointers), found.data_words, 0, 0
                )
                return self.scalar(name, self.bits(wire, where, 0, width), None, element)
            return self.scalar(name, self.list_bits(wire, found, index, width), None, element)

        if name == "void":
            return "void"

        if found.size != 6:
            raise Malformed()
        return self.pointer(wire, found.segment, found.start + index, element, depth)


@dataclass
class Exchange:
    """One call or one-way message, as whichever ends recorded it: the caller writing it and reading the reply, and
    the callee reading it and writing the reply."""

    interface: int
    ordinal: int
    flow: int
    one_way: bool
    call_written: Message | None = None
    call_read: Message | None = None
    reply_written: Message | None = None
    reply_read: Message | None = None
    parent: Exchange | None = None
    children: list[Exchange] = field(default_factory=list)

    @property
    def call(self) -> Message | None:
        """The call as either end recorded it, or None when only its reply was recorded: a call made before its
        caller was traced, say."""
        return self.call_written or self.call_read

    @property
    def reply(self) -> Message | None:
        return self.reply_read or self.reply_written

    @property
    def caller(self) -> int | None:
        if self.call_written:
            return self.call_written.process
        if self.reply_read:
            return self.reply_read.process
        return None

    @property
    def callee(self) -> int | None:
        if self.call_read:
            return self.call_read.process
        if self.reply_written:
            return self.reply_written.process
        return None

    @property
    def started(self) -> int:
        recorded = [m for m in (self.call_written, self.call_read, self.reply_written, self.reply_read) if m]
        return min(message.timestamp for message in recorded)


def pair(messages: list[Message]) -> list[Exchange]:
    """Pairs each call with its reply and with the other end's records of both, and each one-way message's two ends.

    A call written on one end of a channel is read at its peer, and answered back across the same two ends with the
    same transaction, so the two ends' object IDs and the transaction identify an exchange. Transactions wrap, so an
    exchange is only joined while its reply is still to come. One-way messages carry none, and are joined in the order
    each end saw them, by method."""
    exchanges: list[Exchange] = []
    open_calls: dict[tuple[int, int, int], list[Exchange]] = defaultdict(list)
    one_way: dict[tuple[int, int], list[Exchange]] = defaultdict(list)

    def new(message: Message) -> Exchange:
        exchange = Exchange(message.interface, message.ordinal, message.flow_id, message.kind == KIND_ONE_WAY)
        exchanges.append(exchange)
        return exchange

    for message in sorted(messages, key=lambda found: found.timestamp):
        # The caller's end of the channel, then the callee's.
        if message.kind == KIND_ONE_WAY:
            ends = (message.channel, message.peer) if not message.read else (message.peer, message.channel)
            waiting = one_way[ends]
            if message.read:
                match = next(
                    (
                        exchange
                        for exchange in waiting
                        if exchange.call_read is None
                        and (exchange.interface, exchange.ordinal) == (message.interface, message.ordinal)
                    ),
                    None,
                )
                if match is not None:
                    waiting.remove(match)
                else:
                    match = new(message)
                match.call_read = message
            else:
                exchange = new(message)
                exchange.call_written = message
                waiting.append(exchange)
            continue

        if message.kind == KIND_CALL:
            ends = (message.channel, message.peer) if not message.read else (message.peer, message.channel)
        else:
            ends = (message.peer, message.channel) if not message.read else (message.channel, message.peer)
        key = (ends[0], ends[1], message.txid)
        waiting = open_calls[key]

        slot = {
            (KIND_CALL, False): "call_written",
            (KIND_CALL, True): "call_read",
            (KIND_REPLY, False): "reply_written",
            (KIND_REPLY, True): "reply_read",
        }.get((message.kind, message.read))
        if slot is None:
            continue

        match = next((exchange for exchange in waiting if getattr(exchange, slot) is None), None)
        if match is None:
            match = new(message)
            waiting.append(match)
        setattr(match, slot, message)

        # Complete as far as its ends recorded it, so a later call reusing the transaction starts afresh: the caller
        # has read the reply, and the callee has written it if it recorded the call, or the callee has written it and
        # the caller records nothing. A record's time is when it was written or read, so a reply is recorded written
        # before it is read, but a lost record must not keep the exchange open for later calls to join.
        caller_done = match.reply_read is not None and (match.call_read is None or match.reply_written is not None)
        callee_done = match.reply_written is not None and match.call_written is None
        if caller_done or callee_done:
            waiting.remove(match)

    nest(exchanges)
    return exchanges


def nest(exchanges: list[Exchange]) -> None:
    """Puts each call a service made under the call it was answering: the latest call of the same flow it read before
    writing this one and had not yet answered."""
    serving: dict[tuple[int, int], list[Exchange]] = defaultdict(list)
    for exchange in exchanges:
        if exchange.call_read is not None:
            serving[(exchange.call_read.process, exchange.flow)].append(exchange)

    for exchange in exchanges:
        if exchange.call_written is None:
            continue
        written = exchange.call_written
        candidates = [
            outer
            for outer in serving.get((written.process, exchange.flow), ())
            if outer is not exchange
            and outer.call_read.timestamp <= written.timestamp
            and (outer.reply_written is None or written.timestamp <= outer.reply_written.timestamp)
        ]
        if candidates:
            parent = max(candidates, key=lambda outer: outer.call_read.timestamp)
            exchange.parent = parent
            parent.children.append(exchange)


def milliseconds(microseconds: int) -> str:
    return f"{microseconds / 1000:.3f} ms"


class Report:
    def __init__(
        self,
        schemas: Schemas,
        names: dict[int, str],
        flushes: dict[tuple[int, int], list[tuple[int, int]]] | None = None,
    ):
        self.schemas = schemas
        self.decoder = Decoder(schemas)
        self.names = names

        # Each thread's traceFlush spans, which a round trip's time leaves out: writing records is tracing's cost, not
        # the call's.
        self.flushes = flushes or {}

    def elapsed(self, first: Message, last: Message) -> int:
        """The microseconds from one record to a later one, less what the first's thread spent flushing records."""
        total = last.timestamp - first.timestamp
        for start, end in self.flushes.get((first.process, first.thread), ()):
            total -= max(0, min(end, last.timestamp) - max(start, first.timestamp))
        return max(total, 0)

    def name(self, process: int | None) -> str:
        if process is None:
            return "?"
        return self.names.get(process, f"process {process}")

    def describe(self, exchange: Exchange) -> str:
        """The exchange as "Interface.method(parameters) = (results)", with its duration."""
        method_name, method = self.schemas.method(exchange.interface, exchange.ordinal)
        call = exchange.call
        params = self.payload(call, method, "params") if call else "(?)"
        text = method_name + (params if params.startswith("(") else f"({params})")

        if call and call.write_status and not call.read:
            return f"{text} = <not written: {status_name(call.write_status)}>"
        if exchange.one_way:
            return text

        reply = exchange.reply
        if reply is None:
            return text + " = <no reply>"

        result = status_name(reply.status) if reply.error else self.payload(reply, method, "results")
        text += f" = {result}"

        times = []
        if exchange.call_written and exchange.reply_read:
            times.append(milliseconds(self.elapsed(exchange.call_written, exchange.reply_read)))
        if exchange.call_read and exchange.reply_written:
            times.append("served " + milliseconds(self.elapsed(exchange.call_read, exchange.reply_written)))
        if times:
            text += "  " + (times[0] if len(times) == 1 else f"{times[0]} ({times[1]})")
        return text

    def payload(self, message: Message, method: dict | None, which: str) -> str:
        """A message's parameters or results, how much of it the record held when not all, and any handles no field
        took: those of a sender the schema does not describe, and those past the eight a record describes."""
        queue = list(message.handles)
        if method is not None:
            text = self.decoder.render(message, int(method[which], 16), queue)
        elif message.length:
            text = f"(<{message.length} bytes>)"
        else:
            text = "()"

        if not message.withheld and len(message.payload) < message.length:
            text += f" [{len(message.payload)} of {message.length} bytes]"

        names = [Decoder.handle_marker(HANDLE_PRESENT, [handle]) for handle in queue]
        undescribed = message.handle_count - len(message.handles)
        if undescribed > 0:
            names.append(f"{undescribed} more")
        if names:
            text += " +handles[" + ", ".join(names) + "]"
        return text

    def lines(self, exchange: Exchange, subject: int, origin: int, depth: int) -> list[str]:
        at = f"+{(exchange.started - origin) / 1000:9.3f}"
        if depth == 0:
            if exchange.caller == subject:
                prefix = ""
            else:
                prefix = f"<- {self.name(exchange.caller)}: " if exchange.caller is not None else "<- "
        else:
            prefix = f"{self.name(exchange.caller)}: "
        out = [f"{at}  {'  ' * depth}{prefix}{self.describe(exchange)}"]
        for child in sorted(exchange.children, key=lambda found: found.started):
            out.extend(self.lines(child, subject, origin, depth + 1))
        return out

    def subject_lines(self, exchanges: list[Exchange], subject: int) -> list[str]:
        """The subject's exchanges in the order it took part in them, each followed by what it set off."""

        def involves(exchange: Exchange) -> bool:
            return subject in (exchange.caller, exchange.callee)

        def top(exchange: Exchange) -> bool:
            # Under a call the subject answered, an exchange is shown with that call instead.
            outer = exchange.parent
            while outer is not None:
                if involves(outer):
                    return False
                outer = outer.parent
            return involves(exchange)

        mine = sorted((exchange for exchange in exchanges if top(exchange)), key=lambda found: found.started)
        if not mine:
            return []
        origin = mine[0].started
        out = []
        for exchange in mine:
            out.extend(self.lines(exchange, subject, origin, 0))
        return out


def report(
    messages: list[Message],
    schemas: Schemas,
    names: dict[int, str],
    only: list[str] | None = None,
    flushes: dict[tuple[int, int], list[tuple[int, int]]] | None = None,
) -> str:
    """Every traced program's messages, as lines of calls and what services did to answer each. `flushes` are each
    thread's traceFlush spans, left out of the times shown."""
    exchanges = pair(messages)
    subjects = sorted({message.process for message in messages if message.traced})
    writer = Report(schemas, names, flushes)

    out = []
    for subject in subjects:
        name = writer.name(subject)
        if only and name not in only:
            continue
        lines = writer.subject_lines(exchanges, subject)
        out.append(f"{name} (process {subject}): {len(lines)} messages")
        out.extend(lines)
        out.append("")

    if not subjects:
        out.append(
            "No program was traced for its messages: run one with DESKTOP_TRACE_MESSAGES=1 in its environment "
            "(library/trace.md#messages)."
        )
    else:
        followed = sum(1 for message in messages if not message.traced)
        out.append(f"{len(messages)} messages recorded, {followed} of them by services following a traced flow.")
    return "\n".join(out) + "\n"
