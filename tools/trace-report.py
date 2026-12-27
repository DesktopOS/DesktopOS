#!/usr/bin/env python3
"""Decode base64 trace records from captured console output.
Produce ranked reports, span breakdowns, run comparisons, folded stacks, Perfetto JSON, a traced program's decoded
messages, or what woke threads. Record layout: common-include/desktop/trace_record.h. Usage: library/trace.md."""

from __future__ import annotations

import argparse
import base64
import bisect
import dataclasses
import json
import os
import struct
import subprocess
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path

import faults
import rpc_messages
from layout import ARCHITECTURES, MODES, OUT, build_directory

LINE_PREFIX = "TRACE "

# common-include/desktop/trace_record.h: the fixed part, then nameLength bytes of name, then dataLength bytes of
# values, then padding to the next multiple of eight.
RECORD = struct.Struct("<QQQBBBBHH")
RECORD_SIZE = 32

KIND_BEGIN = 0
KIND_END = 1
KIND_INSTANT = 2
KIND_ASYNC_BEGIN = 3
KIND_ASYNC_END = 4
KIND_COUNTER = 5
KIND_FLOW_OUT = 6
KIND_FLOW_IN = 7
KIND_SWITCH = 8
KIND_DROP = 9
KIND_PROCESS = 10
KIND_SAMPLE = 11
KIND_IMAGE = 12
KIND_MESSAGE = 13
KIND_THREAD = 14
# The last kind trace_record.h defines; a record of a later one arrived damaged.
LAST_KIND = KIND_THREAD

CATEGORIES = [
    "app",
    "loader",
    "rpc",
    "sched",
    "pager",
    "compress",
    "block",
    "fs",
    "ui",
    "power",
    "sample",
    "messages",
    "device",
    "audio",
]

# kMaxTraceValues: the most values a record carries.
MAX_VALUES = 64

# Where the kernel's half of the address space starts on both ports. A sample's frames above it are the kernel's.
KERNEL_HALF = 1 << 63

# The kernel's sampling period (kSamplePeriod in kernel/kernel/sampling.cpp), for saying what a sample stands for.
SAMPLE_MICROSECONDS = 1000

UNKNOWN_PROCESSOR = 0xFF

# What a switch record names when a processor switched to its idle thread rather than a process:
# desktop::kIdleProcessor, in common-include/base/system/system.h.
IDLE_PROCESSOR = 0xFFFFFFFFFFFFFFFF

# common-include/base/system/handle.h's ObjectType, by value: what a wake from an interrupt or deferred call signalled.
OBJECT_TYPES = [
    "nothing",
    "an address space",
    "a channel",
    "a pageset",
    "a port",
    "a process",
    "a thread",
    "a timer",
    "a reservation",
    "the system",
    "an interrupt",
    "a pager",
    "memory pressure",
    "an event",
    "an exception",
    "a suspension",
    "a device",
    "an attention object",
]


@dataclass
class Record:
    timestamp: int
    thread: int
    argument: int
    kind: int
    category: int
    processor: int
    name: str
    process: int
    values: tuple[int, ...] = ()

    # A kMessage's data, which is bytes rather than values.
    data: bytes = b""


@dataclass
class Sample:
    """What a busy processor was running: the interrupted program counter, then return addresses, innermost first."""

    timestamp: int
    process: int
    thread: int
    processor: int
    stack: tuple[int, ...]


@dataclass
class Image:
    """An object placed in a process, which names the addresses inside [start, limit) as label+(address - base)."""

    timestamp: int
    process: int
    label: str
    start: int
    limit: int
    base: int


@dataclass
class Span:
    name: str
    category: int
    process: int
    thread: int
    start: int
    end: int | None = None
    depth: int = 0
    asynchronous: bool = False
    children: list[Span] = field(default_factory=list)

    @property
    def duration(self) -> int:
        return 0 if self.end is None else self.end - self.start

    @property
    def self_time(self) -> int:
        # Clamped, since an asynchronous child can outlive the span it started in: a call issued at the end of a phase
        # is still outstanding when the phase closes. Negative self time would be meaningless.
        return max(0, self.duration - sum(child.duration for child in self.children))


@dataclass
class Call:
    """One round trip of a flow, as each end recorded it (library/trace.md#flows): the caller's span and the record of
    the call leaving, and where the callee recorded it arriving and its answer leaving. Ends whose records are missing
    are None, as when the callee traced nothing."""

    name: str
    flow: int
    transaction: int
    sent: Record
    caller: Span | None = None
    arrived: Record | None = None
    answered: Record | None = None


@dataclass
class Hop:
    """Something other than a round trip sent on a flow's behalf, such as a one-way message: where it left and where it
    arrived, either of which is None when its record is missing."""

    name: str
    flow: int
    detail: int
    left: Record | None = None
    arrived: Record | None = None


@dataclass
class Trace:
    records: list[Record] = field(default_factory=list)
    spans: list[Span] = field(default_factory=list)
    roots: list[Span] = field(default_factory=list)
    names: dict[int, str] = field(default_factory=dict)
    thread_names: dict[int, str] = field(default_factory=dict)
    dropped: int = 0
    unterminated: int = 0
    unmatched_ends: int = 0
    lost_blocks: int = 0
    damaged_blocks: int = 0
    unfinished_async: int = 0
    samples: list[Sample] = field(default_factory=list)
    images: list[Image] = field(default_factory=list)
    calls: list[Call] = field(default_factory=list)
    hops: list[Hop] = field(default_factory=list)
    messages: list[rpc_messages.Message] = field(default_factory=list)

    def process_name(self, process: int) -> str:
        if process == IDLE_PROCESSOR:
            return "(idle)"

        return self.names.get(process, f"process {process}")

    def thread_label(self, thread: int) -> str:
        """A thread as reports write it: its number, and its name where a drain recorded one."""
        name = self.thread_names.get(thread)
        return f"thread {thread} ({name})" if name else f"thread {thread}"


def category_name(index: int) -> str:
    return CATEGORIES[index] if 0 <= index < len(CATEGORIES) else f"category {index}"


def decode_blocks(text: str) -> tuple[list[tuple[int, int, bytes]], int]:
    """Extracts the trace lines from a console, in order, and counts those that were lost.

    Each line is self-contained: the guest splits blocks at record boundaries, so a lost or damaged line costs only its
    own records.
    """
    blocks: dict[tuple[int, int], dict[int, bytes]] = defaultdict(dict)

    for line in text.splitlines():
        # The console interleaves everything, so a trace line can begin anywhere in a line.
        at = line.find(LINE_PREFIX)
        if at < 0:
            continue

        fields = line[at + len(LINE_PREFIX) :].split(" ")
        if len(fields) != 4:
            continue

        try:
            process, thread, sequence = (int(value) for value in fields[:3])
            payload = base64.b64decode(fields[3], validate=True)
        except ValueError:
            continue

        blocks[(process, thread)][sequence] = payload

    found: list[tuple[int, int, bytes]] = []
    lost = 0
    for (process, thread), numbered in blocks.items():
        ordered = sorted(numbered)
        lost += (ordered[-1] + 1 - len(ordered)) if ordered else 0
        found.extend((process, thread, numbered[sequence]) for sequence in ordered)

    return found, lost


def decode_values(data: bytes) -> tuple[int, ...] | None:
    """The values of a record (see dataLength in trace_record.h): zigzag differences in LEB128. None if malformed."""
    values = []
    previous = 0
    number = 0
    shift = 0

    for byte in data:
        number |= (byte & 0x7F) << shift
        shift += 7
        if byte & 0x80:
            if shift >= 70:
                return None
            continue

        difference = (number >> 1) ^ -(number & 1)
        previous = (previous + difference) & 0xFFFFFFFFFFFFFFFF
        values.append(previous)
        number = 0
        shift = 0

    if shift or (len(values) > MAX_VALUES):
        return None

    return tuple(values)


