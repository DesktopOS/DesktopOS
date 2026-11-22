#!/usr/bin/env python3
"""Test trace record decoding, incomplete/interleaved captures and report arithmetic."""

from __future__ import annotations

import base64
import importlib.util
import struct
import sys
import unittest
from collections import defaultdict
from pathlib import Path


def load(name: str):
    path = Path(__file__).with_name(name)
    identifier = name.removesuffix(".py").replace("-", "_")
    spec = importlib.util.spec_from_file_location(identifier, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)

    # Registered before it is executed, because a dataclass in the module being loaded looks itself
    # up in sys.modules while it is being defined.
    sys.modules[identifier] = module
    spec.loader.exec_module(module)
    return module


report = load("trace-report.py")

RECORD = struct.Struct("<QQQBBBBHH")


def encode_values(values):
    """Mirrors traceEncodeValues in trace_record.h: zigzag differences in LEB128."""
    out = bytearray()
    previous = 0
    for value in values:
        difference = (value - previous + (1 << 63)) % (1 << 64) - (1 << 63)
        previous = value
        zigzag = ((difference << 1) ^ (difference >> 63)) % (1 << 64)
        while True:
            group = zigzag & 0x7F
            zigzag >>= 7
            out.append(group | (0x80 if zigzag else 0))
            if not zigzag:
                break
    return bytes(out)


def encode(timestamp, thread, argument, kind, category=0, processor=0xFF, name="", values=()):
    raw = name.encode()
    data = encode_values(values)
    fixed = RECORD.pack(timestamp, thread, argument, kind, category, processor, len(raw), len(data), 0)
    span = (32 + len(raw) + len(data) + 7) & ~7
    return fixed + raw + data + bytes(span - 32 - len(raw) - len(data))


SAMPLE = 10


def sample(timestamp, process, thread, stack, processor=0):
    return encode(timestamp, thread, process, report.KIND_SAMPLE, SAMPLE, processor, values=stack)


def image(timestamp, process, label, start, limit, base):
    return encode(timestamp, 0, process, report.KIND_IMAGE, SAMPLE, 0, name=label, values=(start, limit, base))


def lines(process, thread, payload, block=768, start=0):
    """Cuts a payload into trace lines the way the guest does: whole records, never part of one.

    Mirrors blockEnd in library/base/trace.cpp. A test that split records where the guest does not
    would be checking a shape nothing produces.
    """
    out = []
    at = 0
    sequence = start

    while at < len(payload):
        end = at
        while end < len(payload):
            data = struct.unpack_from("<H", payload, end + 28)[0]
            span = (32 + payload[end + 27] + data + 7) & ~7
            if ((end - at) + span) > block:
                break

            end += span

        end = max(end, min(at + block, len(payload)))
        out.append(f"TRACE {process} {thread} {sequence} {base64.b64encode(payload[at:end]).decode()}")
        sequence += 1
        at = end

    if not out:
        out.append(f"TRACE {process} {thread} {start} ")

    return out


class DecodeTest(unittest.TestCase):
    def test_round_trip_of_one_record(self):
        payload = encode(1234, 7, 99, report.KIND_INSTANT, category=2, name="hello")
        trace = build("\n".join(lines(3, 7, payload)))

        self.assertEqual(len(trace.records), 1)
        record = trace.records[0]
        self.assertEqual(record.timestamp, 1234)
        self.assertEqual(record.thread, 7)
        self.assertEqual(record.argument, 99)
        self.assertEqual(record.category, 2)
        self.assertEqual(record.name, "hello")
        self.assertEqual(record.process, 3)

    def test_each_line_stands_alone(self):
        # A block is cut at a record boundary, so every line decodes by itself.
        payload = b"".join(encode(100 + index, 1, 0, report.KIND_INSTANT, name=f"name{index}") for index in range(20))
        trace = build("\n".join(lines(1, 1, payload, block=80)))
        self.assertEqual(len(trace.records), 20)
        self.assertEqual([record.name for record in trace.records], [f"name{index}" for index in range(20)])

    def test_a_lost_line_costs_only_its_own_records(self):
        # The reason blocks are cut at record boundaries. Joining a thread's lines and walking the
        # result turned every record after a gap into garbage.
        payload = b"".join(encode(index, 1, 0, report.KIND_INSTANT, name=f"n{index}") for index in range(10))
        emitted = lines(1, 1, payload, block=40)
        self.assertGreater(len(emitted), 4)
        del emitted[3]

        trace = build("\n".join(emitted))
        self.assertEqual(trace.lost_blocks, 1)
        self.assertEqual(trace.damaged_blocks, 0)
        self.assertEqual(len(trace.records), 9)

    def test_a_damaged_line_is_rejected_whole(self):
        # A truncated line can still decode as base64. A plausible record read out of the wreckage
        # is worse than a missing one.
        payload = b"".join(encode(index, 1, 0, report.KIND_INSTANT, name="x") for index in range(4))
        emitted = lines(1, 1, payload, block=40)
        emitted[0] = emitted[0][: emitted[0].rindex(" ") + 1] + base64.b64encode(payload[:37]).decode()

        trace = build("\n".join(emitted))
        self.assertEqual(trace.damaged_blocks, 1)

    def test_a_line_of_nonsense_is_rejected(self):
        trace = build("TRACE 1 1 0 " + base64.b64encode(b"\xff" * 64).decode())
        self.assertEqual(trace.damaged_blocks, 1)
        self.assertEqual(len(trace.records), 0)

    def test_lines_found_amid_other_console_output(self):
        payload = encode(5, 1, 0, report.KIND_INSTANT, name="found")
        text = "\n".join(
            [
                "INFO Vfs: mounted /Desktop",
                "some prefix noise " + lines(1, 1, payload)[0],
                "PANIC something else entirely",
            ]
        )
        trace = build(text)
        self.assertEqual([record.name for record in trace.records], ["found"])

    def test_a_lost_block_is_counted_and_the_rest_kept(self):
        payload = b"".join(encode(index, 1, 0, report.KIND_INSTANT, name="x") for index in range(1, 7))
        emitted = lines(1, 1, payload, block=40)
        self.assertGreater(len(emitted), 2)
        del emitted[1]

        trace = build("\n".join(emitted))
        self.assertEqual(trace.lost_blocks, 1)
        self.assertGreater(len(trace.records), 0)

    def test_two_threads_interleaved(self):
        first = encode(10, 1, 0, report.KIND_INSTANT, name="one")
        second = encode(20, 2, 0, report.KIND_INSTANT, name="two")
        text = "\n".join(lines(4, 1, first) + lines(4, 2, second))
        trace = build(text)
        self.assertEqual(sorted(record.name for record in trace.records), ["one", "two"])


