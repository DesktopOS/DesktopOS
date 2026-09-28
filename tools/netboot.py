#!/usr/bin/env python3
"""Boot a physical PC over the network from this machine.
`serve test` or `serve production` builds that build's network boot files and
answers the PC's firmware with dnsmasq: proxy DHCP, which names the boot file
without assigning an address, so it works beside an existing DHCP server such as a
home router, and TFTP, which serves the files. Run it with sudo, which DHCP needs;
it builds and serves as the user who ran sudo. It keeps serving across rebuilds:
run `ninja -C <build directory> netboot` and restart the PC.
stage is what the build runs to fill <build directory>/Netboot.
See kernel/boot.md."""

from __future__ import annotations

import argparse
import grp
import ipaddress
import os
import pwd
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# What the EFI loader asks for when it was fetched over PXE: the leaf names of the files it reads off
# an EFI system partition otherwise. See kernel/machine/pc/efi/loader.cpp.
LOADER = "BOOTX64.EFI"
COMMAND_LINE = "CommandLine.txt"


def stage(arguments) -> int:
    """Copies each NAME=FILE into the directory, leaving an unchanged file alone, and removes what is not named."""
    os.makedirs(arguments.directory, exist_ok=True)
    named = {COMMAND_LINE}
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

        # Replaced rather than rewritten, so a transfer already reading the old file finishes with it.
        with tempfile.NamedTemporaryFile(dir=arguments.directory, delete=False) as writing:
            writing.write(contents)
        # Readable by everyone, so the file can be served whichever user the TFTP server runs as.
        os.chmod(writing.name, 0o644)
        os.replace(writing.name, target)

    for name in os.listdir(arguments.directory):
        if name not in named:
            os.remove(os.path.join(arguments.directory, name))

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


def serve(arguments) -> int:
    dnsmasq = shutil.which("dnsmasq") or next(
        (path for path in ("/opt/homebrew/sbin/dnsmasq", "/usr/local/sbin/dnsmasq") if os.path.exists(path)), None
    )
    if not dnsmasq:
        raise SystemExit("dnsmasq was not found. Install it with:  brew install dnsmasq")

    # dnsmasq needs root for DHCP. Everything else runs as the person who ran sudo: a build run as root leaves files in
    # the build directory that the next ordinary build cannot replace.
    if os.geteuid() != 0 or "SUDO_USER" not in os.environ:
        raise SystemExit("dnsmasq needs root to answer DHCP; run this with sudo.")
    user = pwd.getpwnam(os.environ["SUDO_USER"])
    group = grp.getgrgid(user.pw_gid).gr_name

    directory = os.path.join(ROOT, f"build-x86_64{'-production' if arguments.mode == 'production' else ''}")
    if not os.path.exists(os.path.join(directory, "build.ninja")):
        raise SystemExit(
            f"{directory} is not configured; build it once with tools/run.py {arguments.mode} --build-only."
        )

    subprocess.run(["sudo", "-u", user.pw_name, "ninja", "-C", directory, "netboot"], check=True)
    files = os.path.join(directory, "Netboot")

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
            f'pxe-service=x86-64_EFI,"DesktopOS",{LOADER}',
            "enable-tftp",
            f"tftp-root={files}",
            # Once its sockets are open, dnsmasq gives up root for this user rather than `nobody`, which cannot reach
            # a build directory inside a checkout only its owner can enter.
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
        return subprocess.run(
            [dnsmasq, "--keep-in-foreground", "--log-facility=-", f"--conf-file={written.name}"]
        ).returncode
    except KeyboardInterrupt:
        return 0
    finally:
        os.remove(written.name)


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

    staging = commands.add_parser("stage", help="fill a network boot directory; run by the build")
    staging.add_argument("--directory", required=True)
    staging.add_argument("--stamp", required=True)
    staging.add_argument("entries", nargs="+", metavar="NAME=FILE")
    staging.set_defaults(run=stage)

    arguments = parser.parse_args()
    return arguments.run(arguments)


if __name__ == "__main__":
    sys.exit(main())
