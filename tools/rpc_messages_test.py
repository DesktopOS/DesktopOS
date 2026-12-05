#!/usr/bin/env python3
"""Test decoding traced RPC messages: the schema description capnpc-desktop.py writes, the wire decoder against
messages pycapnp builds, payloads cut short, withheld secrets, handles, and pairing and nesting round trips.

Needs pycapnp and the capnp compiler, as capnpc-desktop.py does: run with the build's rpc_python and --capnp."""

from __future__ import annotations

import argparse
import base64
import importlib.util
import struct
import sys
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))

import rpc_messages  # noqa: E402

SCHEMA = TOOLS / "testdata" / "rpcmessages.capnp"
IMPORTS = [str(ROOT / "user-include")]
CAPNP = "capnp"


def load(name: str):
    path = TOOLS / name
    identifier = name.removesuffix(".py").replace("-", "_")
    spec = importlib.util.spec_from_file_location(identifier, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[identifier] = module
    spec.loader.exec_module(module)
    return module


generator = load("capnpc-desktop.py")
report = load("trace-report.py")

import capnp  # noqa: E402

capnp.remove_import_hook()
compiled = capnp.load(str(SCHEMA), imports=IMPORTS)

CHANNEL = 2
PAGESET = 3


def describe() -> dict:
    module = generator.load_schema_module()
    with generator.request_for(module, CAPNP, IMPORTS, [str(SCHEMA)]) as request:
        return generator.describe(request)


def framed(builder) -> bytes:
    """A built message as the guest sends it: Cap'n Proto's stream framing, as rpc::assemble writes it."""
    segments = builder.get_segments_for_output()
    table = struct.pack("<I", len(segments) - 1) + b"".join(struct.pack("<I", len(s) // 8) for s in segments)
    if len(table) % 8:
        table += bytes(8 - len(table) % 8)
    return table + b"".join(bytes(s) for s in segments)


def record(
    payload: bytes,
    *,
    ordinal: int,
    kind: int = rpc_messages.KIND_CALL,
    read: bool = False,
    channel: int = 100,
    peer: int = 101,
    txid: int = 1,
    flow: int = (1 << 63) | (7 << 40) | 1,
    handles: list[tuple[int, int, int]] = (),
    handle_count: int | None = None,
    flags: int = 0,
    status: int = 0,
    traced: bool = True,
    withheld: bool = False,
    limit: int | None = None,
    write_status: int = 0,
) -> bytes:
    """A kMessage record's data, as Note in library/base-rpc/message.cpp writes it."""
    interface = compiled.Sample.schema.node.id
    handles = list(handles)
    capture = rpc_messages.CAPTURE.pack(
        channel,
        peer,
        len(payload),
        write_status,
        1 if read else 0,
        (rpc_messages.WITHHELD if withheld else 0) | (rpc_messages.TRACED if traced else 0),
        len(handles) if handle_count is None else handle_count,
        len(handles),
        0,
    )
    header = rpc_messages.HEADER.pack(txid, rpc_messages.MAGIC, interface, flow, ordinal, kind, flags, status)
    described = b"".join(rpc_messages.HANDLE.pack(*handle) for handle in handles)
    kept = b"" if withheld else payload[: limit if limit is not None else len(payload)]
    return capture + header + described + kept


def message(data: bytes, timestamp: int = 0, process: int = 7, thread: int = 70) -> rpc_messages.Message:
    found = rpc_messages.parse(timestamp, process, thread, data)
    assert found is not None
    return found


def open_params():
    builder = capnp._MallocMessageBuilder()
    params = builder.init_root(compiled.Sample.schema.methods["open"].param_type)
    params.path = "Home/Documents"
    params.options.count = 3
    params.options.ratio = 0.25
    params.options.verbose = False
    params.options.shade = "light"
    params.options.position.x = -2
    params.options.position.y = 9
    small = params.options.init("small", 3)
    for index, value in enumerate((1, 2, 250)):
        small[index] = value
    return builder


def open_results(entries: int = 2, blob: bytes = b"\x01\x02\xff"):
    builder = capnp._MallocMessageBuilder()
    results = builder.init_root(compiled.Sample.schema.methods["open"].result_type)
    results.directory = 0xFFFFFFFF
    listed = results.init("entries", entries)
    for index in range(entries):
        listed[index].name = f"entry{index}"
        listed[index].size = 4096 * index
        if index % 2:
            listed[index].kind.directory = "dark"
        else:
            listed[index].kind.file = None
    results.blob = blob
    return builder


class Decoding(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.schemas = rpc_messages.Schemas(describe())
        cls.decoder = rpc_messages.Decoder(cls.schemas)
        _, method = cls.schemas.method(compiled.Sample.schema.node.id, 0)
        cls.params = int(method["params"], 16)
        cls.results = int(method["results"], 16)

    def test_description_names_methods(self):
        interface = compiled.Sample.schema.node.id
        self.assertEqual(self.schemas.method(interface, 0)[0], "Sample.open")
        self.assertEqual(self.schemas.method(interface, 3)[1]["oneWay"], True)
        self.assertEqual(self.schemas.method(interface, 2)[1]["secret"], True)
        self.assertEqual(self.schemas.method(interface, 9)[0], "Sample.@9")
        self.assertEqual(self.schemas.method(0x1234, 1)[0], "0x1234.@1")

    def test_scalars_defaults_groups_and_lists(self):
        found = message(record(framed(open_params()), ordinal=0))
        self.assertEqual(
            self.decoder.render(found, self.params, []),
            '(path = "Home/Documents", options = (count = 3, ratio = 0.25, verbose = false, shade = light, '
            "position = (x = -2, y = 9), small = [1, 2, 250]), flags = 7)",
        )

    def test_unset_fields_read_as_their_defaults(self):
        builder = capnp._MallocMessageBuilder()
        params = builder.init_root(compiled.Sample.schema.methods["open"].param_type)
        params.init("options")
        found = message(record(framed(builder), ordinal=0))
        self.assertEqual(
            self.decoder.render(found, self.params, []),
            "(path = null, options = (count = -5, ratio = 1.5, verbose = true, shade = dark, "
            "position = (x = 0, y = 0), small = null), flags = 7)",
        )

    def test_unions_struct_lists_data_and_handles(self):
        found = message(
            record(framed(open_results()), ordinal=0, kind=rpc_messages.KIND_REPLY, handles=[(4410, CHANNEL, 0)])
        )
        queue = list(found.handles)
        self.assertEqual(
            self.decoder.render(found, self.results, queue),
            '(directory = channel #4410, entries = [(name = "entry0", size = 0, kind = (file = void)), '
            '(name = "entry1", size = 4096, kind = (directory = dark))], blob = <0102ff>)',
        )
        self.assertEqual(queue, [])

    def test_long_values_are_shortened(self):
        found = message(
            record(framed(open_results(entries=12, blob=bytes(range(40)))), ordinal=0, kind=rpc_messages.KIND_REPLY)
        )
        text = self.decoder.render(found, self.results, [])
        self.assertIn("… 4 more]", text)
        self.assertIn("<000102030405060708090a0b0c0d0e0f… 40 bytes>", text)
        self.assertIn("directory = <handle>", text)

    def test_handle_lists_take_handles_in_order(self):
        builder = capnp._MallocMessageBuilder()
        params = builder.init_root(compiled.Sample.schema.methods["share"].param_type)
        pages = params.init("pages", 3)
        pages[0] = 0xFFFFFFFF
        pages[1] = 0
        pages[2] = 0xFFFFFFFF
        params.note = "two"
        found = message(record(framed(builder), ordinal=1, handles=[(11, PAGESET, 0), (12, PAGESET, 0)]))
        _, method = self.schemas.method(found.interface, 1)
        self.assertEqual(
            self.decoder.render(found, int(method["params"], 16), list(found.handles)),
            '(pages = [pageset #11, none, pageset #12], note = "two")',
        )

    def test_a_cut_payload_shows_what_arrived(self):
        payload = framed(open_results(entries=6))
        whole = self.decoder.render(message(record(payload, ordinal=0, kind=rpc_messages.KIND_REPLY)), self.results, [])
        for limit in range(0, len(payload), 8):
            found = message(record(payload, ordinal=0, kind=rpc_messages.KIND_REPLY, limit=limit))
            text = self.decoder.render(found, self.results, [])
            self.assertTrue(text.startswith("("), text)
            self.assertNotIn("malformed", text)
            if limit < len(payload):
                self.assertIn("…", text)

        found = message(record(payload, ordinal=0, kind=rpc_messages.KIND_REPLY, limit=len(payload) - 40))
        cut = self.decoder.render(found, self.results, [])
        self.assertTrue(cut.startswith(whole[:40]), cut)

    def test_a_cut_text_keeps_its_prefix(self):
        builder = capnp._MallocMessageBuilder()
        params = builder.init_root(compiled.Sample.schema.methods["log"].param_type)
        params.line = "x" * 300
        payload = framed(builder)
        found = message(record(payload, ordinal=3, kind=rpc_messages.KIND_ONE_WAY, txid=0, limit=60))
        _, method = self.schemas.method(found.interface, 3)
        self.assertEqual(self.decoder.render(found, int(method["params"], 16), []), '(line = "' + "x" * 36 + '"…)')

    def test_secrets_are_withheld(self):
        found = message(record(b"", ordinal=2, withheld=True))
        self.assertEqual(self.decoder.render(found, self.params, []), "<secret>")

    def test_malformed_payloads_do_not_raise(self):
        for payload in (b"\xff" * 16, struct.pack("<II", 0, 1) + struct.pack("<Q", 0x7FFFFFFC), b"\x00" * 3):
            found = message(record(payload, ordinal=0))
            self.assertIsInstance(self.decoder.render(found, self.params, []), str)


class Pairing(unittest.TestCase):
    """A subject calls a service, which makes a call of its own to answer, over two channels."""

    @classmethod
    def setUpClass(cls):
        cls.schemas = rpc_messages.Schemas(describe())

    def exchange_records(self):
        params = framed(open_params())
        results = framed(open_results(entries=1))
        flow = (1 << 63) | (7 << 40) | 1
        subject, service, store = 7, 8, 9
        return [
            # The subject's call on channel 100, whose peer 101 the service reads.
            message(record(params, ordinal=0, channel=100, peer=101, txid=5, flow=flow), 1000, subject),
            message(
                record(params, ordinal=0, channel=101, peer=100, txid=5, flow=flow, read=True, traced=False),
                1010,
                service,
            ),
            # The service's own call, on channel 200 to the store at 201.
            message(record(params, ordinal=0, channel=200, peer=201, txid=1, flow=flow, traced=False), 1020, service),
            message(
                record(params, ordinal=0, channel=201, peer=200, txid=1, flow=flow, read=True, traced=False),
                1025,
                store,
            ),
            message(
                record(
                    b"",
                    ordinal=0,
                    channel=201,
                    peer=200,
                    txid=1,
                    flow=flow,
                    kind=rpc_messages.KIND_REPLY,
                    flags=rpc_messages.FLAG_ERROR,
                    status=2,
                    traced=False,
                ),
                1040,
                store,
            ),
            message(
                record(
                    b"",
                    ordinal=0,
                    channel=200,
                    peer=201,
                    txid=1,
                    flow=flow,
                    kind=rpc_messages.KIND_REPLY,
                    flags=rpc_messages.FLAG_ERROR,
                    status=2,
                    read=True,
                    traced=False,
                ),
                1050,
                service,
            ),
            # The service's answer, and the subject reading it. It is written before the subject reads it, but
            # its record may carry a later time than the read's.
            message(
                record(
                    results,
                    ordinal=0,
                    channel=101,
                    peer=100,
                    txid=5,
                    flow=flow,
                    kind=rpc_messages.KIND_REPLY,
                    handles=[(4410, CHANNEL, 0)],
                    traced=False,
                ),
                1060,
                service,
            ),
            message(
                record(
                    results,
                    ordinal=0,
                    channel=100,
                    peer=101,
                    txid=5,
                    flow=flow,
                    kind=rpc_messages.KIND_REPLY,
                    handles=[(4411, CHANNEL, 0)],
                    read=True,
                ),
                1058,
                subject,
            ),
            # A one-way message the subject sends, which nobody else recorded.
            message(
                record(
                    framed(self.log_line()),
                    ordinal=3,
                    kind=rpc_messages.KIND_ONE_WAY,
                    txid=0,
                    channel=100,
                    peer=101,
                    flow=flow,
                ),
                1100,
                subject,
            ),
        ]

    @staticmethod
    def log_line():
        builder = capnp._MallocMessageBuilder()
        builder.init_root(compiled.Sample.schema.methods["log"].param_type).line = "done"
        return builder

    def test_round_trips_pair_and_nest(self):
        exchanges = rpc_messages.pair(self.exchange_records())
        self.assertEqual(len(exchanges), 3)
        outer = next(e for e in exchanges if e.caller == 7 and not e.one_way)
        self.assertIsNotNone(outer.call_read)
        self.assertIsNotNone(outer.reply_written)
        self.assertIsNotNone(outer.reply_read)
        self.assertEqual(len(outer.children), 1)
        inner = outer.children[0]
        self.assertEqual((inner.caller, inner.callee), (8, 9))
        self.assertTrue(inner.reply.error)

    def test_report_lines(self):
        names = {7: "ls", 8: "vfs", 9: "desktopfs"}
        text = rpc_messages.report(self.exchange_records(), self.schemas, names)
        lines = text.splitlines()
        self.assertEqual(lines[0], "ls (process 7): 3 messages")
        self.assertIn('Sample.open(path = "Home/Documents"', lines[1])
        self.assertIn(
            '= (directory = channel #4411, entries = [(name = "entry0", size = 0, kind = (file = void))]', lines[1]
        )
        self.assertTrue(lines[1].endswith("0.058 ms (served 0.050 ms)"), lines[1])
        self.assertIn('    vfs: Sample.open(path = "Home/Documents"', lines[2])
        self.assertTrue(lines[2].endswith("= kNotFound  0.030 ms (served 0.015 ms)"), lines[2])
        self.assertIn('Sample.log(line = "done")', lines[3])
        self.assertTrue(lines[1].startswith("+    0.000  Sample.open"), lines[1])
        self.assertTrue(lines[3].startswith("+    0.100  Sample.log"), lines[3])
        self.assertIn("9 messages recorded, 6 of them by services following a traced flow.", text)

    def test_flushing_is_left_out_of_round_trips(self):
        # The subject flushed for 20 us of its 58 us round trip, and the service for 5 us of its 50 us.
        flushes = {(7, 70): [(1010, 1030)], (8, 70): [(1055, 1060), (2000, 2100)]}
        text = rpc_messages.report(self.exchange_records(), self.schemas, {}, flushes=flushes)
        self.assertTrue(text.splitlines()[1].endswith("0.038 ms (served 0.045 ms)"), text)

    def test_unknown_interfaces_and_extra_handles(self):
        found = message(record(b"\x00" * 16, ordinal=4, handles=[(1, CHANNEL, 0)], handle_count=10))
        found.interface = 0xABC
        text = rpc_messages.Report(self.schemas, {}).describe(rpc_messages.pair([found])[0])
        self.assertEqual(text, "0xabc.@4(<16 bytes>) +handles[channel #1, 9 more] = <no reply>")

    def test_a_refused_write_is_reported(self):
        found = message(
            record(framed(self.log_line()), ordinal=3, kind=rpc_messages.KIND_ONE_WAY, txid=0, write_status=32)
        )
        text = rpc_messages.Report(self.schemas, {}).describe(rpc_messages.pair([found])[0])
        self.assertEqual(text, 'Sample.log(line = "done") = <not written: kPeerClosed>')


class Console(unittest.TestCase):
    """The records travel as any other trace records do, and trace-report.py --messages reads them."""

    def test_trace_lines_decode_to_a_report(self):
        data = record(framed(Pairing.log_line()), ordinal=3, kind=rpc_messages.KIND_ONE_WAY, txid=0)
        name = b"ls"
        process_record = struct.pack("<QQQBBBBHH", 5, 70, 7, 10, 11, 0xFF, len(name), 0, 0) + name
        process_record += bytes((-len(process_record)) % 8)
        fixed = struct.pack("<QQQBBBBHH", 5, 70, (1 << 63) | 1, 13, 11, 0xFF, 0, len(data), 0)
        message_record = fixed + data + bytes((-len(fixed + data)) % 8)
        line = "TRACE 7 70 0 " + base64.b64encode(process_record + message_record).decode()

        blocks, lost = report.decode_blocks(line + "\n")
        records, damaged = report.decode_records(blocks)
        trace = report.build(records, lost, damaged)
        self.assertEqual(len(trace.messages), 1)

        schemas = rpc_messages.Schemas(describe())
        text = rpc_messages.report(trace.messages, schemas, trace.names)
        self.assertIn('ls (process 7): 1 messages\n+    0.000  Sample.log(line = "done")', text)


def main() -> None:
    global CAPNP
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--capnp", default="capnp")
    known, rest = parser.parse_known_args()
    CAPNP = known.capnp
    unittest.main(argv=[sys.argv[0], *rest])


if __name__ == "__main__":
    main()