class SpanTest(unittest.TestCase):
    def test_nesting_duration_and_self_time(self):
        payload = b"".join(
            [
                encode(0, 1, 0, report.KIND_BEGIN, name="outer"),
                encode(10, 1, 0, report.KIND_BEGIN, name="inner"),
                encode(40, 1, 0, report.KIND_END, name="inner"),
                encode(100, 1, 0, report.KIND_END, name="outer"),
            ]
        )
        trace = build("\n".join(lines(1, 1, payload)))

        outer = next(span for span in trace.spans if span.name == "outer")
        inner = next(span for span in trace.spans if span.name == "inner")
        self.assertEqual(outer.duration, 100)
        self.assertEqual(inner.duration, 30)
        self.assertEqual(outer.self_time, 70)
        self.assertEqual(outer.children, [inner])
        self.assertEqual(trace.unterminated, 0)

    def test_kernel_spans_pair_by_thread_across_processors(self):
        # The kernel writes a stream per processor, and a span that blocks can end on another one. Its records name the
        # thread, so two threads' overlapping spans each keep their own, not one nested in the other.
        first = b"".join(
            [
                encode(0, 5, 0, report.KIND_BEGIN, processor=0, name="fault"),
                encode(60, 6, 0, report.KIND_END, processor=0, name="fault"),
            ]
        )
        second = b"".join(
            [
                encode(10, 6, 0, report.KIND_BEGIN, processor=1, name="fault"),
                encode(50, 5, 0, report.KIND_END, processor=1, name="fault"),
            ]
        )
        trace = build("\n".join(lines(0, 0, first) + lines(0, 1, second)))
        durations = sorted((span.thread, span.duration, span.depth) for span in trace.spans)
        self.assertEqual(durations, [(5, 50, 0), (6, 50, 0)])
        self.assertEqual(trace.unmatched_ends, 0)

    def test_a_span_whose_end_was_lost_does_not_swallow_the_rest(self):
        # The end names its span, so an outer end can close an inner one that never arrived rather
        # than leaving every later span nested inside it.
        payload = b"".join(
            [
                encode(0, 1, 0, report.KIND_BEGIN, name="outer"),
                encode(10, 1, 0, report.KIND_BEGIN, name="lost"),
                encode(100, 1, 0, report.KIND_END, name="outer"),
                encode(200, 1, 0, report.KIND_BEGIN, name="after"),
                encode(300, 1, 0, report.KIND_END, name="after"),
            ]
        )
        trace = build("\n".join(lines(1, 1, payload)))

        after = next(span for span in trace.spans if span.name == "after")
        self.assertEqual(after.depth, 0)
        self.assertEqual(after.duration, 100)
        self.assertEqual(trace.unterminated, 1)

    def test_an_unterminated_span_is_counted(self):
        payload = encode(0, 1, 0, report.KIND_BEGIN, name="never")
        trace = build("\n".join(lines(1, 1, payload)))
        self.assertEqual(trace.unterminated, 1)


