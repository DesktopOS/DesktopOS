#!/usr/bin/env python3
"""Reads a trace out of a captured console and says where the time went.

The guest writes measurements as base64 lines on the debug port, which tools/run.py already captures
to <builddir>/run.log. This decodes them and answers the question a profiler exists to answer, as
ranked text rather than as a timeline: which spans cost the most, what each process was doing, and
what the inside of one span is made of.

Text rather than a viewer because the reader is usually a program. `report` is bounded and its
ordering is stable, so two runs can be compared with `compare` or with diff; `json` is there for
the times somebody does want ui.perfetto.dev.

The record layout it decodes is common-include/desktop/trace_record.h, and the two have to agree.
"""

from __future__ import annotations

import argparse
import base64
import json
import struct
import sys
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path

LINE_PREFIX = "TRACE "

# common-include/desktop/trace_record.h. Fixed part, then nameLength bytes of name, then padding to
# the next multiple of eight.
RECORD = struct.Struct("<QQQBBBBI")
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

CATEGORIES = ["app", "loader", "rpc", "sched", "pager", "compress", "block", "fs"]

UNKNOWN_PROCESSOR = 0xFF

# What a switch record names when a processor went to its idle thread rather than to a process.
# desktop::kIdleProcessor, in common-include/base/system/system.h.
IDLE_PROCESSOR = 0xFFFFFFFFFFFFFFFF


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
        # Clamped, because an asynchronous child can outlive the span it started inside: a call
        # issued at the end of a phase is still outstanding when the phase closes. Negative self
        # time would be a number nobody could act on.
        return max(0, self.duration - sum(child.duration for child in self.children))


@dataclass
class Trace:
    records: list[Record] = field(default_factory=list)
    spans: list[Span] = field(default_factory=list)
    roots: list[Span] = field(default_factory=list)
    names: dict[int, str] = field(default_factory=dict)
    dropped: int = 0
    unterminated: int = 0
    unmatched_ends: int = 0
    lost_blocks: int = 0
    damaged_blocks: int = 0
    unfinished_async: int = 0

    def process_name(self, process: int) -> str:
        if process == IDLE_PROCESSOR:
            return "(idle)"

        return self.names.get(process, f"process {process}")


def category_name(index: int) -> str:
    return CATEGORIES[index] if 0 <= index < len(CATEGORIES) else f"category {index}"


def decode_blocks(text: str) -> tuple[list[tuple[int, int, bytes]], int]:
    """Pulls the trace lines out of a console, in order, and counts the ones that never arrived.

    Each line stands alone: the guest cuts a block at a record boundary, so a line that was lost or
    mangled costs its own records and nothing else.
    """
    blocks: dict[tuple[int, int], dict[int, bytes]] = defaultdict(dict)

    for line in text.splitlines():
        # The console interleaves everything, so a trace line can begin anywhere in one.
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

            timestamp, thread, argument, kind, category, processor, length, _ = RECORD.unpack_from(payload, at)
            span = (RECORD_SIZE + length + 7) & ~7

            # A block is whole records and nothing else, so anything that does not walk cleanly to
            # the end of it is a line that arrived damaged. Its records are dropped together rather
            # than half kept: a truncated line can still decode as base64, and a plausible-looking
            # record read out of the wreckage is worse than a missing one.
            if ((at + span) > len(payload)) or (kind > KIND_PROCESS) or (category >= len(CATEGORIES)):
                intact = False
                break

            name = payload[at + RECORD_SIZE : at + RECORD_SIZE + length].decode("utf-8", "replace")
            block.append(Record(timestamp, thread, argument, kind, category, processor, name, process))
            at += span

        if intact:
            records.extend(block)
        else:
            rejected += 1

    # Timestamps come from one clock in every process, which is what makes this ordering meaningful
    # across them. Python's sort is stable, so records within one block keep the order they were
    # written in when two share a microsecond.
    records.sort(key=lambda record: record.timestamp)
    return records, rejected


