#!/usr/bin/env python3
"""Boot a physical PC over the network from this machine.
`serve test` or `serve production` builds that build's network boot files and
answers the PC's firmware with dnsmasq: proxy DHCP, which names the boot file
without assigning an address, so it works beside an existing DHCP server such as a
home router, and TFTP, which serves the files. It also prints the log the loader
sends back, including how each file was transferred. Run it with sudo, which DHCP
needs; it builds and serves as the user who ran sudo. It keeps serving across
rebuilds: run `build test` or `build production` and restart the PC. Both commands
wait for any other build in the directory; see tools/buildlock.py.
Ctrl-C stops dnsmasq.
stage is what the build runs to fill out/<arch>/<mode>/Netboot, including Install.txt, the manifest
sysinstall --from reads; tools/publish.py serves the same directory over HTTP.
See kernel/boot.md."""

from __future__ import annotations

import argparse
import grp
import hashlib
import ipaddress
import os
import pwd
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time

import buildlock
import hosttools
from layout import build_directory, output_directory, target

# What the EFI loader asks for when it was fetched over PXE: the leaf names of the files it reads off
# an EFI system partition otherwise. See kernel/machine/efi/loader.cpp.
LOADERS = {"x86_64": "BOOTX64.EFI", "aarch64": "BOOTAA64.EFI"}
COMMAND_LINE = "CommandLine.txt"

# The manifest of what sysinstall --from installs, and the files it names by role: the loader, kernel
# and boot archive it copies onto the EFI system partition, and the system volume's RAM disk file. The
# format is described in kernel/boot.md#installing-over-the-network, and library/setup/fetched.cpp
# reads it.
MANIFEST = "Install.txt"
INSTALL_FILES = (("kernel", "Kernel"), ("archive", "Boot.img"), ("system", "RamDisk0.img"))


# Where the loader sends its log after a network boot, having no EFI system partition to write it to.
# See writeBootLog in kernel/machine/efi/medium.cpp.
LOADER_LOG_PORT = 6970


def listen_for_loader(address: str, prefix: str = "") -> None:
    """Prints what the loader sends to LOADER_LOG_PORT on `address`, from a thread that lasts as long as the process.

    A port already taken, by another run listening for its own loader, only costs this one its log."""
    try:
        listener = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        listener.bind((address, LOADER_LOG_PORT))
    except OSError as error:
        print(f"Not listening for the loader's log on port {LOADER_LOG_PORT}: {error}", flush=True)
        return

    def run() -> None:
        pending = ""
        while True:
            data, _ = listener.recvfrom(2048)
            pending += data.decode("ascii", errors="replace").replace("\r", "")
            *lines, pending = pending.split("\n")
            for line in lines:
                print(f"{prefix}loader: {line}", flush=True)

    threading.Thread(target=run, daemon=True).start()