class AsyncSpanTest(unittest.TestCase):
    def test_two_overlapping_calls_do_not_close_each_other(self):
        # The reason asynchronous spans exist. Two round trips issued from one executor overlap
        # without containing each other, and a stack would close the wrong one.
        payload = b"".join(
            [
                encode(0, 1, 100, report.KIND_ASYNC_BEGIN, name="Directory.open"),
                encode(10, 1, 200, report.KIND_ASYNC_BEGIN, name="Directory.open"),
                encode(50, 1, 100, report.KIND_ASYNC_END, name="Directory.open"),
                encode(90, 1, 200, report.KIND_ASYNC_END, name="Directory.open"),
            ]
        )
        trace = build("\n".join(lines(1, 1, payload)))
        self.assertEqual(sorted(span.duration for span in trace.spans), [50, 80])
        self.assertEqual(trace.unmatched_ends, 0)
        self.assertEqual(trace.unfinished_async, 0)

    def test_a_call_counts_towards_the_phase_it_was_issued_in(self):
        payload = b"".join(
            [
                encode(0, 1, 0, report.KIND_BEGIN, name="walkToProgram"),
                encode(10, 1, 100, report.KIND_ASYNC_BEGIN, name="Directory.open"),
                encode(60, 1, 100, report.KIND_ASYNC_END, name="Directory.open"),
                encode(100, 1, 0, report.KIND_END, name="walkToProgram"),
            ]
        )
        trace = build("\n".join(lines(1, 1, payload)))
        walk = next(span for span in trace.spans if span.name == "walkToProgram")
        self.assertEqual([child.name for child in walk.children], ["Directory.open"])
        self.assertEqual(walk.self_time, 50)

    def test_a_call_outliving_its_phase_does_not_make_self_time_negative(self):
        payload = b"".join(
            [
                encode(0, 1, 0, report.KIND_BEGIN, name="phase"),
                encode(10, 1, 100, report.KIND_ASYNC_BEGIN, name="slow"),
                encode(20, 1, 0, report.KIND_END, name="phase"),
                encode(500, 1, 100, report.KIND_ASYNC_END, name="slow"),
            ]
        )
        trace = build("\n".join(lines(1, 1, payload)))
        phase = next(span for span in trace.spans if span.name == "phase")
        self.assertEqual(phase.duration, 20)
        self.assertEqual(phase.self_time, 0)

    def test_a_span_recorded_after_it_ended_has_no_parent(self):
        # input to photon, recorded at 50 from a moment at 2 inside "work".
        payload = b"".join(
            [
                encode(1, 1, 0, report.KIND_BEGIN, name="work"),
                encode(9, 1, 0, report.KIND_END, name="work"),
                encode(2, 1, 77, report.KIND_ASYNC_BEGIN, 8, name="input to photon", values=(50,)),
                encode(40, 1, 77, report.KIND_ASYNC_END, 8, name="input to photon"),
            ]
        )
        trace = build("\n".join(lines(1, 1, payload)))
        late = next(span for span in trace.spans if span.name == "input to photon")
        self.assertIn(late, trace.roots)
        self.assertEqual(late.duration, 38)
        work = next(span for span in trace.spans if span.name == "work")
        self.assertEqual(work.children, [])

    def test_a_call_that_never_came_back_is_reported(self):
        payload = encode(0, 1, 100, report.KIND_ASYNC_BEGIN, name="lost")
        trace = build("\n".join(lines(1, 1, payload)))
        self.assertEqual(trace.unfinished_async, 1)
        self.assertIn("1 calls never came back", report.report(trace, 25, None, 6))

    def test_an_enclosing_end_does_not_close_an_outstanding_call(self):
        # The stack unwind closes nested ordinary spans; an asynchronous one is not on the stack and
        # must survive it.
        payload = b"".join(
            [
                encode(0, 1, 0, report.KIND_BEGIN, name="outer"),
                encode(5, 1, 100, report.KIND_ASYNC_BEGIN, name="call"),
                encode(10, 1, 0, report.KIND_END, name="outer"),
                encode(80, 1, 100, report.KIND_ASYNC_END, name="call"),
            ]
        )
        trace = build("\n".join(lines(1, 1, payload)))
        call = next(span for span in trace.spans if span.name == "call")
        self.assertEqual(call.duration, 75)
        self.assertEqual(trace.unfinished_async, 0)


