"""This machine's side of the suite's logins to the guest's SSH server (services/ssh.md#testing).

tools/run.py makes one Logins for a test run, forwards a port of this machine's loopback to the guest's port 22, and has
its HTTP fixture answer the suite's requests with what the login it asks for printed. The suite names what the guest is
to run and never what this machine does: each kind of request below runs one of this machine's SSH programs with fixed
options, against that port, with keys made for the run.
"""

from __future__ import annotations

import fcntl
import os
import pty
import re
import select
import shutil
import struct
import subprocess
import termios
import time
from pathlib import Path

# How long any one login may take.
LIMIT = 60

# What moves a terminal's cursor to a place, and what asks it where the cursor is.
PLACES = re.compile(rb"\x1b\[(?:(\d+;\d+)H|6n)")


class Logins:
    """`directory` holds the run's keys, `login`, which the suite lets in, and `stranger`, which it does not, and what
    is learned of the guest's own key. `port` is the port of this machine's that reaches the guest's server."""

    def __init__(self, directory: str, port: int):
        self.directory = Path(directory)
        self.port = port
        self.known = self.directory / "known_hosts"
        for name in ("login", "stranger"):
            subprocess.run(
                [
                    "ssh-keygen",
                    "-q",
                    "-t",
                    "ed25519",
                    "-N",
                    "",
                    "-C",
                    f"desktop-test-{name}",
                    "-f",
                    self.directory / name,
                ],
                check=True,
            )

    @staticmethod
    def available() -> bool:
        return all(shutil.which(program) for program in ("ssh", "ssh-keygen"))

    def public_key(self) -> bytes:
        return (self.directory / "login.pub").read_bytes()

    def options(self, key: str) -> list[str]:
        settings = (
            "BatchMode=yes",
            "IdentitiesOnly=yes",
            "IdentityAgent=none",
            "StrictHostKeyChecking=accept-new",
            f"UserKnownHostsFile={self.known}",
            "ConnectTimeout=20",
        )
        words = ["-F", "none", "-i", str(self.directory / key)]
        for setting in settings:
            words += ["-o", setting]
        return words

    def ssh(self, key: str, *more: str) -> list[str]:
        return ["ssh", *self.options(key), "-p", str(self.port), *more, "suite@127.0.0.1"]

    def answer(self, request: dict, fixture: int) -> dict:
        """What `request` comes to: the exit `status` and the `output` and `error` printed. `fixture` is the port of the
        HTTP fixture that was asked."""
        self.fixture = fixture
        kinds = {
            "command": self.command,
            "terminal": self.terminal,
            "fingerprint": self.fingerprint,
            "reach": self.reach,
            "copy": self.copy,
        }
        try:
            return kinds[request["kind"]](request)
        except subprocess.TimeoutExpired as expired:
            return {"status": -1, "output": (expired.stdout or b"").decode(errors="replace"), "error": "timed out"}

    def run(self, words: list[str], sent: str = "", **more: object) -> dict:
        ran = subprocess.run(words, input=sent.encode(), capture_output=True, timeout=LIMIT, check=False, **more)
        return {
            "status": ran.returncode,
            "output": ran.stdout.decode(errors="replace"),
            "error": ran.stderr.decode(errors="replace"),
        }

    def command(self, request: dict) -> dict:
        """Runs `command` in the guest, giving it `input`, logging in with the key `key` names. The guest's port `back`
        reaches the HTTP fixture meanwhile."""
        more = ["-R", f"{request['back']}:127.0.0.1:{self.fixture}"] if "back" in request else []
        return self.run([*self.ssh(request.get("key", "login"), *more), request["command"]], request.get("input", ""))

    def reach(self, request: dict) -> dict:
        """Connects to the guest's own port `port` through a login, sends it `input` and prints what it answers."""
        there = ["-W", f"127.0.0.1:{request['port']}"]
        return self.run(self.ssh(request.get("key", "login"), *there), request.get("input", ""))

    def terminal(self, request: dict) -> dict:
        """Logs in on a terminal of `rows` by `columns`, or runs `command` on one, and for each of `steps` waits for its
        first text and then types its second, after as many seconds as its third says. Everything the terminal was sent
        is the output. It answers where its cursor is as a terminal does, as far as the last place it was sent to."""
        master, slave = pty.openpty()
        size = struct.pack("HHHH", request.get("rows", 24), request.get("columns", 80), 0, 0)
        fcntl.ioctl(slave, termios.TIOCSWINSZ, size)
        words = self.ssh(request.get("key", "login"), "-tt")
        if "command" in request:
            words.append(request["command"])
        environment = dict(os.environ, TERM="xterm-256color")
        started = subprocess.Popen(
            words, stdin=slave, stdout=slave, stderr=slave, env=environment, start_new_session=True
        )
        os.close(slave)
        printed = b""
        seen = 0
        asked = 0
        place = b"1;1"
        steps = [(step[0].encode(), step[1].encode(), *step[2:]) for step in request.get("steps", [])]
        deadline = time.monotonic() + LIMIT
        while time.monotonic() < deadline:
            # Looked at before waiting, so that what it printed last is read after it has ended.
            ended = started.poll() is not None
            ready, _, _ = select.select([master], [], [], 0.2)
            if ready:
                try:
                    read = os.read(master, 65536)
                except OSError:
                    break
                if not read:
                    break
                printed += read
            for found in PLACES.finditer(printed, asked):
                asked = found.end()
                if found[1]:
                    place = found[1]
                else:
                    os.write(master, b"\x1b[" + place + b"R")
            while steps and (at := printed.find(steps[0][0], seen)) >= 0:
                seen = at + len(steps[0][0])
                time.sleep(sum(steps[0][2:]))
                os.write(master, steps[0][1])
                steps.pop(0)
            if not ready and ended:
                break
        os.close(master)
        try:
            status = started.wait(5)
        except subprocess.TimeoutExpired:
            started.kill()
            status = -1
        return {"status": status, "output": printed.decode(errors="replace"), "error": ""}

    def fingerprint(self, request: dict) -> dict:
        """The fingerprint of the key the guest's server was learned by."""
        return self.run(["ssh-keygen", "-l", "-f", str(self.known)])

    def tunnel(self) -> str:
        """The ssh command rsync reaches the guest with."""
        return " ".join(["ssh", *self.options("login"), "-p", str(self.port)])

    def copy(self, request: dict) -> dict:
        """Copies the guest's folder `path` here and back to `path`.back, and prints what one of its files holds. `with`
        is what copies it: rsync, scp, or scp's older protocol, which runs scp there. The status is 127 where this
        machine has no such program."""
        program = request["with"].split()[0]
        if not shutil.which(program):
            return {"status": 127, "output": "", "error": f"no {program} here"}
        copy = self.directory / "copy"
        shutil.rmtree(copy, ignore_errors=True)
        there = f"suite@127.0.0.1:{request['path']}"
        words = {
            "rsync": ["rsync", "-a", "-e", self.tunnel()],
            "scp": ["scp", "-r", *self.options("login"), "-P", str(self.port)],
            "scp -O": ["scp", "-O", "-r", *self.options("login"), "-P", str(self.port)],
        }[request["with"]]
        end = "/" if program == "rsync" else ""
        for source, destination in ((there + end, str(copy) + end), (str(copy) + end, f"{there}.back{end}")):
            copied = self.run([*words, source, destination])
            if copied["status"]:
                return copied
        return {"status": 0, "output": (copy / request["file"]).read_text(errors="replace"), "error": ""}