def build(records: list[Record], lost_blocks: int, damaged: int) -> Trace:
    trace = Trace(records=records, lost_blocks=lost_blocks, damaged_blocks=damaged)
    stacks: dict[tuple[int, int], list[Span]] = defaultdict(list)

    # Asynchronous spans still open, by the identity their two records share.
    outstanding: dict[tuple[int, int], Span] = {}

    for record in records:
        key = (record.process, record.thread)
        stack = stacks[key]

        if record.kind == KIND_PROCESS:
            trace.names[record.argument] = record.name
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

            # Parented by whatever was open on this thread when it started, so a round trip issued
            # from inside a phase still counts towards that phase. Matched by identity rather than
            # by position, because two of them can be outstanding at once.
            if stack:
                stack[-1].children.append(span)
            else:
                trace.roots.append(span)

            trace.spans.append(span)
            outstanding[(record.process, record.argument)] = span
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

            # Names on both ends make a mismatch visible. Unwinding to the matching name recovers
            # from a span whose end was lost, rather than mis-attributing everything after it.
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
    return trace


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
    # Stable: total descending, then the name, so that two runs order the same way and a diff of two
    # reports is a diff of the measurements.
    rows.sort(key=lambda row: (-row[3], row[0]))
    return rows


def summarise_processes(trace: Trace) -> list[tuple]:
    running: dict[int, int] = defaultdict(int)
    last: dict[int, tuple[int, int]] = {}

    for record in trace.records:
        if record.kind != KIND_SWITCH:
            continue

        previous = last.get(record.processor)

        # Not a truth test: the kernel is identity zero, so a processor that was running it since
        # timestamp zero is a (0, 0) that a truth test would throw away.
        if previous is not None:
            running[previous[0]] += record.timestamp - previous[1]

        last[record.processor] = (record.argument, record.timestamp)

    traced: dict[int, int] = defaultdict(int)
    for span in trace.spans:
        if (span.end is not None) and (span.depth == 0):
            traced[span.process] += span.duration

    processes = set(running) | set(traced)
    rows = [(trace.process_name(process), process, running[process], traced[process]) for process in processes]

    # Idle last whatever it accumulated. It is the absence of work, and ranking it by size buries
    # everything the reader came for under the one row that means nothing happened.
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


def tree_rows(trace: Trace, root: str, limit: int) -> list[tuple]:
    """Aggregates every instance of one span into a single shape.

    One instance is a sample and often a misleading one. What a reader wants from "where did the
    second go" is the shape the work has every time, so instances of the same name at the same place
    are added together and the count is reported beside the time.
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


def report(trace: Trace, top: int, root: str | None, depth: int) -> str:
    out: list[str] = []
    timed = [record.timestamp for record in trace.records]
    covered = (max(timed) - min(timed)) if timed else 0

    out.append("Trace")
    out.append(f"  interval   {microseconds(covered)}")
    out.append(f"  records    {len(trace.records)}")
    out.append(f"  spans      {len(trace.spans)}")
    out.append(f"  processes  {len(trace.names)}")

    # Anything that makes the trace incomplete is said here rather than left for a reader to infer
    # from a number that looks smaller than it should.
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
    out.append("  Times are the guest's own microseconds under QEMU's interpreter, so they are")
    out.append("  weighted by emulated instruction count. Use them to compare, not as absolutes.")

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
        # Both signs spelled out. An unsigned magnitude here read as an improvement whichever way
        # it went, which is the one mistake a comparison must not let a reader make.
        sign = "+" if delta > 0 else "-"
        out.append(
            f"  {microseconds(was):>11}  {microseconds(now):>11}  "
            f"{sign + microseconds(abs(delta)) if delta else '0 us':>12}  "
            f"{f'{was_count} -> {now_count}':>13}  {category_name(category):<6} {name}"
        )

    # Counters last, and by name rather than by size: this is where a benchmark's headline number
    # lands, and a run is judged on whether that one moved.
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


def to_chrome_json(trace: Trace) -> str:
    events: list[dict] = []

    for process, name in sorted(trace.names.items()):
        events.append({"ph": "M", "pid": process, "tid": 0, "name": "process_name", "args": {"name": name}})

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
        elif record.kind in (KIND_FLOW_OUT, KIND_FLOW_IN):
            events.append(
                {**common, "ph": "s" if record.kind == KIND_FLOW_OUT else "f", "id": record.argument, "bp": "e"}
            )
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

    return json.dumps({"traceEvents": events, "displayTimeUnit": "ms"}, indent=1)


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
    parser.add_argument("--output", help="write here rather than to standard output")
    arguments = parser.parse_args(argv)

    trace = read(arguments.log)

    if arguments.mode == "json":
        text = to_chrome_json(trace)
    elif arguments.mode == "compare":
        if not arguments.against:
            parser.error("compare needs --against")
        text = compare(trace, read(arguments.against), arguments.top)
    else:
        text = report(trace, arguments.top, arguments.tree, arguments.depth)

    if arguments.output:
        Path(arguments.output).write_text(text)
    else:
        sys.stdout.write(text)

    return 0


if __name__ == "__main__":
    sys.exit(main())