class ReportTest(unittest.TestCase):
    def sample(self):
        payload = b"".join(
            [
                encode(0, 1, 42, report.KIND_PROCESS, name="Loader"),
                encode(1, 1, 0, report.KIND_BEGIN, name="launch"),
                encode(2, 1, 0, report.KIND_BEGIN, name="libraries"),
                encode(52, 1, 0, report.KIND_END, name="libraries"),
                encode(53, 1, 0, report.KIND_BEGIN, name="relocate"),
                encode(73, 1, 0, report.KIND_END, name="relocate"),
                encode(101, 1, 0, report.KIND_END, name="launch"),
                encode(102, 1, 7, report.KIND_COUNTER, name="round trips"),
                encode(103, 1, 3, report.KIND_DROP, name="dropped"),
            ]
        )
        return build("\n".join(lines(42, 1, payload)))

    def test_report_names_the_gaps_and_ranks_by_total(self):
        text = report.report(self.sample(), top=25, root=None, depth=6)
        self.assertIn("3 records dropped", text)
        self.assertIn("Loader", text)
        self.assertIn("round trips", text)

        spans = text[text.index("Spans by total time") :]
        self.assertLess(spans.index("launch"), spans.index("libraries"))
        self.assertLess(spans.index("libraries"), spans.index("relocate"))

    def test_no_gaps_says_none(self):
        payload = encode(0, 1, 0, report.KIND_INSTANT, name="x")
        text = report.report(build("\n".join(lines(1, 1, payload))), 25, None, 6)
        self.assertIn("gaps       none", text)

    def test_tree_accounts_for_what_the_children_do_not_cover(self):
        text = report.report(self.sample(), top=25, root="launch", depth=6)
        self.assertIn("Inside launch", text)
        self.assertIn("(unaccounted)", text)
        # 100 total, 50 in libraries, 20 in relocate, so 30 is unexplained.
        inside = text[text.index("Inside launch") :]
        self.assertIn("30 us", inside)

    def test_tree_aggregates_repeated_instances(self):
        payload = b"".join(
            record
            for index in range(3)
            for record in [
                encode(index * 100, 1, 0, report.KIND_BEGIN, name="launch"),
                encode(index * 100 + 10, 1, 0, report.KIND_BEGIN, name="walk"),
                encode(index * 100 + 30, 1, 0, report.KIND_END, name="walk"),
                encode(index * 100 + 50, 1, 0, report.KIND_END, name="launch"),
            ]
        )
        text = report.report(build("\n".join(lines(1, 1, payload))), 25, "launch", 6)
        inside = text[text.index("Inside launch") :]
        # Three instances of each, 150 microseconds of launch and 60 of walk.
        self.assertIn("150 us", inside)
        self.assertIn("60 us", inside)
        self.assertIn("3", inside)

    def test_processes_report_on_cpu_time_from_switches(self):
        payload = b"".join(
            [
                encode(0, 1, 11, report.KIND_PROCESS, name="First"),
                encode(0, 5, 11, report.KIND_SWITCH, processor=0),
                encode(100, 6, 22, report.KIND_SWITCH, processor=0),
                encode(150, 7, 11, report.KIND_SWITCH, processor=0),
            ]
        )
        trace = build("\n".join(lines(11, 1, payload)))
        rows = {row[1]: row[2] for row in report.summarise_processes(trace)}
        self.assertEqual(rows[11], 100)
        self.assertEqual(rows[22], 50)

    def test_idle_is_named_and_ranked_last(self):
        # The scheduler names an idle processor with a sentinel rather than a process. It is the
        # absence of work, so ranking it with the processes would bury everything a reader came for.
        payload = b"".join(
            [
                encode(0, 1, 77, report.KIND_PROCESS, name="Busy"),
                encode(0, 5, report.IDLE_PROCESSOR, report.KIND_SWITCH, processor=0),
                encode(900, 6, 77, report.KIND_SWITCH, processor=0),
                encode(1000, 7, report.IDLE_PROCESSOR, report.KIND_SWITCH, processor=0),
            ]
        )
        trace = build("\n".join(lines(77, 1, payload)))
        rows = report.summarise_processes(trace)
        self.assertEqual(rows[0][0], "Busy")
        self.assertEqual(rows[-1][0], "(idle)")

        text = report.report(trace, 25, None, 6)
        self.assertIn("(idle)", text)
        self.assertNotIn(str(report.IDLE_PROCESSOR), text)

    def test_a_name_applies_to_switches_that_came_before_it(self):
        # The kernel names processes when it flushes, which is after the switches that referred to
        # them, so a name has to apply to the whole trace rather than only to what follows it.
        payload = b"".join(
            [
                encode(0, 5, 88, report.KIND_SWITCH, processor=0),
                encode(500, 6, 99, report.KIND_SWITCH, processor=0),
                encode(600, 1, 88, report.KIND_PROCESS, name="Late"),
            ]
        )
        trace = build("\n".join(lines(0, 0, payload)))
        self.assertEqual(trace.process_name(88), "Late")
        self.assertEqual(report.summarise_processes(trace)[0][0], "Late")

    def test_compare_signs_both_directions(self):
        def one(name, duration):
            payload = b"".join(
                [
                    encode(0, 1, 0, report.KIND_BEGIN, name=name),
                    encode(duration, 1, 0, report.KIND_END, name=name),
                ]
            )
            return build("\n".join(lines(1, 1, payload)))

        faster = report.compare(one("work", 100), one("work", 40), top=25)
        self.assertIn("-60 us", faster)

        slower = report.compare(one("work", 40), one("work", 100), top=25)
        self.assertIn("+60 us", slower)

    def test_compare_carries_the_headline_counter(self):
        # A benchmark's number is a counter, and a run is judged on whether that one moved.
        def one(value):
            return build("\n".join(lines(1, 1, encode(0, 1, value, report.KIND_COUNTER, name="launchMedian"))))

        text = report.compare(one(56000), one(41000), top=25)
        self.assertIn("Counters (last value)", text)
        self.assertIn("launchMedian", text)
        self.assertIn("-15000", text)