def decode_records(blocks: list[tuple[int, int, bytes]]) -> tuple[list[Record], int]:
    records: list[Record] = []
    rejected = 0

    for process, _thread, payload in blocks:
        block: list[Record] = []
        at = 0
        intact = True

        while at < len(payload):
            if (at + RECORD_SIZE) > len(payload):
                intact = False
                break

            timestamp, thread, argument, kind, category, processor, length, data_length, _ = RECORD.unpack_from(
                payload, at
            )
            span = (RECORD_SIZE + length + data_length + 7) & ~7

            # A block contains only whole records, so one that does not decode cleanly to its end arrived damaged. Its
            # records are dropped together rather than partially kept: a truncated line can still decode as base64, and
            # a plausible record read from the damaged remainder is worse than a missing one.
            if ((at + span) > len(payload)) or (kind > LAST_KIND) or (category >= len(CATEGORIES)):
                intact = False
                break

            name = payload[at + RECORD_SIZE : at + RECORD_SIZE + length].decode("utf-8", "replace")
            data = payload[at + RECORD_SIZE + length : at + RECORD_SIZE + length + data_length]
            if kind == KIND_MESSAGE:
                block.append(Record(timestamp, thread, argument, kind, category, processor, name, process, (), data))
                at += span
                continue

            values = decode_values(data)
            if values is None:
                intact = False
                break

            block.append(Record(timestamp, thread, argument, kind, category, processor, name, process, values))
            at += span

        if intact:
            records.extend(block)
        else:
            rejected += 1

    # All processes use the same clock, which makes ordering across them meaningful. Python's sort is stable, so records
    # within a block that share a microsecond keep their written order.
    records.sort(key=lambda record: record.timestamp)
    return records, rejected


def build(records: list[Record], lost_blocks: int, damaged: int) -> Trace:
    trace = Trace(records=records, lost_blocks=lost_blocks, damaged_blocks=damaged)
    stacks: dict[tuple[int, int], list[Span]] = defaultdict(list)

    # Open asynchronous spans, keyed by the identity their two records share, and every one by its identity.
    outstanding: dict[tuple[int, int], Span] = {}
    identified: dict[tuple[int, int], Span] = {}
    flows: list[Record] = []

    for record in records:
        key = (record.process, record.thread)
        stack = stacks[key]

        if record.kind == KIND_PROCESS:
            trace.names[record.argument] = record.name
        elif record.kind == KIND_THREAD:
            trace.thread_names[record.thread] = record.name
        elif record.kind == KIND_SAMPLE:
            if record.values:
                trace.samples.append(
                    Sample(record.timestamp, record.argument, record.thread, record.processor, record.values)
                )
        elif record.kind == KIND_IMAGE:
            if len(record.values) == 3:
                start, limit, base = record.values
                trace.images.append(Image(record.timestamp, record.argument, record.name, start, limit, base))
        elif record.kind == KIND_MESSAGE:
            message = rpc_messages.parse(record.timestamp, record.process, record.thread, record.data)
            if message is not None:
                trace.messages.append(message)
        elif record.kind == KIND_DROP:
            trace.dropped += record.argument
        elif record.kind == KIND_BEGIN:
            span = Span(
                record.name,
                record.category,
                record.process,
                record.thread,
                record.timestamp,
                depth=len(stack),
            )
            if stack:
                stack[-1].children.append(span)
            else:
                trace.roots.append(span)

            trace.spans.append(span)
            stack.append(span)
        elif record.kind == KIND_ASYNC_BEGIN:
            span = Span(
                record.name,
                record.category,
                record.process,
                record.thread,
                record.timestamp,
                depth=len(stack),
                asynchronous=True,
            )

            # Parented by whatever span was open on this thread when it started, so a round trip issued inside a phase
            # counts toward that phase. Matched by identity rather than position, since two can be outstanding at once.
            # One recorded after it ended carries when it was recorded, and was not issued inside anything.
            if stack and not record.values:
                stack[-1].children.append(span)
            else:
                trace.roots.append(span)

            trace.spans.append(span)
            outstanding[(record.process, record.argument)] = span
            identified[(record.process, record.argument)] = span
        elif record.kind in (KIND_FLOW_OUT, KIND_FLOW_IN):
            flows.append(record)
        elif record.kind == KIND_ASYNC_END:
            span = outstanding.pop((record.process, record.argument), None)
            if span is None:
                trace.unmatched_ends += 1
            else:
                span.end = record.timestamp
        elif record.kind == KIND_END:
            if not stack:
                trace.unmatched_ends += 1
                continue

            # Names on both ends make a mismatch visible. Unwinding to the matching name recovers from a span whose end
            # was lost, rather than misattributing everything after it.
            found = None
            for index in range(len(stack) - 1, -1, -1):
                if stack[index].name == record.name:
                    found = index
                    break

            if found is None:
                trace.unmatched_ends += 1
                continue

            for span in stack[found:]:
                span.end = record.timestamp

            trace.unterminated += len(stack) - found - 1
            del stack[found:]

    trace.unterminated += sum(len(stack) for stack in stacks.values())
    trace.unfinished_async = len(outstanding)
    link_flows(trace, flows, identified)
    return trace


def link_flows(trace: Trace, flows: list[Record], spans: dict[tuple[int, int], Span]) -> None:
    """Pairs a flow's records into round trips and hops (library/trace.md#flows).

    A call leaving carries its transaction and the caller's span as its two values. It arrives as the next arrival of
    its flow and transaction, preferably under the same name, since a hand-written caller names its call "rpc call"
    where the service names the method. Its answer is the next record leaving the process it arrived in with that flow
    and transaction. A transaction is unique only among one caller's outstanding calls, so the name tells apart calls
    of one flow from different callers, and two calls of the same method with the same transaction in one flow at once
    could be crossed. Anything else leaving is a hop to the next arrival of its name and detail that no call took."""

    def detail(record: Record) -> int:
        return record.values[0] if record.values else 0

    calls: dict[tuple[int, int], list[Call]] = defaultdict(list)
    hops: dict[tuple[int, str, int], list[Hop]] = defaultdict(list)
    arrivals: dict[tuple[int, str, int], list[Record]] = defaultdict(list)

    for record in flows:
        key = (record.argument, detail(record))
        if record.kind == KIND_FLOW_OUT and len(record.values) >= 2:
            call = Call(record.name, record.argument, key[1], record, spans.get((record.process, record.values[1])))
            calls[key].append(call)
            trace.calls.append(call)
        elif record.kind == KIND_FLOW_IN:
            waiting = [call for call in calls.get(key, ()) if call.arrived is None]
            call = next((call for call in waiting if call.name == record.name), waiting[0] if waiting else None)
            if call is not None:
                call.arrived = record
                call.name = record.name
            else:
                arrivals[(record.argument, record.name, key[1])].append(record)
        else:
            answering = next(
                (
                    call
                    for call in calls.get(key, ())
                    if call.arrived is not None and call.answered is None and call.arrived.process == record.process
                ),
                None,
            )
            if answering is not None:
                answering.answered = record
                continue

            hop = Hop(record.name, record.argument, key[1], left=record)
            hops[(record.argument, record.name, key[1])].append(hop)
            trace.hops.append(hop)

    # Hops are paired last, so an arrival goes to a call when one could take it.
    for key, records in arrivals.items():
        leaving = [hop for hop in hops.get(key, ())]
        for record in records:
            hop = next((hop for hop in leaving if hop.arrived is None and hop.left.timestamp <= record.timestamp), None)
            if hop is None:
                hop = Hop(record.name, record.argument, key[2])
                trace.hops.append(hop)
            hop.arrived = record


@dataclass(frozen=True)
class Frame:
    """One function on a sampled stack: its name, and the object it is in, "kernel" for the kernel."""

    function: str
    module: str

    @property
    def kernel(self) -> bool:
        return self.module == "kernel"