def file_digest(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as reading:
        while chunk := reading.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def install_files(directory: str) -> tuple[tuple[str, str], ...]:
    """Each file of the build staged in `directory` that an install takes, by role. The loader is the architecture's."""
    present = set(os.listdir(directory))
    return (*(("loader", name) for name in LOADERS.values() if name in present), *INSTALL_FILES)


def manifest(directory: str, seal: str, prefix: str = "") -> str:
    """The manifest of the build staged in `directory`, whose system volume is sealed as `seal`. Each file's path is
    its name after `prefix`, relative to wherever the manifest is served from."""
    lines = ["# What sysinstall --from installs; see kernel/boot.md#installing-over-the-network.", f"seal {seal}"]
    for role, name in install_files(directory):
        path = os.path.join(directory, name)
        lines.append(f"{role} {os.path.getsize(path)} {file_digest(path)} {prefix}{name}")
    return "\n".join(lines) + "\n"


def replace_file(path: str, contents: bytes) -> None:
    """Replaces the file rather than rewriting it, so a transfer already reading the old one finishes with it."""
    with tempfile.NamedTemporaryFile(dir=os.path.dirname(path), delete=False) as writing:
        writing.write(contents)
    # Readable by everyone, so the file can be served whichever user the server runs as.
    os.chmod(writing.name, 0o644)
    os.replace(writing.name, path)


def stage(arguments) -> int:
    """Copies each NAME=FILE into the directory, leaving an unchanged file alone, removes what is not named, and then
    writes the manifest, last, so a reader never finds a manifest naming files not yet staged."""
    os.makedirs(arguments.directory, exist_ok=True)
    named = {COMMAND_LINE, MANIFEST}
    for entry in arguments.entries:
        name, _, source = entry.partition("=")
        if not name or not source or "/" in name:
            print(f"netboot: {entry!r} is not NAME=FILE", file=sys.stderr)
            return 1

        named.add(name)
        target = os.path.join(arguments.directory, name)
        with open(source, "rb") as reading:
            contents = reading.read()
        if os.path.exists(target):
            with open(target, "rb") as existing:
                if existing.read() == contents:
                    continue
        replace_file(target, contents)

    for name in os.listdir(arguments.directory):
        if name not in named:
            os.remove(os.path.join(arguments.directory, name))

    with open(arguments.seal, encoding="ascii") as reading:
        seal = reading.read().strip().lower()
    listed = manifest(arguments.directory, seal).encode("ascii")
    target = os.path.join(arguments.directory, MANIFEST)
    if os.path.exists(target):
        with open(target, "rb") as existing:
            if existing.read() == listed:
                listed = None
    if listed is not None:
        replace_file(target, listed)

    with open(arguments.stamp, "w", encoding="utf-8"):
        pass
    return 0


def default_interface() -> str:
    """The interface of the default route, which is usually the one on the PC's network."""
    output = subprocess.run(["route", "-n", "get", "default"], capture_output=True, text=True).stdout
    match = re.search(r"interface:\s*(\S+)", output)
    if not match:
        raise SystemExit("There is no default route to take an interface from; name one with --interface.")
    return match.group(1)


def interface_network(interface: str) -> ipaddress.IPv4Interface:
    output = subprocess.run(["ifconfig", interface], capture_output=True, text=True)
    if output.returncode != 0:
        raise SystemExit(f"There is no interface {interface}.")

    match = re.search(r"inet (\d+\.\d+\.\d+\.\d+) netmask (0x[0-9a-f]+)", output.stdout)
    if not match:
        raise SystemExit(f"{interface} has no IPv4 address, which proxy DHCP needs.")

    prefix = bin(int(match.group(2), 16)).count("1")
    return ipaddress.IPv4Interface(f"{match.group(1)}/{prefix}")


def netboot_directory(mode: str, architecture: str = "x86_64") -> str:
    """The mode's Netboot directory, which the build fills."""
    return os.path.join(output_directory(architecture, mode), "Netboot")


def build_netboot(mode: str, user: str | None = None, architecture: str = "x86_64") -> None:
    directory = build_directory(architecture)
    if not os.path.exists(os.path.join(directory, "build.ninja")):
        raise SystemExit(
            f"{directory} is not configured; build it once with tools/run.py {mode} {architecture} --build-only."
        )
    command = ["ninja", "-C", directory, target(mode, "netboot")]
    with buildlock.locked(directory):
        subprocess.run(["sudo", "-u", user, *command] if user else command, check=True)


def build(arguments) -> int:
    build_netboot(arguments.mode)
    return 0


def serve(arguments) -> int:
    dnsmasq = hosttools.find("dnsmasq")
    if not dnsmasq:
        raise SystemExit("dnsmasq was not found. Install it with:  " + hosttools.install("dnsmasq", "dnsmasq-base"))

    # dnsmasq needs root for DHCP. Everything else runs as the person who ran sudo: a build run as root leaves files in
    # the build directory that the next ordinary build cannot replace.
    if os.geteuid() != 0 or "SUDO_USER" not in os.environ:
        raise SystemExit("dnsmasq needs root to answer DHCP; run this with sudo.")
    user = pwd.getpwnam(os.environ["SUDO_USER"])
    group = grp.getgrgid(user.pw_gid).gr_name

    build_netboot(arguments.mode, user.pw_name)
    files = netboot_directory(arguments.mode)

    # Written once per session rather than per build, since the build does not know about it. Empty is the build's
    # configured log level and trace mask, as with the file on an EFI system partition.
    command_line = os.path.join(files, COMMAND_LINE)
    with open(command_line, "w", encoding="utf-8") as line:
        line.write(arguments.command_line + "\n")
    os.chown(command_line, user.pw_uid, user.pw_gid)

    interface = arguments.interface or default_interface()
    network = interface_network(interface)

    # A configuration file rather than options, since BSD builds of dnsmasq may not accept long options on the
    # command line.
    configuration = "\n".join(
        [
            # No DNS.
            "port=0",
            f"interface={interface}",
            "bind-interfaces",
            # Proxy DHCP: the existing server assigns the address, and this names the boot file.
            f"dhcp-range={network.network.network_address},proxy,{network.netmask}",
            f'pxe-service=x86-64_EFI,"DesktopOS",{LOADERS["x86_64"]}',
            "enable-tftp",
            f"tftp-root={files}",
            # Once its sockets are open, dnsmasq gives up root for this user rather than `nobody`, which cannot reach
            # a directory inside a checkout only its owner can enter.
            f"user={user.pw_name}",
            f"group={group}",
            # Says which clients were answered, which is most of what there is to debug.
            "log-dhcp",
            "",
        ]
    )

    with tempfile.NamedTemporaryFile("w", suffix=".conf", delete=False) as written:
        written.write(configuration)
    try:
        print(f"Serving {files} to PXE clients on {interface} ({network}). Ctrl-C stops.", flush=True)
        listen_for_loader(str(network.ip), prefix=" " * 10)
        server = subprocess.Popen(
            [dnsmasq, "--keep-in-foreground", "--log-facility=-", f"--conf-file={written.name}"],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        try:
            report(server.stdout)
            return server.wait()
        except KeyboardInterrupt:
            return 130
        finally:
            if server.poll() is None:
                server.terminate()
                try:
                    server.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait()
            server.stdout.close()
    finally:
        os.remove(written.name)


def report(lines) -> None:
    """Echoes dnsmasq's log with the time since it started, and says how long each file took.

    dnsmasq logs a transfer only when it ends, and the loader reads one file at a time, so a transfer is timed from the
    line before it. When the firmware's own TFTP client reads a file, it first starts a transfer and abandons it once
    the server has said how large the file is, which dnsmasq logs as "error 8 User aborted" and "failed sending"; the
    real transfer starts there. The loader's own client learns the size and reads the file in one transfer.
    """
    started = time.monotonic()
    previous = started
    first = None
    total = 0
    for line in lines:
        now = time.monotonic()
        print(f"[{now - started:7.2f}] {line.rstrip()}", flush=True)

        if re.search(r"failed sending (\S+) to", line):
            first = first if first is not None else previous
            print(
                "          (a size query, which the firmware abandons once answered; the transfer follows)", flush=True
            )
        else:
            sent = re.search(r"\bsent (\S+) to", line)
            if sent:
                first = first if first is not None else previous
                path = sent.group(1)
                size = os.path.getsize(path) if os.path.exists(path) else 0
                seconds = now - previous
                total += size
                rate = f"{size / seconds / 1e6:.1f} MB/s" if seconds > 0 else "instant"
                print(f"          {os.path.basename(path)}: {size / 1e6:.1f} MB in {seconds:.1f} s, {rate}", flush=True)
                if os.path.basename(path) == COMMAND_LINE:
                    print(f"          everything: {total / 1e6:.1f} MB in {now - first:.1f} s", flush=True)
                    first = None
                    total = 0

        previous = now


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    serving = commands.add_parser("serve", help="build, then answer a PC's network boot until stopped")
    # Required, as tools/deploy.py requires it: the two builds differ in what the machine reports while booting.
    serving.add_argument("mode", choices=("test", "production"), help="which build to serve")
    serving.add_argument("--interface", help="the interface on the PC's network (default: the default route's)")
    serving.add_argument(
        "--command-line", default="", metavar="WORDS", help="the kernel command line; see library/commandline.md"
    )
    serving.set_defaults(run=serve)

    building = commands.add_parser("build", help="rebuild what a running `serve` serves")
    building.add_argument("mode", choices=("test", "production"), help="which build to rebuild")
    building.set_defaults(run=build)

    staging = commands.add_parser("stage", help="fill a network boot directory; run by the build")
    staging.add_argument("--directory", required=True)
    staging.add_argument("--stamp", required=True)
    staging.add_argument("--seal", required=True, help="the system volume's seal, for the manifest")
    staging.add_argument("entries", nargs="+", metavar="NAME=FILE")
    staging.set_defaults(run=stage)

    arguments = parser.parse_args()
    return arguments.run(arguments)


if __name__ == "__main__":
    sys.exit(main())