class SampleTest(unittest.TestCase):
    """Samples and the images that name them, without a build: frames are named by object and offset."""

    LIBRARY = 0x7000_0000_0000
    KERNEL = 0xFFFF_0000_0010_0000

    def trace(self):
        payload = b"".join(
            [
                encode(0, 1, 5, report.KIND_PROCESS, name="Worker"),
                image(1, 5, "libwork.so", self.LIBRARY, self.LIBRARY + 0x10000, self.LIBRARY),
                encode(10, 9, 0, report.KIND_BEGIN, name="busy"),
                sample(20, 5, 9, (self.LIBRARY + 0x100, self.LIBRARY + 0x2001)),
                sample(21, 5, 9, (self.LIBRARY + 0x100, self.LIBRARY + 0x2001)),
                encode(30, 9, 0, report.KIND_END, name="busy"),
                sample(40, 5, 9, (self.KERNEL + 0x40, self.KERNEL + 0x81, self.LIBRARY + 0x3001)),
            ]
        )
        return build("\n".join(lines(5, 9, payload)))

    def test_values_round_trip_across_the_halves(self):
        stack = (self.KERNEL + 4, self.KERNEL, self.LIBRARY + 0x10, 0x1000, 2**64 - 1)
        self.assertEqual(report.decode_values(encode_values(stack)), stack)

    def test_samples_and_images_decode(self):
        trace = self.trace()
        self.assertEqual(len(trace.samples), 3)
        self.assertEqual(trace.samples[0].process, 5)
        self.assertEqual(trace.samples[0].thread, 9)
        self.assertEqual(trace.samples[2].stack, (self.KERNEL + 0x40, self.KERNEL + 0x81, self.LIBRARY + 0x3001))
        self.assertEqual(len(trace.images), 1)
        self.assertEqual(trace.images[0].label, "libwork.so")

    def test_malformed_values_reject_the_block(self):
        # A value whose last byte still says another follows.
        raw = RECORD.pack(5, 1, 1, report.KIND_SAMPLE, SAMPLE, 0, 0, 2, 0) + b"\x81\x81" + bytes(6)
        trace = build("\n".join(lines(1, 1, raw)))
        self.assertEqual(trace.damaged_blocks, 1)
        self.assertEqual(trace.samples, [])

    def test_folded_stacks_put_the_root_first_and_mark_the_kernel(self):
        trace = self.trace()
        text = report.folded(trace, report.Symbols(trace, None, None), trace.samples)
        self.assertIn("Worker;libwork.so+0x2001;libwork.so+0x100 2\n", text)
        self.assertIn("Worker;libwork.so+0x3001;0xffff000000100081_[k];0xffff000000100040_[k] 1\n", text)

    def test_a_named_thread_labels_its_samples(self):
        import json

        payload = b"".join(
            [
                encode(0, 1, 5, report.KIND_PROCESS, name="Worker"),
                encode(0, 9, 5, report.KIND_THREAD, name="Decoder"),
                image(1, 5, "libwork.so", self.LIBRARY, self.LIBRARY + 0x10000, self.LIBRARY),
                sample(20, 5, 9, (self.LIBRARY + 0x100,)),
                sample(21, 5, 10, (self.LIBRARY + 0x100,)),
            ]
        )
        trace = build("\n".join(lines(5, 9, payload)))
        self.assertEqual(trace.thread_label(9), "thread 9 (Decoder)")
        self.assertEqual(trace.thread_label(10), "thread 10")

        # Only a named thread adds a level under its process.
        text = report.folded(trace, report.Symbols(trace, None, None), trace.samples)
        self.assertIn("Worker;Decoder;libwork.so+0x100 1\n", text)
        self.assertIn("Worker;libwork.so+0x100 1\n", text)

        text = report.report(trace, 25, None, 6)
        self.assertIn("Samples by thread", text)
        self.assertIn("Worker: Decoder", text)

        names = [
            event["args"]["name"]
            for event in json.loads(report.to_chrome_json(trace))["traceEvents"]
            if event.get("name") == "thread_name" and event["tid"] == 9 and event["pid"] == 5
        ]
        self.assertEqual(names, ["Decoder"])

    def test_a_label_names_its_file(self):
        # An object built elsewhere, such as a port's program, is named by its label rather than found in a build.
        trace = self.trace()
        symbols = report.Symbols(trace, ["libwork.so=/elsewhere/libwork-unstripped"], None)
        self.assertEqual(symbols.find("libwork.so"), "/elsewhere/libwork-unstripped")
        self.assertEqual(symbols.find("/System/libwork.so"), "/elsewhere/libwork-unstripped")
        self.assertIsNone(symbols.find("other.so"))

    def test_within_keeps_samples_inside_the_span(self):
        trace = self.trace()
        inside = report.within(trace, "busy")
        self.assertEqual([sample.timestamp for sample in inside], [20, 21])

    def test_within_finds_samples_inside_a_kernel_span_of_their_thread(self):
        # A kernel span names its thread but not the thread's process.
        kernel = b"".join(
            [
                encode(15, 9, 0, report.KIND_BEGIN, processor=0, name="fault"),
                encode(25, 9, 0, report.KIND_END, processor=0, name="fault"),
            ]
        )
        trace = self.trace()
        records = sorted(trace.records + build("\n".join(lines(0, 0, kernel))).records, key=lambda r: r.timestamp)
        trace = report.build(records, 0, 0)
        self.assertEqual([sample.timestamp for sample in report.within(trace, "fault")], [20, 21])

    def test_the_image_recorded_last_before_a_sample_names_it(self):
        payload = b"".join(
            [
                image(1, 5, "old.so", self.LIBRARY, self.LIBRARY + 0x1000, self.LIBRARY),
                sample(2, 5, 9, (self.LIBRARY + 0x10,)),
                image(3, 5, "new.so", self.LIBRARY, self.LIBRARY + 0x1000, self.LIBRARY),
                sample(4, 5, 9, (self.LIBRARY + 0x10,)),
            ]
        )
        trace = build("\n".join(lines(5, 9, payload)))
        symbols = report.Symbols(trace, None, None)
        self.assertEqual([symbols.frames(each)[0].module for each in trace.samples], ["old.so", "new.so"])

    def test_another_process_names_a_shared_file(self):
        # Each file sits at one base in every process, so an image recorded by any process names the address.
        payload = b"".join(
            [
                image(1, 5, "shared.so", self.LIBRARY, self.LIBRARY + 0x1000, self.LIBRARY),
                sample(2, 6, 9, (self.LIBRARY + 0x10,)),
            ]
        )
        trace = build("\n".join(lines(6, 9, payload)))
        self.assertEqual(report.Symbols(trace, None, None).frames(trace.samples[0])[0].module, "shared.so")

    def test_report_ranks_functions_by_samples(self):
        text = report.report(self.trace(), 25, None, 6)
        self.assertIn("samples    3", text)
        self.assertIn("Samples by process", text)
        functions = text[text.index("Functions by samples") :]
        self.assertLess(functions.index("libwork.so+0x100"), functions.index("0xffff000000100040  [kernel]"))

    def test_profile_events_share_nodes_between_samples(self):
        import json

        document = json.loads(report.to_chrome_json(self.trace()))
        profiles = [event for event in document["traceEvents"] if event["ph"] == "P"]
        self.assertEqual([event["name"] for event in profiles], ["Profile", "ProfileChunk"])
        self.assertEqual(profiles[0]["args"]["data"]["startTime"], 20)

        chunk = profiles[1]["args"]["data"]
        nodes = {node["id"]: node for node in chunk["cpuProfile"]["nodes"]}
        self.assertEqual(chunk["timeDeltas"], [0, 1, 19])
        self.assertEqual(len(chunk["cpuProfile"]["samples"]), 3)

        # The first two samples have the same stack, so the same leaf; its parent is the caller.
        first, second, third = chunk["cpuProfile"]["samples"]
        self.assertEqual(first, second)
        self.assertNotEqual(first, third)
        self.assertEqual(nodes[first]["callFrame"]["functionName"], "libwork.so+0x100")
        self.assertEqual(nodes[nodes[first]["parent"]]["callFrame"]["functionName"], "libwork.so+0x2001")
        self.assertNotIn("parent", nodes[nodes[first]["parent"]])