class Symbols:
    """Names a sample's addresses, from the trace's image records and the build's unstripped objects.

    A program's address is looked up in the images its process placed, then in any process's, since the Loader puts
    each file at one base in every process (library/address-randomization.md). The object's debug file is found by its
    label, as tools/faults.py finds them, and read with llvm-symbolizer at the address less the base. Inlined
    functions become frames of their own. Every address after a stack's first is a return address, so it is looked up
    one byte back, inside the call it returns from.

    `sources` are where to look, in order: build directories, searched as tools/faults.py searches one, and
    LABEL=FILE, naming the unstripped file for objects labelled LABEL, such as a port's program built in another
    checkout. A bare directory or None stands for a list of one or of none.

    Anything that cannot be named keeps its object and offset, or its address."""

    def __init__(self, trace: Trace, sources: list[str] | str | None, kernel: str | None, testing: bool = False):
        self.trace = trace
        self.tool = faults.symbolizer()
        if isinstance(sources, str):
            sources = [sources]
        self.named: dict[str, str] = {}
        self.directories: list[faults.DebugFiles] = []
        for source in sources or ():
            label, equals, file = source.partition("=")
            if equals:
                self.named[os.path.basename(label)] = file
            else:
                self.directories.append(faults.DebugFiles(source, testing))
        self.kernel = kernel if kernel and os.path.exists(kernel) else None

        self.by_process: dict[int, list[Image]] = defaultdict(list)
        for image in trace.images:
            self.by_process[image.process].append(image)
        self.everywhere = list(trace.images)

        self.candidates: dict[tuple[int, int], list[Image]] = {}
        self.debug: dict[str, str | None] = {}
        self.names: dict[tuple[str, int], tuple[str, ...]] = {}
        self.stacks: dict[tuple, tuple[Frame, ...]] = {}

    def images_at(self, process: int, address: int) -> list[Image]:
        key = (process, address)
        found = self.candidates.get(key)
        if found is None:
            found = [image for image in self.by_process.get(process, ()) if image.start <= address < image.limit]
            if not found:
                found = [image for image in self.everywhere if image.start <= address < image.limit]
            self.candidates[key] = found
        return found

    def find(self, label: str) -> str | None:
        if label not in self.debug:
            found = self.named.get(os.path.basename(label))
            for directory in self.directories:
                if found:
                    break
                found = directory.find(label)
            self.debug[label] = found
        return self.debug[label]

    def place(self, process: int, address: int, timestamp: int) -> tuple[str, int, str | None]:
        """The object an address is in, its offset there, and the debug file to read: ("", address, None) if none."""
        if address >= KERNEL_HALF:
            return "kernel", address, self.kernel

        found = self.images_at(process, address)
        if found:
            # A range can hold different objects over a trace, if the Loader let a file go and placed another there. The
            # one recorded last before the sample, or failing that the first recorded after it (images are recorded
            # again at every flush).
            image = found[0]
            if len(found) > 1:
                before = [each for each in found if each.timestamp <= timestamp]
                if before:
                    image = max(before, key=lambda each: each.timestamp)
                else:
                    image = min(found, key=lambda each: each.timestamp)
            return image.label, address - image.base, self.find(image.label)

        # The Loader, which the kernel placed at its link address unlabelled; tools/faults.py makes the same guess.
        name = self.trace.names.get(process)
        debug = self.find(name) if name else None
        if debug:
            return os.path.basename(name), address, debug

        return "", address, None

    def resolve(self, wanted: dict[str, set[int]]) -> None:
        """Reads each debug file once for every address wanted from it."""
        for debug, addresses in wanted.items():
            ordered = sorted(address for address in addresses if (debug, address) not in self.names)
            if not ordered:
                continue

            if not self.tool:
                for address in ordered:
                    self.names[(debug, address)] = ()
                continue

            result = subprocess.run(
                [self.tool, "--obj=" + debug, "--output-style=JSON", "--inlining=true"],
                input="".join(f"0x{address:x}\n" for address in ordered),
                capture_output=True,
                text=True,
                check=False,
            )
            answers = [line for line in result.stdout.splitlines() if line.startswith("{")]
            for index, address in enumerate(ordered):
                names: tuple[str, ...] = ()
                if index < len(answers):
                    try:
                        symbols = json.loads(answers[index]).get("Symbol", [])
                        names = tuple(entry["FunctionName"] for entry in symbols if entry.get("FunctionName"))
                    except (ValueError, KeyError, TypeError):
                        names = ()
                self.names[(debug, address)] = names

    def prepare(self, samples: list[Sample]) -> None:
        wanted: dict[str, set[int]] = defaultdict(set)
        for sample in samples:
            for index, address in enumerate(sample.stack):
                _, offset, debug = self.place(sample.process, address, sample.timestamp)
                if debug:
                    wanted[debug].add(offset - (1 if index else 0))
        self.resolve(wanted)

    def frames(self, sample: Sample) -> tuple[Frame, ...]:
        """The sample's functions, innermost first."""
        places = tuple(self.place(sample.process, address, sample.timestamp) for address in sample.stack)
        known = self.stacks.get(places)
        if known is not None:
            return known

        frames: list[Frame] = []
        for index, (module, offset, debug) in enumerate(places):
            names = self.names.get((debug, offset - (1 if index else 0)), ()) if debug else ()
            if names:
                frames.extend(Frame(name, module) for name in names)
            elif module and (module != "kernel"):
                frames.append(Frame(f"{os.path.basename(module)}+0x{offset:x}", module))
            else:
                frames.append(Frame(f"0x{offset:x}", module))

        known = tuple(frames)
        self.stacks[places] = known
        return known


def debug_locations(log: str | None, symbols: list[str] | None, kernel: str | None) -> tuple[list[str], str | None]:
    """Where the .dbg files are and which is the kernel's: as given, or for a log tools/run.py kept in
    out/<arch>/<mode>, that architecture's build, after any given, and that mode's kernel."""
    symbols = list(symbols or ())
    if log:
        parts = os.path.relpath(os.path.realpath(os.path.dirname(os.path.abspath(log))), os.path.realpath(OUT))
        parts = parts.split(os.sep)
        if len(parts) == 2 and parts[0] in ARCHITECTURES and parts[1] in MODES:
            directory = build_directory(parts[0])
            if not any("=" not in source for source in symbols):
                symbols.append(directory)
            kernel = kernel or os.path.join(directory, "kernel", f"{parts[1]}-Kernel.dbg")

    return symbols, kernel


def schemas_location(log: str | None, schemas: str | None) -> str | None:
    """The build's schema description: as given, or for a log in out/<arch>/<mode>, that architecture's build's."""
    if schemas or not log:
        return schemas

    parts = os.path.relpath(os.path.realpath(os.path.dirname(os.path.abspath(log))), os.path.realpath(OUT))
    parts = parts.split(os.sep)
    if len(parts) == 2 and parts[0] in ARCHITECTURES and parts[1] in MODES:
        return os.path.join(build_directory(parts[0]), "rpc-schemas.json")
    return None


def messages_report(trace: Trace, location: str | None, only: list[str] | None) -> str:
    """The traced programs' messages, decoded (library/trace.md#messages)."""
    if location is None or not os.path.exists(location):
        sys.stderr.write(
            "trace-report: no schema description to decode messages with; name the build's rpc-schemas.json with "
            "--schemas, or build it with ninja rpc-schemas.json\n"
        )
        schemas = rpc_messages.Schemas({})
    else:
        schemas = rpc_messages.Schemas.load(location)

    flushes: dict[tuple[int, int], list[tuple[int, int]]] = defaultdict(list)
    for span in trace.spans:
        if span.name == "traceFlush" and span.end is not None:
            flushes[(span.process, span.thread)].append((span.start, span.end))

    text = rpc_messages.report(trace.messages, schemas, trace.names, only, flushes)
    if trace.dropped or trace.lost_blocks or trace.damaged_blocks:
        text += (
            f"Incomplete: {trace.dropped} records dropped, {trace.lost_blocks} lines lost and "
            f"{trace.damaged_blocks} damaged, so some messages may be missing.\n"
        )
    return text


def within(trace: Trace, name: str) -> list[Sample]:
    """The samples taken while their thread was inside a span called `name`."""
    # A kernel span names the thread it ran on but not its process, so it is found by thread alone.
    intervals: dict[tuple[int | None, int], list[tuple[int, int]]] = defaultdict(list)
    for span in trace.spans:
        if (span.name == name) and (span.end is not None) and not span.asynchronous:
            intervals[(span.process or None, span.thread)].append((span.start, span.end))

    starts = {key: [start for start, _ in sorted(spans)] for key, spans in intervals.items()}
    ordered = {key: sorted(spans) for key, spans in intervals.items()}

    def inside(key: tuple[int | None, int], timestamp: int) -> bool:
        if key not in ordered:
            return False

        # Spans of one thread with one name can nest, so look back past the last that started before the sample.
        index = bisect.bisect_right(starts[key], timestamp)
        return any(start <= timestamp < end for start, end in ordered[key][:index])

    return [
        sample
        for sample in trace.samples
        if inside((sample.process, sample.thread), sample.timestamp) or inside((None, sample.thread), sample.timestamp)
    ]


