#!/usr/bin/env python3
"""Offer a build to a PC already running DesktopOS, which installs it with `sysinstall --from`.

    tools/publish.py serve test                                   serve the build over HTTP from this machine
    tools/publish.py serve production --port 8081
    tools/publish.py push  test nas:/volume1/web/desktop/test     copy it to a web server's directory over ssh
    tools/publish.py push  test /Volumes/web/desktop/test --keep 3
    tools/publish.py list  nas:/volume1/web/desktop/test          the builds a push kept

Both start by building the network boot files, as tools/netboot.py does, unless --no-build is given: the directory
the build's <mode>-netboot target fills, out/<arch>/<mode>/Netboot, holds everything an install takes, and Install.txt,
the manifest sysinstall reads. The format is described in kernel/boot.md#installing-over-the-network.

`serve` serves that directory over HTTP until stopped, and prints the sysinstall command that reaches it. It needs no
sudo, and it keeps serving across rebuilds: run `tools/netboot.py build test` and install again. The build replaces the
manifest last, so a PC that fetched the old manifest during a rebuild finds files that do not match it, and stops
before writing anything.

`push` copies the build to DESTINATION, a directory on this machine or [user@]host:path, which is reached with ssh and
rsync, for a web server there to serve. On a Synology NAS that is Web Station serving a shared folder, with SSH and the
rsync service enabled. The destination holds

    Install.txt          the newest build's manifest, naming its files under builds/
    History.txt          the builds kept, oldest first: id, when it was pushed, commit, and seal
    builds/<id>/         each build's files and its own Install.txt

A build is copied whole before the top-level manifest names it, so a PC fetching during a push gets one build or the
other. The newest --keep builds stay (5 by default), and any of them installs with `sysinstall --from
<url>/builds/<id>/`. The id is the start of the manifest's SHA-256 rather than the seal, which names the system volume
alone: a build that changes only the kernel keeps its seal."""

from __future__ import annotations

import argparse
import datetime
import functools
import hashlib
import http.server
import os
import re
import shlex
import shutil
import subprocess
import sys
import time

import buildlock
import netboot
from layout import ARCHITECTURES, ROOT, build_directory

HISTORY = "History.txt"
BUILDS = "builds"

# A build's directory under builds/: twelve hexadecimal digits. Nothing else there is removed.
ID = re.compile(r"[0-9a-f]{12}")


def read_manifest(text: str) -> tuple[str, list[tuple[str, int, str, str]]]:
    """The seal and the files a manifest names, as (role, size, sha256, path)."""
    seal = ""
    files = []
    for line in text.splitlines():
        words = line.split()
        if not words or words[0].startswith("#"):
            continue
        if words[0] == "seal" and len(words) == 2:
            seal = words[1]
        elif len(words) == 4:
            files.append((words[0], int(words[1]), words[2], words[3]))
        else:
            raise SystemExit(f"publish: the manifest has a line it does not understand: {line!r}")
    return seal, files


def write_manifest(seal: str, files: list[tuple[str, int, str, str]]) -> str:
    lines = ["# What sysinstall --from installs; see kernel/boot.md#installing-over-the-network.", f"seal {seal}"]
    lines += [f"{role} {size} {digest} {path}" for role, size, digest, path in files]
    return "\n".join(lines) + "\n"


def build_id(manifest: str) -> str:
    return hashlib.sha256(manifest.encode("ascii")).hexdigest()[:12]