class JsonTest(unittest.TestCase):
    def test_spans_become_begin_and_end_events(self):
        import json

        payload = b"".join(
            [
                encode(0, 1, 9, report.KIND_PROCESS, name="Thing"),
                encode(1, 1, 0, report.KIND_BEGIN, category=1, name="work"),
                encode(5, 1, 0, report.KIND_END, category=1, name="work"),
            ]
        )
        document = json.loads(report.to_chrome_json(build("\n".join(lines(9, 1, payload)))))
        phases = [event["ph"] for event in document["traceEvents"]]
        self.assertIn("M", phases)
        self.assertIn("B", phases)
        self.assertIn("E", phases)
        begin = next(event for event in document["traceEvents"] if event["ph"] == "B")
        self.assertEqual(begin["cat"], "loader")
        self.assertEqual(begin["pid"], 9)


RPC = 2


def relayed_text():
    """One flow through three processes: 1 calls Directory.open on 2, which calls Block.read on 3 to answer it."""
    flow = (1 << 40) | 5
    caller = b"".join(
        [
            encode(0, 1, 1, report.KIND_PROCESS, name="Terminal"),
            encode(10, 1, 50, report.KIND_ASYNC_BEGIN, RPC, name="Directory.open"),
            encode(10, 1, flow, report.KIND_FLOW_OUT, RPC, name="Directory.open", values=(3, 50)),
            encode(90, 1, 50, report.KIND_ASYNC_END, RPC, name="Directory.open"),
        ]
    )
    relay = b"".join(
        [
            encode(0, 2, 2, report.KIND_PROCESS, name="desktopfs"),
            encode(20, 2, flow, report.KIND_FLOW_IN, RPC, name="Directory.open", values=(3,)),
            encode(25, 2, 60, report.KIND_ASYNC_BEGIN, RPC, name="Block.read"),
            encode(25, 2, flow, report.KIND_FLOW_OUT, RPC, name="Block.read", values=(9, 60)),
            encode(70, 2, 60, report.KIND_ASYNC_END, RPC, name="Block.read"),
            encode(80, 2, flow, report.KIND_FLOW_OUT, RPC, name="Directory.open", values=(3,)),
        ]
    )
    device = b"".join(
        [
            encode(0, 3, 3, report.KIND_PROCESS, name="VirtioBlock"),
            encode(30, 3, flow, report.KIND_FLOW_IN, RPC, name="Block.read", values=(9,)),
            encode(60, 3, flow, report.KIND_FLOW_OUT, RPC, name="Block.read", values=(9,)),
        ]
    )
    return "\n".join(lines(1, 1, caller) + lines(2, 2, relay) + lines(3, 3, device)), flow