def folded(trace: Trace, symbols: Symbols, samples: list[Sample]) -> str:
    """Folded stacks, one line per distinct stack, root first and ending with its count, as flamegraph.pl, inferno
    and speedscope read them. Each stack starts with its process, then its thread's name where a drain recorded one;
    kernel functions end in _[k], which flame graph tools colour apart."""
    symbols.prepare(samples)

    counts: Counter[str] = Counter()
    for sample in samples:
        names = [trace.process_name(sample.process)]
        if sample.thread in trace.thread_names:
            names.append(trace.thread_names[sample.thread])
        for frame in reversed(symbols.frames(sample)):
            names.append(frame.function + ("_[k]" if frame.kernel else ""))

        # A semicolon separates frames, so one inside a name would split it.
        counts[";".join(name.replace(";", ":") for name in names)] += 1

    return "".join(f"{stack} {count}\n" for stack, count in sorted(counts.items()))


def summarise_samples(trace: Trace, symbols: Symbols) -> tuple[list[tuple], list[tuple], list[tuple]]:
    """Samples by process, by thread, and by function: those with it innermost (self) and those with it anywhere
    (total)."""
    symbols.prepare(trace.samples)

    processes: Counter[int] = Counter(sample.process for sample in trace.samples)
    by_process = [(trace.process_name(process), process, count) for process, count in processes.items()]
    by_process.sort(key=lambda row: (-row[2], row[0]))

    threads: Counter[tuple[int, int]] = Counter((sample.process, sample.thread) for sample in trace.samples)
    by_thread = [
        (trace.process_name(process), thread, trace.thread_names.get(thread, ""), count)
        for (process, thread), count in threads.items()
    ]
    by_thread.sort(key=lambda row: (-row[3], row[0], row[1]))

    own: Counter[Frame] = Counter()
    total: Counter[Frame] = Counter()
    for sample in trace.samples:
        frames = symbols.frames(sample)
        if frames:
            own[frames[0]] += 1

        # A recursive function counts once per sample, or its total could exceed the samples taken.
        for frame in set(frames):
            total[frame] += 1

    by_function = [(frame.function, frame.module, own[frame], count) for frame, count in total.items()]
    by_function.sort(key=lambda row: (-row[2], -row[3], row[0]))
    return by_process, by_thread, by_function


def microseconds(value: float) -> str:
    if value >= 1000000:
        return f"{value / 1000000:.3f} s"
    if value >= 1000:
        return f"{value / 1000:.2f} ms"
    return f"{value:.0f} us"


def summarise_spans(trace: Trace) -> list[tuple]:
    totals: dict[tuple[str, int], list] = {}
    for span in trace.spans:
        if span.end is None:
            continue

        key = (span.name, span.category)
        entry = totals.setdefault(key, [0, 0, 0, 0])
        entry[0] += 1
        entry[1] += span.duration
        entry[2] = max(entry[2], span.duration)
        entry[3] += span.self_time

    rows = [
        (name, category, count, total, longest, own)
        for (name, category), (count, total, longest, own) in totals.items()
    ]
    # Stable ordering: total descending, then name, so two runs sort the same way and a diff of two reports shows only
    # measurement differences.
    rows.sort(key=lambda row: (-row[3], row[0]))
    return rows


def summarise_processes(trace: Trace) -> list[tuple]:
    running: dict[int, int] = defaultdict(int)
    last: dict[int, tuple[int, int]] = {}

    for record in trace.records:
        if record.kind != KIND_SWITCH:
            continue

        previous = last.get(record.processor)

        # Not a truth test: the kernel is identity zero, so a processor running it since timestamp zero is (0, 0), which
        # a truth test would discard.
        if previous is not None:
            running[previous[0]] += record.timestamp - previous[1]

        last[record.processor] = (record.argument, record.timestamp)

    traced: dict[int, int] = defaultdict(int)
    for span in trace.spans:
        if (span.end is not None) and (span.depth == 0):
            traced[span.process] += span.duration

    processes = set(running) | set(traced)
    rows = [(trace.process_name(process), process, running[process], traced[process]) for process in processes]

    # Idle last regardless of its total. It is the absence of work, and ranking it by size would bury everything else
    # under the row meaning nothing happened.
    rows.sort(key=lambda row: (row[1] == IDLE_PROCESSOR, -row[2], -row[3], row[0]))
    return rows


def summarise_counters(trace: Trace) -> list[tuple]:
    counters: dict[str, list] = {}
    for record in trace.records:
        if record.kind != KIND_COUNTER:
            continue

        entry = counters.setdefault(record.name, [0, record.argument, record.argument, 0])
        entry[0] += 1
        entry[1] = min(entry[1], record.argument)
        entry[2] = max(entry[2], record.argument)
        entry[3] = record.argument

    rows = [(name, *values) for name, values in counters.items()]
    rows.sort(key=lambda row: row[0])
    return rows


@dataclass
class Interval:
    """Part of a thread's life the scheduler records: running on a processor, ready to run, or blocked until a wake.

    A blocked interval ends at its wake, which `waker` made: a thread, or zero for an interrupt handler or deferred
    call, `source` being its address when the kernel recorded one. The wake signalled an object of type `signalled`."""

    start: int
    end: int
    state: str
    processor: int = UNKNOWN_PROCESSOR
    waker: int | None = None
    signalled: int = 0
    source: int = 0


class Timelines:
    """Each thread's intervals, from the scheduler's switch records (kernel/scheduling.md#tracing).

    A switch record starts a thread on a processor, which runs it until the processor's next record. Between two runs
    the thread was ready (preempted), or blocked until the wake its next switch record describes and then ready until
    it ran. The kernel's records end at its last flush, while programs' go on, so a processor's last run is taken to
    end with the last switch record of any processor, and nothing is known of any thread after that."""

    def __init__(self, trace: Trace):
        self.threads: dict[int, list[Interval]] = defaultdict(list)
        self.processes: dict[int, int] = {}

        last = max((record.timestamp for record in trace.records if record.kind == KIND_SWITCH), default=0)
        switches: dict[int, list[Record]] = defaultdict(list)
        for record in trace.records:
            if record.kind == KIND_SWITCH:
                switches[record.processor].append(record)
            elif record.process:
                self.processes.setdefault(record.thread, record.process)

        runs: dict[int, list[tuple[int, int, Record]]] = defaultdict(list)
        for records in switches.values():
            for index, record in enumerate(records):
                if record.argument == IDLE_PROCESSOR:
                    continue

                end = records[index + 1].timestamp if (index + 1) < len(records) else last
                runs[record.thread].append((record.timestamp, end, record))
                self.processes[record.thread] = record.argument

        for thread, spans in runs.items():
            spans.sort(key=lambda run: run[0])
            intervals = self.threads[thread]
            for start, end, record in spans:
                # Woken before its first run: blocked for as long as the trace can say.
                if (not intervals) and (len(record.values) >= 3):
                    waker, delay, signalled = record.values[:3]
                    source = record.values[3] if len(record.values) > 3 else 0
                    woken = max(0, start - delay)
                    intervals.append(Interval(0, woken, "blocked", waker=waker, signalled=signalled, source=source))
                    if start > woken:
                        intervals.append(Interval(woken, start, "ready"))
                elif intervals:
                    previous = intervals[-1]

                    # Reselected with nothing in between: one run.
                    if (previous.state == "running") and (previous.end >= start) and not record.values:
                        previous.end = max(previous.end, end)
                        continue

                    gap = previous.end
                    if len(record.values) >= 3:
                        waker, delay, signalled = record.values[:3]
                        source = record.values[3] if len(record.values) > 3 else 0
                        woken = min(start, max(gap, start - delay))
                        if woken > gap:
                            blocked = Interval(gap, woken, "blocked", waker=waker, signalled=signalled, source=source)
                            intervals.append(blocked)
                        gap = woken
                    if start > gap:
                        intervals.append(Interval(gap, start, "ready"))

                intervals.append(Interval(start, end, "running", record.processor))

        self.starts = {thread: [interval.start for interval in intervals] for thread, intervals in self.threads.items()}

    def __bool__(self) -> bool:
        return bool(self.threads)

    def covers(self, thread: int, start: int, end: int) -> bool:
        """Whether the records say what `thread` was doing from `start` to `end`."""
        return (self.at(thread, end) is not None) and (self.at(thread, start + 1) is not None)

    def at(self, thread: int, time: int) -> Interval | None:
        """The interval of `thread` that time `time` ends, so a walk backwards from an interval's end finds it."""
        starts = self.starts.get(thread)
        if not starts:
            return None

        index = bisect.bisect_left(starts, time) - 1
        if index < 0:
            return None

        interval = self.threads[thread][index]
        return interval if time <= interval.end else None


@dataclass
class Segment:
    """Part of a critical path: what one thread was doing, or waiting for, during [start, end). A wait for an interrupt
    or deferred call keeps the address of the function that ended it in `source`."""

    start: int
    end: int
    thread: int
    process: int
    state: str
    label: str = ""
    source: int = 0