def commit() -> str:
    """The commit the build came from, marked when the checkout has uncommitted changes."""
    head = subprocess.run(["git", "-C", ROOT, "rev-parse", "--short=8", "HEAD"], capture_output=True, text=True)
    if head.returncode != 0:
        return "unknown"
    # A submodule at another commit counts; edits inside one do not, since finding them walks every submodule.
    changed = subprocess.run(
        ["git", "-C", ROOT, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules=dirty"],
        capture_output=True,
        text=True,
    ).stdout.strip()
    return head.stdout.strip() + ("+changes" if changed else "")


def prepare(arguments) -> str:
    """The build's Netboot directory, built first unless --no-build."""
    if not arguments.no_build:
        netboot.build_netboot(arguments.mode, architecture=arguments.architecture)
    files = netboot.netboot_directory(arguments.mode, arguments.architecture)
    if not os.path.exists(os.path.join(files, netboot.MANIFEST)):
        raise SystemExit(f"{files} has no {netboot.MANIFEST}; build it with `tools/netboot.py build {arguments.mode}`.")
    return files


class Local:
    """A destination directory on this machine, such as a mounted share."""

    def __init__(self, root: str) -> None:
        self.root = root

    def describe(self) -> str:
        return self.root

    def path(self, name: str) -> str:
        return os.path.join(self.root, name)

    def make_directory(self, name: str) -> None:
        os.makedirs(self.path(name), exist_ok=True)

    def copy(self, sources: list[str], name: str) -> None:
        for source in sources:
            shutil.copyfile(source, os.path.join(self.path(name), os.path.basename(source)))

    def read(self, name: str) -> str | None:
        try:
            with open(self.path(name), encoding="utf-8") as reading:
                return reading.read()
        except FileNotFoundError:
            return None

    def write(self, name: str, text: str) -> None:
        netboot.replace_file(self.path(name), text.encode("utf-8"))

    def list(self, name: str) -> list[str]:
        try:
            return os.listdir(self.path(name))
        except FileNotFoundError:
            return []

    def remove(self, name: str) -> None:
        shutil.rmtree(self.path(name), ignore_errors=True)


class Remote:
    """A directory on another machine, written with rsync and changed with ssh, as host:path or user@host:path."""

    def __init__(self, destination: str) -> None:
        self.host, _, self.root = destination.partition(":")
        self.root = self.root or "."

    def describe(self) -> str:
        return f"{self.host}:{self.root}"

    def path(self, name: str) -> str:
        return shlex.quote(f"{self.root}/{name}")

    def ssh(self, command: str, text: str | None = None) -> subprocess.CompletedProcess:
        return subprocess.run(["ssh", self.host, command], input=text, capture_output=True, text=True)

    def checked(self, command: str, text: str | None = None) -> str:
        result = self.ssh(command, text)
        if result.returncode != 0:
            raise SystemExit(f"publish: `{command}` on {self.host} failed: {result.stderr.strip()}")
        return result.stdout

    def make_directory(self, name: str) -> None:
        self.checked(f"mkdir -p {self.path(name)}")

    def copy(self, sources: list[str], name: str) -> None:
        # -t keeps modification times, so pushing a build again copies nothing that is already there. Nothing beyond
        # it, since macOS's rsync is openrsync.
        subprocess.run(["rsync", "-t", "-e", "ssh", *sources, f"{self.host}:{self.path(name)}/"], check=True)

    def read(self, name: str) -> str | None:
        result = self.ssh(f"cat {self.path(name)}")
        return result.stdout if result.returncode == 0 else None

    def write(self, name: str, text: str) -> None:
        # Renamed into place, so a web server never serves half a file.
        self.checked(f"cat > {self.path(name + '.new')} && mv -f {self.path(name + '.new')} {self.path(name)}", text)

    def list(self, name: str) -> list[str]:
        result = self.ssh(f"ls -1 {self.path(name)}")
        return result.stdout.split() if result.returncode == 0 else []

    def remove(self, name: str) -> None:
        self.checked(f"rm -rf {self.path(name)}")


def destination(text: str) -> Local | Remote:
    # A colon before any slash names a host, as rsync and scp read it.
    host, colon, _ = text.partition(":")
    if colon and host and "/" not in host:
        return Remote(text)
    return Local(text)


def push(arguments) -> int:
    if arguments.keep < 1:
        raise SystemExit("publish: --keep must be at least 1.")
    files = prepare(arguments)
    target = destination(arguments.destination)

    # Under the build lock, so a build cannot replace the files between reading the manifest and copying them.
    with buildlock.locked(build_directory(arguments.architecture)):
        with open(os.path.join(files, netboot.MANIFEST), encoding="ascii") as reading:
            manifest = reading.read()
        seal, listed = read_manifest(manifest)
        identity = build_id(manifest)
        directory = f"{BUILDS}/{identity}"

        print(f"Copying build {identity} (sealed {seal[:12]}) to {target.describe()}/{directory}/", flush=True)
        started = time.monotonic()
        target.make_directory(directory)
        target.copy(
            [os.path.join(files, path) for _, _, _, path in listed] + [os.path.join(files, netboot.MANIFEST)], directory
        )
        print(f"  copied in {time.monotonic() - started:.1f} s", flush=True)

    # The top-level manifest names the files where the build now is. Replacing it is what publishes the build.
    target.write(
        netboot.MANIFEST,
        write_manifest(seal, [(role, size, digest, f"{directory}/{path}") for role, size, digest, path in listed]),
    )

    when = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    present = set(target.list(BUILDS))
    history = [
        line
        for line in (target.read(HISTORY) or "").splitlines()
        if line.split() and line.split()[0] != identity and line.split()[0] in present
    ]
    history.append(f"{identity} {when} {commit()} {seal[:12]}")
    kept = history[-arguments.keep :]
    target.write(HISTORY, "\n".join(kept) + "\n")

    keep = {line.split()[0] for line in kept}
    for name in sorted(present - keep):
        if ID.fullmatch(name):
            print(f"  removing build {name}", flush=True)
            target.remove(f"{BUILDS}/{name}")

    print(f"Published {identity}. Where a web server serves {target.describe()} as <url>, run on the PC:")
    print("  sysinstall --from <url>/")
    return 0


def list_builds(arguments) -> int:
    target = destination(arguments.destination)
    history = target.read(HISTORY)
    if history is None:
        raise SystemExit(f"publish: {target.describe()} has no {HISTORY}; nothing was pushed there.")
    current = target.read(netboot.MANIFEST) or ""
    print(f"{'BUILD':12}  {'PUSHED':20}  {'COMMIT':16}  SEAL")
    for line in history.splitlines():
        words = line.split()
        if len(words) == 4:
            mark = "  (Install.txt)" if f"{BUILDS}/{words[0]}/" in current else ""
            print(f"{words[0]:12}  {words[1]:20}  {words[2]:16}  {words[3]}{mark}")
    print(f"\nAn older build installs with: sysinstall --from <url>/{BUILDS}/<build>/")
    return 0


class Handler(http.server.SimpleHTTPRequestHandler):
    """Serves the Netboot directory, and reports each file as it finishes, with how long it took."""

    def do_GET(self) -> None:
        started = time.monotonic()
        super().do_GET()
        seconds = time.monotonic() - started
        path = self.translate_path(self.path)
        if os.path.isfile(path):
            size = os.path.getsize(path)
            rate = f"{size / seconds / 1e6:.1f} MB/s" if seconds > 0 else "instant"
            print(f"{self.client_address[0]}: {self.path}: {size / 1e6:.1f} MB in {seconds:.1f} s, {rate}", flush=True)

    def log_request(self, code: int | str = "-", size: int | str = "-") -> None:
        # Failures only; do_GET reports the transfers.
        if isinstance(code, int) and code >= 400:
            print(f"{self.client_address[0]}: {self.requestline}: {code}", flush=True)

    def log_message(self, format: str, *args) -> None:
        # log_request says everything worth saying about a failure.
        pass


def serve(arguments) -> int:
    files = prepare(arguments)
    server = http.server.ThreadingHTTPServer(("", arguments.port), functools.partial(Handler, directory=files))
    server.daemon_threads = True

    try:
        address = str(netboot.interface_network(netboot.default_interface()).ip)
    except SystemExit:
        address = "<this machine's address>"
    print(f"Serving {files} over HTTP on port {arguments.port}. Ctrl-C stops.")
    print(f"On the PC:  sysinstall --from http://{address}:{arguments.port}/", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        return 130
    finally:
        server.server_close()
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    # The build is required, as tools/deploy.py requires it: the two differ in what the machine reports while booting.
    serving = commands.add_parser("serve", help="build, then serve the build over HTTP until stopped")
    serving.add_argument("mode", choices=("test", "production"), help="which build to serve")
    serving.add_argument("--port", type=int, default=8080, help="the port to listen on (default: 8080)")
    serving.add_argument(
        "--architecture", default="x86_64", choices=ARCHITECTURES, help="which architecture's build (default: x86_64)"
    )
    serving.add_argument("--no-build", action="store_true", help="serve what the last build staged")
    serving.set_defaults(run=serve)

    pushing = commands.add_parser("push", help="build, then copy the build to a directory a web server serves")
    pushing.add_argument("mode", choices=("test", "production"), help="which build to push")
    pushing.add_argument("destination", help="a directory, or [user@]host:path reached over ssh")
    pushing.add_argument("--keep", type=int, default=5, help="how many builds to keep there (default: 5)")
    pushing.add_argument(
        "--architecture", default="x86_64", choices=ARCHITECTURES, help="which architecture's build (default: x86_64)"
    )
    pushing.add_argument("--no-build", action="store_true", help="push what the last build staged")
    pushing.set_defaults(run=push)

    listing = commands.add_parser("list", help="the builds a push kept at a destination")
    listing.add_argument("destination", help="a directory, or [user@]host:path reached over ssh")
    listing.set_defaults(run=list_builds)

    arguments = parser.parse_args()
    return arguments.run(arguments)


if __name__ == "__main__":
    sys.exit(main())