def relayed():
    text, flow = relayed_text()
    return build(text), flow


class FlowTest(unittest.TestCase):
    def test_calls_are_paired_across_processes(self):
        trace, flow = relayed()
        calls = {call.name: call for call in trace.calls}
        self.assertEqual(sorted(calls), ["Block.read", "Directory.open"])

        opened = calls["Directory.open"]
        self.assertEqual(opened.flow, flow)
        self.assertEqual(opened.transaction, 3)
        self.assertEqual((opened.caller.process, opened.caller.start, opened.caller.end), (1, 10, 90))
        self.assertEqual((opened.arrived.process, opened.arrived.timestamp), (2, 20))
        self.assertEqual((opened.answered.process, opened.answered.timestamp), (2, 80))

        read = calls["Block.read"]
        self.assertEqual((read.caller.process, read.arrived.process, read.answered.timestamp), (2, 3, 60))
        self.assertEqual(trace.hops, [])

    def test_a_hand_written_call_takes_the_methods_name(self):
        # The caller names it "rpc call"; the service knows it as TestService.echo.
        payload = b"".join(
            [
                encode(1, 1, 4, report.KIND_ASYNC_BEGIN, RPC, name="rpc call"),
                encode(1, 1, 3, report.KIND_FLOW_OUT, RPC, name="rpc call", values=(5, 4)),
                encode(2, 1, 3, report.KIND_FLOW_IN, RPC, name="TestService.echo", values=(5,)),
                encode(3, 1, 3, report.KIND_FLOW_OUT, RPC, name="TestService.echo", values=(5,)),
                encode(4, 1, 4, report.KIND_ASYNC_END, RPC, name="rpc call"),
            ]
        )
        trace = build("\n".join(lines(4, 1, payload)))
        self.assertEqual(trace.hops, [])
        self.assertEqual(len(trace.calls), 1)
        call = trace.calls[0]
        self.assertEqual(call.name, "TestService.echo")
        self.assertEqual((call.arrived.timestamp, call.answered.timestamp, call.caller.end), (2, 3, 4))

    def test_a_hop_pairs_with_its_arrival(self):
        payload = b"".join(
            [
                encode(1, 1, 77, report.KIND_FLOW_OUT, name="note", values=(1,)),
                encode(2, 1, 77, report.KIND_FLOW_IN, name="note", values=(1,)),
            ]
        )
        trace = build("\n".join(lines(4, 1, payload)))
        self.assertEqual(trace.calls, [])
        self.assertEqual(len(trace.hops), 1)
        self.assertEqual((trace.hops[0].left.timestamp, trace.hops[0].arrived.timestamp), (1, 2))

    def test_json_draws_an_arrow_for_each_message(self):
        import json

        trace, _ = relayed()
        document = json.loads(report.to_chrome_json(trace))
        events = [event for event in document["traceEvents"] if event.get("cat") == "flow"]

        # A call and an answer for each of two calls, with an end at each side.
        self.assertEqual(len(events), 8)
        ends = defaultdict(list)
        for event in events:
            ends[event["bind_id"]].append(event)
        self.assertEqual(len(ends), 4)
        for pair in ends.values():
            self.assertTrue(pair[0]["flow_out"])
            self.assertTrue(pair[1]["flow_in"])
            self.assertLessEqual(pair[0]["ts"], pair[1]["ts"])