class Labels:
    """Says what a thread was doing at a moment: serving a call, preferably one of the flows being followed, or else
    inside a span of its own."""

    def __init__(self, trace: Trace, flows: set[int]):
        self.trace = trace
        self.flows = flows
        self.serving: dict[int, list[Call]] = defaultdict(list)
        for call in trace.calls:
            if call.arrived is not None:
                self.serving[call.arrived.thread].append(call)

        # A kernel span counts once it names its thread: the kernel's records name the thread they ran on, its spans'
        # older ones zero.
        self.spans: dict[int, list[Span]] = defaultdict(list)
        for span in trace.spans:
            if (not span.asynchronous) and (span.end is not None) and (span.process or span.thread):
                self.spans[span.thread].append(span)
        for spans in self.spans.values():
            spans.sort(key=lambda span: span.start)
        self.starts = {thread: [span.start for span in spans] for thread, spans in self.spans.items()}

        # Where what a thread is doing can change: a call arriving or answered, a span starting or ending.
        changes: dict[int, set[int]] = defaultdict(set)
        for thread, calls in self.serving.items():
            for call in calls:
                changes[thread].add(call.arrived.timestamp)
                if call.answered is not None:
                    changes[thread].add(call.answered.timestamp)
        for thread, spans in self.spans.items():
            for span in spans:
                changes[thread].update((span.start, span.end))
        self.changes = {thread: sorted(times) for thread, times in changes.items()}

    def change_before(self, thread: int, time: int, floor: int) -> int:
        """The latest moment after `floor` and before `time` at which what `thread` was doing could change, or
        `floor`."""
        times = self.changes.get(thread)
        if not times:
            return floor

        index = bisect.bisect_left(times, time) - 1
        return times[index] if (index >= 0) and (times[index] > floor) else floor

    def at(self, thread: int, time: int) -> str:
        """What `thread` was doing in the moment before `time`."""
        serving = [
            call
            for call in self.serving.get(thread, ())
            if call.arrived.timestamp < time and ((call.answered is None) or (time <= call.answered.timestamp))
        ]
        followed = [call for call in serving if call.flow in self.flows]
        if followed or (len(serving) == 1):
            return f"serving {(followed or serving)[-1].name}"

        spans = self.spans.get(thread)
        if spans:
            index = bisect.bisect_right(self.starts[thread], time)
            innermost = None

            # Back through the spans started before this moment, as far as an enclosing one could reasonably begin.
            # A kernel span is inside whatever the thread's own spans were doing when it entered the kernel, and depths
            # are counted separately for the two, so it ranks above any of the thread's own.
            def rank(span: Span) -> tuple[bool, int]:
                return (not span.process, span.depth)

            for span in reversed(spans[max(0, index - 64) : index]):
                inside = span.start < time <= span.end
                if inside and ((innermost is None) or (rank(span) > rank(innermost))):
                    innermost = span
            if innermost is not None:
                return innermost.name

        return ""


def critical_path(timelines: Timelines, labels: Labels, thread: int, start: int, end: int) -> list[Segment]:
    """What the work on `thread` between `start` and `end` waited for, latest first.

    Walks back from `end`. Time the thread ran or sat ready is its own; time it was blocked belongs to whatever woke it,
    so the walk follows that thread back from the wake to when the block began, and then carries on with the first. A
    wake from an interrupt or deferred call ends the chain there."""
    segments: list[Segment] = []
    pending = [(thread, end, start)]
    followed: set[tuple[int, int]] = set()

    while pending:
        current, time, lower = pending.pop()
        process = timelines.processes.get(current, 0)

        while time > lower:
            interval = timelines.at(current, time)
            if interval is None:
                segments.append(Segment(lower, time, current, process, "unknown"))
                break

            begun = max(interval.start, lower)
            waker = interval.waker
            if (
                interval.state == "blocked"
                and waker
                and waker != current
                and (waker in timelines.threads)
                and ((waker, time) not in followed)
            ):
                # The waker's own time up to the wake, then this thread again from when it blocked.
                followed.add((waker, time))
                pending.append((current, begun, lower))
                pending.append((waker, time, begun))
                break

            state = interval.state
            label = ""
            if state == "running":
                label = labels.at(current, time)
                begun = labels.change_before(current, time, begun)
            elif state == "blocked":
                if waker == 0:
                    state = "interrupt"
                    signalled = interval.signalled
                    label = OBJECT_TYPES[signalled] if signalled < len(OBJECT_TYPES) else f"type {signalled}"
                elif waker is not None:
                    label = f"woken by {labels.trace.thread_label(waker)}"

            segments.append(Segment(begun, time, current, process, state, label, interval.source))
            time = begun

    return segments


def flows_of(trace: Trace, root: Span) -> set[int]:
    """The flows a span's work went out on: those of the calls it or a span inside it made."""
    callers: set[int] = set()
    waiting = [root]
    while waiting:
        span = waiting.pop()
        callers.add(id(span))
        waiting.extend(span.children)

    return {call.flow for call in trace.calls if (call.caller is not None) and (id(call.caller) in callers)}


def flow_rows(trace: Trace, flows: set[int], start: int, end: int) -> list[tuple[int, Call]]:
    """The round trips of `flows` begun between `start` and `end`, each under the call it was made to answer."""
    calls = sorted(
        (call for call in trace.calls if call.flow in flows and start <= call.sent.timestamp <= end),
        key=lambda call: call.sent.timestamp,
    )

    def parent(call: Call) -> Call | None:
        found = None
        for other in calls:
            arrived = other.arrived
            if (other is call) or (arrived is None) or (arrived.process != call.sent.process):
                continue

            answered = other.answered.timestamp if other.answered is not None else end
            inside = arrived.timestamp <= call.sent.timestamp <= answered
            if inside and ((found is None) or (arrived.timestamp > found.arrived.timestamp)):
                found = other
        return found

    children: dict[int, list[Call]] = defaultdict(list)
    roots = []
    for call in calls:
        above = parent(call)
        if above is None:
            roots.append(call)
        else:
            children[id(above)].append(call)

    rows: list[tuple[int, Call]] = []

    def walk(call: Call, depth: int) -> None:
        rows.append((depth, call))
        for child in children[id(call)]:
            walk(child, depth + 1)

    for call in roots:
        walk(call, 0)
    return rows


def describe(trace: Trace, segment: Segment, symbols: Symbols | None = None) -> str:
    where = f"{trace.process_name(segment.process)} ({trace.thread_label(segment.thread)})"
    if segment.state == "interrupt":
        if segment.source:
            return f"{kernel_function(symbols, segment.source)}, signalling {segment.label}"
        return f"an interrupt or deferred call, signalling {segment.label}"
    if segment.state == "unknown":
        return f"{where}, before or beyond its scheduling records"
    return f"{where}: {segment.label}" if segment.label else where


def kernel_function(symbols: Symbols | None, address: int) -> str:
    """The name of the kernel function at `address`, an interrupt handler or deferred call, or the address."""
    if symbols is not None:
        sample = Sample(0, 0, 0, 0, (address,))
        symbols.prepare([sample])
        frames = symbols.frames(sample)
        if frames and not frames[0].function.startswith("0x"):
            return frames[0].function
    return f"the handler at {address:#x}"


def merged(segments: list[Segment]) -> list[Segment]:
    """Segments in time order, with neighbors describing the same thing joined."""
    out: list[Segment] = []
    for segment in sorted(segments, key=lambda segment: segment.start):
        last = out[-1] if out else None
        if (
            last is not None
            and (last.thread, last.state, last.label, last.source)
            == (segment.thread, segment.state, segment.label, segment.source)
            and last.end >= segment.start
        ):
            last.end = max(last.end, segment.end)
        else:
            out.append(dataclasses.replace(segment))
    return out


