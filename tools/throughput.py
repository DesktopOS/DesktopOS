#!/usr/bin/env python3
"""Measures how fast a machine on the network moves bytes, with curl at the other end.

Run on a wired machine, then on the one being measured:

    tools/throughput.py [--port 8099]
    curl -o /dev/null -w '%{speed_download}\\n' http://HOST:8099/download?bytes=500000000
    head -c 200000000 /dev/zero | curl -T - -w '%{speed_upload}\\n' http://HOST:8099/upload

A download sends zeros; an upload is read and discarded, plain or chunked. The server prints each
transfer's size and rate as it saw it, in megabits per second. On macOS it also prints what its TCP
saw of the connection: for an upload, how much arrived out of order, which is what a lost or
reordered segment leaves behind it, and for a download, how much had to be sent again. Nothing is
stored. curl's own figures are bytes per second.
"""

from __future__ import annotations

import argparse
import contextlib
import socket
import struct
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

BLOCK = 256 * 1024
ZEROS = bytes(BLOCK)


# macOS's getsockopt option for struct tcp_connection_info, and that structure's layout, from
# <netinet/tcp.h>.
TCP_CONNECTION_INFO = 0x106
CONNECTION_INFO = struct.Struct("=4B13I7Q")


def describe(connection: socket.socket) -> str:
    if sys.platform != "darwin":
        return ""
    raw = connection.getsockopt(socket.IPPROTO_TCP, TCP_CONNECTION_INFO, CONNECTION_INFO.size)
    if len(raw) < CONNECTION_INFO.size:
        return ""
    fields = CONNECTION_INFO.unpack(raw)
    round_trip = fields[14]
    _, _, resent, received, _, disordered, resent_segments = fields[-7:]
    return (
        f"; round trip {round_trip} ms, {received} segments received, {disordered} bytes out of order, "
        f"{resent_segments} segments ({resent} bytes) sent again"
    )


def report(direction: str, handler: Handler, size: int, seconds: float) -> None:
    rate = size * 8 / seconds / 1e6 if seconds > 0 else 0.0
    seen = ""
    with contextlib.suppress(OSError):
        seen = describe(handler.connection)
    peer = handler.client_address[0]
    print(f"{direction} {peer}: {size} bytes in {seconds:.2f} s, {rate:.1f} Mb/s{seen}", flush=True)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args: object) -> None:
        pass

    def do_GET(self) -> None:
        url = urlparse(self.path)
        if url.path != "/download":
            self.send_error(404)
            return
        try:
            size = int(parse_qs(url.query).get("bytes", ["100000000"])[0])
        except ValueError:
            self.send_error(400)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(size))
        self.end_headers()
        start = time.monotonic()
        left = size
        try:
            while left:
                chunk = min(left, BLOCK)
                self.wfile.write(ZEROS[:chunk])
                left -= chunk
        except (BrokenPipeError, ConnectionResetError):
            pass
        report("download to", self, size - left, time.monotonic() - start)

    def do_PUT(self) -> None:
        self.receive()

    def do_POST(self) -> None:
        self.receive()

    def receive(self) -> None:
        if urlparse(self.path).path != "/upload":
            self.send_error(404)
            return
        start = time.monotonic()
        size = 0
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            while True:
                line = self.rfile.readline()
                length = int(line.split(b";")[0].strip() or b"0", 16)
                if length == 0:
                    while self.rfile.readline() not in (b"\r\n", b"\n", b""):
                        pass
                    break
                left = length
                while left:
                    got = self.rfile.read(min(left, BLOCK))
                    if not got:
                        break
                    left -= len(got)
                size += length - left
                self.rfile.readline()
        else:
            left = int(self.headers.get("Content-Length", "0"))
            while left:
                got = self.rfile.read(min(left, BLOCK))
                if not got:
                    break
                left -= len(got)
                size += len(got)
        seconds = time.monotonic() - start
        report("upload from", self, size, seconds)
        body = f"{size} bytes in {seconds:.2f} s\n".encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=8099)
    arguments = parser.parse_args()
    server = ThreadingHTTPServer(("0.0.0.0", arguments.port), Handler)
    print(f"Serving on port {arguments.port}.", flush=True)
    with contextlib.suppress(KeyboardInterrupt):
        server.serve_forever()
    return 0


if __name__ == "__main__":
    sys.exit(main())