SCHED = 3


def switch(timestamp, processor, thread, process, waker=None, delay=0, signalled=0, source=0):
    """A kernel switch record: `processor` starts running `thread`, woken by `waker` `delay` microseconds ago, or by
    the handler at `source` for a waker of zero."""
    values = () if waker is None else ((waker, delay, signalled) + ((source,) if source else ()))
    return encode(timestamp, thread, process, report.KIND_SWITCH, SCHED, processor, values=values)


def scheduled():
    """relayed(), with the scheduler's records: the Terminal blocks on desktopfs, which blocks on the block driver,
    which waits for its device's interrupt."""
    trace_text, flow = relayed_text()
    idle = report.IDLE_PROCESSOR
    kernel = b"".join(
        [
            switch(5, 0, 1, 1),
            switch(12, 0, 100, idle),
            switch(85, 0, 1, 1, waker=2, delay=4),
            switch(95, 0, 100, idle),
            switch(14, 1, 2, 2, waker=1, delay=3),
            switch(27, 1, 101, idle),
            switch(64, 1, 2, 2, waker=3, delay=2),
            switch(83, 1, 101, idle),
            switch(29, 2, 3, 3, waker=2, delay=2),
            switch(35, 2, 102, idle),
            switch(58, 2, 3, 3, waker=0, delay=3, signalled=4, source=0xFFFF000000123450),
            switch(65, 2, 102, idle),
        ]
    )
    return build(trace_text + "\n" + "\n".join(lines(0, 0, kernel))), flow


class CriticalPathTest(unittest.TestCase):
    def test_the_path_follows_wakes_across_processes(self):
        trace, flow = scheduled()
        root = next(span for span in trace.spans if span.name == "Directory.open")
        self.assertEqual(report.flows_of(trace, root), {flow})

        timelines = report.Timelines(trace)
        labels = report.Labels(trace, {flow})
        path = report.critical_path(timelines, labels, root.thread, root.start, root.end)

        # Every moment of the call is accounted for once.
        self.assertEqual(sum(segment.end - segment.start for segment in path), root.duration)
        ordered = report.merged(path)
        self.assertEqual(ordered[0].start, root.start)
        self.assertEqual(ordered[-1].end, root.end)
        for before, after in zip(ordered, ordered[1:]):
            self.assertEqual(before.end, after.start)

        interrupt = [segment for segment in path if segment.state == "interrupt"]
        self.assertEqual(
            [(segment.start, segment.end, segment.label, segment.source) for segment in interrupt],
            [(35, 55, "a port", 0xFFFF000000123450)],
        )

        serving = {(segment.thread, segment.label) for segment in path if segment.state == "running"}
        self.assertIn((2, "serving Directory.open"), serving)
        self.assertIn((3, "serving Block.read"), serving)

        # The wait for a processor after each wake is its own.
        ready = sorted((segment.thread, segment.start, segment.end) for segment in path if segment.state == "ready")
        self.assertIn((1, 81, 85), ready)
        self.assertIn((3, 55, 58), ready)

    def test_the_report_names_the_round_trips_and_the_interrupt(self):
        trace, _ = scheduled()
        text = "\n".join(report.critical_report(trace, "Directory.open", 25))
        self.assertIn("Critical path of Directory.open: the slowest of 1", text)
        self.assertIn("Directory.open  Terminal -> desktopfs", text)
        self.assertIn("  Block.read  desktopfs -> VirtioBlock", text)
        self.assertIn("the handler at 0xffff000000123450, signalling a port", text)

    def test_only_instances_the_scheduling_records_cover_are_explained(self):
        trace_text, _ = relayed_text()
        idle = report.IDLE_PROCESSOR
        kernel = b"".join([switch(5, 0, 1, 1), switch(95, 0, 100, idle)])

        # A longer call after the kernel's last record, as a service makes while the machine stops.
        late = b"".join(
            [
                encode(200, 1, 70, report.KIND_ASYNC_BEGIN, RPC, name="Directory.open"),
                encode(900, 1, 70, report.KIND_ASYNC_END, RPC, name="Directory.open"),
            ]
        )
        trace = build("\n".join([trace_text, *lines(0, 0, kernel), *lines(1, 1, late, start=5)]))
        text = "\n".join(report.critical_report(trace, "Directory.open", 25))
        self.assertIn("the slowest of 1, 80 us", text)
        self.assertIn("1 more fall outside the scheduling records", text)

    def test_without_scheduling_records_it_says_so(self):
        trace, _ = relayed()
        text = "\n".join(report.critical_report(trace, "Directory.open", 25))
        self.assertIn("trace sched as well", text)
        self.assertIn("Block.read", text)


def build(text: str):
    blocks, lost = report.decode_blocks(text)
    records, damaged = report.decode_records(blocks)
    return report.build(records, lost, damaged)


if __name__ == "__main__":
    unittest.main()