def critical_report(trace: Trace, name: str, top: int, symbols: Symbols | None = None) -> list[str]:
    """The slowest instance of a span explained end to end: the flow it went out on, and its critical path, which says
    where its time went across every thread and process it waited for. With more than one instance, also where their
    time went altogether."""
    instances = [span for span in trace.spans if (span.name == name) and (span.end is not None)]
    if not instances:
        return [f"No completed span named {name!r}."]

    # The slowest the scheduling records cover, since a path through time they do not cover says nothing.
    timelines = Timelines(trace)
    covered = [span for span in instances if timelines.covers(span.thread, span.start, span.end)]
    if timelines and covered:
        instances = covered
    slowest = max(instances, key=lambda span: span.duration)
    out = [
        f"Critical path of {name}: the slowest of {len(instances)}, {microseconds(slowest.duration)} from "
        f"{slowest.start / 1000000:.6f} s, {trace.process_name(slowest.process)} {trace.thread_label(slowest.thread)}"
    ]
    skipped = len([span for span in trace.spans if (span.name == name) and (span.end is not None)]) - len(instances)
    if skipped:
        out.append(f"  ({skipped} more fall outside the scheduling records and are left out.)")

    flows = flows_of(trace, slowest)
    rows = flow_rows(trace, flows, slowest.start, slowest.end)
    if rows:
        out.append("")
        plural = "s" if len(flows) > 1 else ""
        out.append(f"  Round trips of its flow{plural} ({', '.join(map(hex, sorted(flows)))})")
        out.append(f"  {'round trip':>11}  {'served':>11}  {'waited':>11}  call")
        for depth, call in rows:
            caller = call.caller
            whole = microseconds(caller.duration) if (caller is not None) and (caller.end is not None) else "-"
            served = (
                microseconds(call.answered.timestamp - call.arrived.timestamp)
                if (call.arrived is not None) and (call.answered is not None)
                else "-"
            )
            waited = microseconds(call.arrived.timestamp - call.sent.timestamp) if call.arrived is not None else "-"
            callee = trace.process_name(call.arrived.process) if call.arrived is not None else "?"
            label = f"{'  ' * depth}{call.name}  {trace.process_name(call.sent.process)} -> {callee}"
            out.append(f"  {whole:>11}  {served:>11}  {waited:>11}  {label}")

    if not timelines:
        out.append("")
        out.append("  No scheduling records: trace sched as well to see the critical path.")
        return out

    labels = Labels(trace, flows)
    path = critical_path(timelines, labels, slowest.thread, slowest.start, slowest.end)

    def where(segments: list[Segment], total: int, heading: str) -> None:
        sums: dict[tuple[str, str], int] = defaultdict(int)
        for segment in segments:
            sums[(segment.state, describe(trace, segment, symbols))] += segment.end - segment.start

        ranked = sorted(sums.items(), key=lambda item: (-item[1], item[0]))
        out.append("")
        out.append(heading)
        out.append(f"  {'share':>6}  {'time':>11}  {'state':<9} where")
        for (state, place), time in ranked[:top]:
            share = (100.0 * time / total) if total else 0.0
            out.append(f"  {share:>5.1f}%  {microseconds(time):>11}  {state:<9} {place}")
        if len(ranked) > top:
            out.append(f"  ... and {len(ranked) - top} more")

    where(path, slowest.duration, "  Where its time went")

    out.append("")
    out.append("  In order")
    out.append(f"  {'at':>11}  {'time':>11}  {'state':<9} where")
    ordered = merged(path)
    for segment in ordered[: top * 4]:
        at = microseconds(segment.start - slowest.start)
        out.append(
            f"  {'+' + at:>11}  {microseconds(segment.end - segment.start):>11}  {segment.state:<9} "
            f"{describe(trace, segment, symbols)}"
        )
    if len(ordered) > top * 4:
        out.append(f"  ... and {len(ordered) - top * 4} more")

    if len(instances) > 1:
        everything: list[Segment] = []
        total = 0
        for span in instances:
            labels = Labels(trace, flows_of(trace, span))
            everything.extend(critical_path(timelines, labels, span.thread, span.start, span.end))
            total += span.duration
        where(everything, total, f"  Where the time of all {len(instances)} went")

    return out


def wakes_report(trace: Trace, top: int, symbols: Symbols | None = None) -> str:
    """What woke threads, from the scheduler's switch records: wakes a second by what made them, and how many of those
    started a processor that was idle, then the threads timers woke, with how long each had slept. For finding what
    keeps an idle machine's processors from staying idle (library/trace.md#what-wakes-an-idle-machine)."""
    switches: dict[int, list[Record]] = defaultdict(list)
    for record in trace.records:
        if record.kind == KIND_SWITCH:
            switches[record.processor].append(record)
    if not switches:
        return "No scheduling records: trace sched.\n"

    times = [record.timestamp for records in switches.values() for record in records]
    seconds = max((max(times) - min(times)) / 1e6, 1e-6)

    names: dict[int, str] = {}

    def made_by(record: Record) -> str:
        waker, _, _ = record.values[:3]
        if waker:
            return "a thread"
        source = record.values[3] if len(record.values) > 3 else 0
        if not source:
            return "an interrupt or deferred call"
        if source not in names:
            names[source] = kernel_function(symbols, source)
        return names[source]

    # Each start after a wake, in time order, with whether its processor was idle and when the thread last stopped.
    starts: list[tuple[Record, bool]] = []
    stopped: dict[int, int] = {}
    slept: dict[int, int] = {}
    for records in switches.values():
        records.sort(key=lambda record: record.timestamp)
        for index, record in enumerate(records):
            if record.argument == IDLE_PROCESSOR:
                continue
            if len(record.values) >= 3:
                starts.append((record, (index > 0) and (records[index - 1].argument == IDLE_PROCESSOR)))
            if (index + 1) < len(records):
                stopped[id(record)] = records[index + 1].timestamp

    # How long each woken thread slept: from the end of its previous run to its wake.
    last_stop: dict[int, int] = {}
    runs = sorted(
        (record for records in switches.values() for record in records if record.argument != IDLE_PROCESSOR),
        key=lambda record: record.timestamp,
    )
    for record in runs:
        if (len(record.values) >= 3) and (record.thread in last_stop):
            slept[id(record)] = (record.timestamp - record.values[1]) - last_stop[record.thread]
        if id(record) in stopped:
            last_stop[record.thread] = stopped[id(record)]

    by_maker: Counter[str] = Counter()
    idle_by_maker: Counter[str] = Counter()
    timer_wakes: dict[tuple[int, int], list[Record]] = defaultdict(list)
    timer_idle: Counter[tuple[int, int]] = Counter()
    for record, was_idle in starts:
        maker = made_by(record)
        by_maker[maker] += 1
        idle_by_maker[maker] += was_idle
        if "processTimers" in maker:
            timer_wakes[(record.argument, record.thread)].append(record)
            timer_idle[(record.argument, record.thread)] += was_idle

    out = [f"Wakes over {seconds:.1f} s of scheduling records", f"  {'per s':>7}  {'idle':>7}  made by"]
    for maker, count in by_maker.most_common(top):
        out.append(f"  {count / seconds:7.2f}  {idle_by_maker[maker] / seconds:7.2f}  {maker}")

    out += ["", "Threads timers woke, and how long they had slept (ms)"]
    out.append(f"  {'per s':>7}  {'idle':>7}  {'median':>9} {'least':>9} {'most':>9}  thread")
    ranked = sorted(timer_wakes.items(), key=lambda item: -len(item[1]))[:top]
    for (process, thread), records in ranked:
        lengths = sorted(slept[id(record)] / 1000 for record in records if id(record) in slept)
        spread = (
            f"{lengths[len(lengths) // 2]:9.1f} {lengths[0]:9.1f} {lengths[-1]:9.1f}" if lengths else f"{'?':>9} " * 3
        )
        out.append(
            f"  {len(records) / seconds:7.2f}  {timer_idle[(process, thread)] / seconds:7.2f}  {spread.rstrip()}  "
            f"{trace.process_name(process)} {trace.thread_label(thread)}"
        )
    return "\n".join(out) + "\n"


def tree_rows(trace: Trace, root: str, limit: int) -> list[tuple]:
    """Aggregates every instance of one span into a single shape.

    One instance is a sample, often a misleading one. The question "where did the time go" is about the work's typical
    shape, so instances with the same name at the same position are summed and the count is reported alongside the time.
    """
    instances = [span for span in trace.spans if (span.name == root) and (span.end is not None)]
    if not instances:
        return []

    rows: list[tuple] = []

    def walk(spans: list[Span], depth: int, parent_total: int) -> None:
        total = sum(span.duration for span in spans)
        rows.append((depth, spans[0].name, len(spans), total, parent_total))

        if depth >= limit:
            return

        grouped: dict[str, list[Span]] = {}
        for span in spans:
            for child in span.children:
                if child.end is not None:
                    grouped.setdefault(child.name, []).append(child)

        accounted = 0
        for name in sorted(grouped, key=lambda key: -sum(s.duration for s in grouped[key])):
            accounted += sum(span.duration for span in grouped[name])
            walk(grouped[name], depth + 1, total)

        if grouped and ((total - accounted) > 0):
            rows.append((depth + 1, "(unaccounted)", 0, total - accounted, total))

    walk(instances, 0, 0)
    return rows


def report(
    trace: Trace,
    top: int,
    root: str | None,
    depth: int,
    symbols: Symbols | None = None,
    critical: str | None = None,
) -> str:
    out: list[str] = []
    timed = [record.timestamp for record in trace.records]
    covered = (max(timed) - min(timed)) if timed else 0

    out.append("Trace")
    out.append(f"  interval   {microseconds(covered)}")
    out.append(f"  records    {len(trace.records)}")
    out.append(f"  spans      {len(trace.spans)}")
    out.append(f"  processes  {len(trace.names)}")
    if trace.samples:
        out.append(f"  samples    {len(trace.samples)}")

    # Anything making the trace incomplete is reported here rather than left for the reader to infer from a suspiciously
    # small number.
    problems = []
    if trace.dropped:
        problems.append(f"{trace.dropped} records dropped")
    if trace.lost_blocks:
        problems.append(f"{trace.lost_blocks} blocks lost")
    if trace.damaged_blocks:
        problems.append(f"{trace.damaged_blocks} blocks damaged")
    if trace.unterminated:
        problems.append(f"{trace.unterminated} spans never ended")
    if trace.unmatched_ends:
        problems.append(f"{trace.unmatched_ends} unmatched ends")
    if trace.unfinished_async:
        problems.append(f"{trace.unfinished_async} calls never came back")
    out.append("  gaps       " + (", ".join(problems) if problems else "none"))
    out.append("")
    out.append("  Under QEMU, times are the guest's own microseconds, emulated or accelerated, so")
    out.append("  they depend on its settings. Use them to compare, not as absolutes.")

    rows = summarise_spans(trace)
    if rows:
        out.append("")
        out.append(f"Spans by total time (top {min(top, len(rows))} of {len(rows)})")
        out.append(f"  {'total':>11}  {'self':>11}  {'count':>6}  {'mean':>10}  {'max':>10}  {'cat':<6} name")
        for name, category, count, total, longest, own in rows[:top]:
            out.append(
                f"  {microseconds(total):>11}  {microseconds(own):>11}  {count:>6}  "
                f"{microseconds(total / count):>10}  {microseconds(longest):>10}  "
                f"{category_name(category):<6} {name}"
            )

    processes = summarise_processes(trace)
    if processes:
        out.append("")
        out.append("Processes")
        out.append(f"  {'on cpu':>11}  {'traced':>11}  {'id':>6}  name")
        for name, identity, on_cpu, traced in processes[:top]:
            shown = "-" if identity == IDLE_PROCESSOR else str(identity)
            out.append(f"  {microseconds(on_cpu):>11}  {microseconds(traced):>11}  {shown:>6}  {name}")

        if len(processes) > top:
            out.append(f"  ... and {len(processes) - top} more")

    counters = summarise_counters(trace)
    if counters:
        out.append("")
        out.append("Counters")
        out.append(f"  {'count':>6}  {'min':>12}  {'max':>12}  {'last':>12}  name")
        for name, count, low, high, last in counters:
            out.append(f"  {count:>6}  {low:>12}  {high:>12}  {last:>12}  {name}")

    if trace.samples:
        by_process, by_thread, by_function = summarise_samples(trace, symbols or Symbols(trace, None, None))
        count = len(trace.samples)

        out.append("")
        out.append(f"Samples by process (each {microseconds(SAMPLE_MICROSECONDS)} of a busy processor)")
        out.append(f"  {'samples':>8}  {'share':>6}  {'id':>6}  name")
        for name, identity, samples in by_process[:top]:
            out.append(f"  {samples:>8}  {100.0 * samples / count:>5.1f}%  {identity:>6}  {name}")

        out.append("")
        out.append(f"Samples by thread (top {min(top, len(by_thread))} of {len(by_thread)})")
        out.append(f"  {'samples':>8}  {'share':>6}  {'thread':>8}  process: thread")
        for process, thread, name, samples in by_thread[:top]:
            out.append(
                f"  {samples:>8}  {100.0 * samples / count:>5.1f}%  {thread:>8}  {process}"
                + (f": {name}" if name else "")
            )

        out.append("")
        out.append(f"Functions by samples (top {min(top, len(by_function))} of {len(by_function)})")
        out.append(f"  {'self':>8}  {'share':>6}  {'total':>8}  {'share':>6}  function")
        for function, module, own, total in by_function[:top]:
            where = f"  [{os.path.basename(module)}]" if module and not function.startswith(module) else ""
            shares = f"{100.0 * own / count:>5.1f}%  {total:>8}  {100.0 * total / count:>5.1f}%"
            out.append(f"  {own:>8}  {shares}  {function}{where}")

    if root:
        rows = tree_rows(trace, root, depth)
        out.append("")
        if not rows:
            out.append(f"No completed span named {root!r}.")
        else:
            out.append(f"Inside {root}")
            out.append(f"  {'total':>11}  {'share':>6}  {'count':>6}  name")
            for level, name, count, total, parent_total in rows:
                share = f"{(100.0 * total / parent_total):.1f}%" if parent_total else "100.0%"
                label = ("  " * level) + name
                out.append(f"  {microseconds(total):>11}  {share:>6}  {(count if count else ''):>6}  {label}")

    if critical:
        out.append("")
        out.extend(critical_report(trace, critical, top, symbols))

    return "\n".join(out) + "\n"


def compare(before: Trace, after: Trace, top: int) -> str:
    first = {(name, category): (count, total) for name, category, count, total, _, _ in summarise_spans(before)}
    second = {(name, category): (count, total) for name, category, count, total, _, _ in summarise_spans(after)}

    rows = []
    for key in set(first) | set(second):
        was_count, was = first.get(key, (0, 0))
        now_count, now = second.get(key, (0, 0))
        rows.append((key[0], key[1], was_count, now_count, was, now, now - was))

    rows.sort(key=lambda row: (-abs(row[6]), row[0]))

    out = ["Change (after minus before)"]
    out.append(f"  {'before':>11}  {'after':>11}  {'delta':>12}  {'count':>13}  {'cat':<6} name")
    for name, category, was_count, now_count, was, now, delta in rows[:top]:
        # Both signs shown. An unsigned magnitude would read as an improvement either way, the one mistake a comparison
        # must not allow.
        sign = "+" if delta > 0 else "-"
        out.append(
            f"  {microseconds(was):>11}  {microseconds(now):>11}  "
            f"{sign + microseconds(abs(delta)) if delta else '0 us':>12}  "
            f"{f'{was_count} -> {now_count}':>13}  {category_name(category):<6} {name}"
        )

    # Counters last, sorted by name rather than size: this is where a benchmark's headline number appears, and a run is
    # judged by whether it moved.
    was_counters = {row[0]: row[4] for row in summarise_counters(before)}
    now_counters = {row[0]: row[4] for row in summarise_counters(after)}
    names = sorted(set(was_counters) | set(now_counters))
    if names:
        out.append("")
        out.append("Counters (last value)")
        out.append(f"  {'before':>13}  {'after':>13}  {'delta':>13}  name")
        for name in names:
            was_value = was_counters.get(name, 0)
            now_value = now_counters.get(name, 0)
            delta = now_value - was_value
            shown = f"{'+' if delta > 0 else ''}{delta}" if delta else "0"
            out.append(f"  {was_value:>13}  {now_value:>13}  {shown:>13}  {name}")

    return "\n".join(out) + "\n"


def profile_events(trace: Trace, symbols: Symbols) -> list[dict]:
    """The samples as V8's CPU profile events, the form of stack sample Perfetto's JSON importer reads: per thread, a
    Profile giving its start, then a ProfileChunk holding the tree of the stacks seen, which sample is at which node,
    and the time between samples. The UI shows them on the thread's track, with a flame graph of a selection.

    Each thread is a profile of its own, keyed by its ID, since the importer keeps one clock and one node table per
    profile and process, and a profile's time deltas must belong to one sequence."""
    symbols.prepare(trace.samples)

    threads: dict[tuple[int, int], list[Sample]] = defaultdict(list)
    for sample in trace.samples:
        threads[(sample.process, sample.thread)].append(sample)

    events: list[dict] = []
    for (process, thread), samples in sorted(threads.items()):
        samples.sort(key=lambda sample: sample.timestamp)
        start = samples[0].timestamp

        events.append(
            {
                "ph": "P",
                "name": "Profile",
                "id": thread,
                "pid": process,
                "tid": thread,
                "ts": start,
                "cat": "sample",
                "args": {"data": {"startTime": start}},
            }
        )

        nodes: list[dict] = []
        children: dict[tuple[int, Frame], int] = {}
        leaves: list[int] = []
        deltas: list[int] = []
        previous = start

        for sample in samples:
            parent = 0
            for frame in reversed(symbols.frames(sample)):
                node = children.get((parent, frame))
                if node is None:
                    node = len(nodes) + 1
                    children[(parent, frame)] = node
                    entry = {"id": node, "callFrame": {"functionName": frame.function, "url": frame.module}}
                    if parent:
                        entry["parent"] = parent
                    nodes.append(entry)
                parent = node

            # A stack nothing could be read from still counts, as the thread being busy.
            if not parent:
                parent = children.setdefault((0, Frame("(unknown)", "")), len(nodes) + 1)
                if parent > len(nodes):
                    nodes.append({"id": parent, "callFrame": {"functionName": "(unknown)", "url": ""}})

            leaves.append(parent)
            deltas.append(sample.timestamp - previous)
            previous = sample.timestamp

        events.append(
            {
                "ph": "P",
                "name": "ProfileChunk",
                "id": thread,
                "pid": process,
                "tid": thread,
                "ts": start,
                "cat": "sample",
                "args": {"data": {"cpuProfile": {"nodes": nodes, "samples": leaves}, "timeDeltas": deltas}},
            }
        )

    return events


def to_chrome_json(trace: Trace, symbols: Symbols | None = None) -> str:
    events: list[dict] = []

    for process, name in sorted(trace.names.items()):
        events.append({"ph": "M", "pid": process, "tid": 0, "name": "process_name", "args": {"name": name}})
    for record in trace.records:
        if record.kind == KIND_THREAD:
            events.append(
                {
                    "ph": "M",
                    "pid": record.argument,
                    "tid": record.thread,
                    "name": "thread_name",
                    "args": {"name": record.name},
                }
            )

    for record in trace.records:
        common = {
            "pid": record.process,
            "tid": record.thread,
            "ts": record.timestamp,
            "cat": category_name(record.category),
            "name": record.name,
        }
        if record.kind == KIND_BEGIN:
            events.append({**common, "ph": "B"})
        elif record.kind == KIND_END:
            events.append({**common, "ph": "E"})
        elif record.kind in (KIND_ASYNC_BEGIN, KIND_ASYNC_END):
            events.append(
                {
                    **common,
                    "ph": "b" if record.kind == KIND_ASYNC_BEGIN else "e",
                    "id": record.argument,
                    "scope": record.name,
                }
            )
        elif record.kind == KIND_INSTANT:
            events.append({**common, "ph": "i", "s": "t"})
        elif record.kind == KIND_COUNTER:
            events.append({**common, "ph": "C", "args": {record.name: record.argument}})
        elif record.kind == KIND_SWITCH:
            events.append(
                {
                    **common,
                    "ph": "i",
                    "s": "g",
                    "tid": record.processor,
                    "name": f"cpu {record.processor} -> process {record.argument}",
                }
            )

    events.extend(flow_events(trace))

    if trace.samples:
        events.extend(profile_events(trace, symbols or Symbols(trace, None, None)))

    return json.dumps({"traceEvents": events, "displayTimeUnit": "ms"}, indent=1)


def flow_events(trace: Trace) -> list[dict]:
    """An arrow for each message of a flow: a call to where it arrived, and its answer back to its caller.

    Each end is a slice of no duration on its thread's track, which the arrow binds to by identity (flow events v2). A
    flow's records cannot bind by its own identity, since one flow is many messages, so each message gets one of its
    own."""
    events: list[dict] = []
    arrows = 0

    def arrow(start: Record | None, end_process: int, end_thread: int, end_time: int, name: str, flow: int) -> None:
        nonlocal arrows
        if start is None:
            return

        arrows += 1
        common = {"ph": "X", "dur": 0, "cat": "flow", "name": name, "bind_id": arrows, "args": {"flow": hex(flow)}}
        events.append({**common, "pid": start.process, "tid": start.thread, "ts": start.timestamp, "flow_out": True})
        events.append({**common, "pid": end_process, "tid": end_thread, "ts": end_time, "flow_in": True})

    for call in trace.calls:
        if call.arrived is not None:
            arrived = call.arrived
            arrow(call.sent, arrived.process, arrived.thread, arrived.timestamp, call.name, call.flow)

        caller = call.caller
        if (call.answered is not None) and (caller is not None) and (caller.end is not None):
            arrow(call.answered, caller.process, caller.thread, caller.end, call.name, call.flow)

    for hop in trace.hops:
        if hop.arrived is not None:
            arrow(hop.left, hop.arrived.process, hop.arrived.thread, hop.arrived.timestamp, hop.name, hop.flow)

    return events


def read(source: str | None) -> Trace:
    text = Path(source).read_text(errors="replace") if source else sys.stdin.read()
    blocks, lost = decode_blocks(text)
    records, damaged = decode_records(blocks)
    return build(records, lost, damaged)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("log", nargs="?", help="a captured console; standard input if absent")
    parser.add_argument("--mode", choices=["report", "json", "compare"], default="report")
    parser.add_argument("--against", help="the second log, for compare")
    parser.add_argument("--top", type=int, default=25, help="rows in each ranked table")
    parser.add_argument("--tree", help="break one span down into what it is made of")
    parser.add_argument("--depth", type=int, default=6, help="how far --tree descends")
    parser.add_argument(
        "--critical",
        metavar="SPAN",
        help="explain the slowest span of this name end to end: its flow's round trips and its critical path",
    )
    parser.add_argument(
        "--flame",
        action="store_true",
        help="write the samples as folded stacks, for flamegraph.pl, inferno or speedscope, rather than a report",
    )
    parser.add_argument("--within", metavar="SPAN", help="keep only the samples taken inside a span of this name")
    parser.add_argument(
        "--symbols",
        action="append",
        metavar="DIRECTORY|LABEL=FILE",
        help="where the .dbg files are, or the unstripped file for objects labelled LABEL; repeat for more, which are "
        "searched in order. The architecture's build directory for a log in out/<arch>/<mode>",
    )
    parser.add_argument(
        "--kernel", metavar="FILE", help="the kernel's .dbg file; that mode's for a log in out/<arch>/<mode>"
    )
    parser.add_argument(
        "--messages",
        action="store_true",
        help="decode the messages of programs traced for them (DESKTOP_TRACE_MESSAGES=1), rather than a report",
    )
    parser.add_argument(
        "--schemas",
        metavar="FILE",
        help="the build's rpc-schemas.json, for --messages; the architecture's build's for a log in out/<arch>/<mode>",
    )
    parser.add_argument(
        "--process", action="append", metavar="NAME", help="with --messages, only the traced programs of this name"
    )
    parser.add_argument(
        "--wakes",
        action="store_true",
        help="what woke threads, and the threads timers woke, from sched records, rather than a report",
    )
    parser.add_argument("--output", help="write here rather than to standard output")
    arguments = parser.parse_args(argv)

    trace = read(arguments.log)
    if arguments.within:
        trace.samples = within(trace, arguments.within)

    sources, kernel = debug_locations(arguments.log, arguments.symbols, arguments.kernel)
    symbols = Symbols(trace, sources, kernel, bool(arguments.log) and faults.log_is_from_test_media(arguments.log))

    if arguments.messages:
        text = messages_report(trace, schemas_location(arguments.log, arguments.schemas), arguments.process)
    elif arguments.wakes:
        text = wakes_report(trace, arguments.top, symbols)
    elif arguments.flame:
        text = folded(trace, symbols, trace.samples)
    elif arguments.mode == "json":
        text = to_chrome_json(trace, symbols)
    elif arguments.mode == "compare":
        if not arguments.against:
            parser.error("compare needs --against")
        text = compare(trace, read(arguments.against), arguments.top)
    else:
        text = report(trace, arguments.top, arguments.tree, arguments.depth, symbols, arguments.critical)

    if arguments.output:
        Path(arguments.output).write_text(text)
    else:
        sys.stdout.write(text)

    return 0


if __name__ == "__main__":
    sys.exit(main())
