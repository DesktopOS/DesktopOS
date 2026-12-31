#!/usr/bin/env python3
"""Test what tools/publish.py push leaves at a destination, and what tools/netboot.py stage writes as the manifest.

A push to another machine runs ssh and rsync. Here both are stand-ins on PATH that run the same commands on this
machine, so the remote half's shell commands, quoting included, are what is tested, without a second machine."""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import io
import os
import shutil
import stat
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).parent))

import netboot
import publish

SEAL = "ab" * 32

# Runs `ssh HOST COMMAND` as `sh -c COMMAND` here, and `rsync -t -e ssh FILE... HOST:DIRECTORY/` as cp, after the
# remote shell has unquoted DIRECTORY as ssh would have it.
FAKE_SSH = """#!/bin/sh
shift
exec sh -c "$1"
"""
FAKE_RSYNC = """#!/bin/sh
shift 3
for last; do :; done
target=$(sh -c "printf %s ${last#*:}")
while [ $# -gt 1 ]; do cp "$1" "$target"; shift; done
"""


class Build:
    """A Netboot directory as the build stages it: the files, then the manifest."""

    def __init__(self, root: Path, kernel: bytes) -> None:
        self.directory = root / "Netboot"
        sources = root / "sources"
        sources.mkdir(parents=True, exist_ok=True)
        entries = []
        for name in ("BOOTX64.EFI", *(name for _, name in netboot.INSTALL_FILES)):
            source = sources / name
            source.write_bytes(kernel if name == "Kernel" else name.encode() * 100)
            entries.append(f"{name}={source}")
        seal = root / "Desktop.seal"
        seal.write_text(SEAL.upper() + "\n")
        stamp = root / "Netboot.stamp"
        arguments = argparse.Namespace(directory=str(self.directory), stamp=str(stamp), seal=str(seal), entries=entries)
        assert netboot.stage(arguments) == 0


class PublishTest(unittest.TestCase):
    def setUp(self) -> None:
        self.root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        # The Netboot directory is chosen by mode, and the build directory holds the lock a push takes; point both here.
        for patcher in (
            mock.patch.object(netboot, "netboot_directory", lambda mode, architecture: str(self.root / "Netboot")),
            mock.patch.object(publish, "build_directory", lambda architecture: str(self.root)),
        ):
            patcher.start()
            self.addCleanup(patcher.stop)

    def test_manifest_names_each_file_by_role(self) -> None:
        Build(self.root, b"kernel one")
        text = (self.root / "Netboot" / netboot.MANIFEST).read_text()
        seal, files = publish.read_manifest(text)
        self.assertEqual(seal, SEAL)
        self.assertEqual([role for role, _, _, _ in files], ["loader", "kernel", "archive", "system"])
        for _, size, digest, path in files:
            contents = (self.root / "Netboot" / path).read_bytes()
            self.assertEqual(size, len(contents))
            self.assertEqual(digest, hashlib.sha256(contents).hexdigest())
        self.assertEqual(publish.write_manifest(seal, files), text)

    def test_a_kernel_change_is_a_new_build_with_the_same_seal(self) -> None:
        Build(self.root, b"kernel one")
        first = (self.root / "Netboot" / netboot.MANIFEST).read_text()
        Build(self.root, b"kernel two")
        second = (self.root / "Netboot" / netboot.MANIFEST).read_text()
        self.assertEqual(publish.read_manifest(first)[0], publish.read_manifest(second)[0])
        self.assertNotEqual(publish.build_id(first), publish.build_id(second))

    def check_destination(self, at: Path, kernels: list[bytes], keep: int) -> None:
        manifests = []
        for kernel in kernels:
            Build(self.root, kernel)
            manifests.append((self.root / "Netboot" / netboot.MANIFEST).read_text())
            self.pushed(str(at), keep)

        # A build pushed again moves to the end of the history rather than appearing twice.
        identities = [publish.build_id(text) for text in manifests]
        order = [identity for at_, identity in enumerate(identities) if identity not in identities[at_ + 1 :]]
        kept = order[-keep:]
        self.assertEqual(sorted(os.listdir(at / publish.BUILDS)), sorted(kept))
        self.assertEqual([line.split()[0] for line in (at / publish.HISTORY).read_text().splitlines()], kept)

        # The top-level manifest is the newest build's, with its paths into that build's directory, and every file it
        # names is there with the size and digest it says.
        seal, files = publish.read_manifest((at / netboot.MANIFEST).read_text())
        self.assertEqual(seal, SEAL)
        for _, size, digest, path in files:
            self.assertTrue(path.startswith(f"{publish.BUILDS}/{identities[-1]}/"))
            contents = (at / path).read_bytes()
            self.assertEqual((size, digest), (len(contents), hashlib.sha256(contents).hexdigest()))
        self.assertEqual((at / publish.BUILDS / identities[-1] / netboot.MANIFEST).read_text(), manifests[-1])

    def pushed(self, destination: str, keep: int) -> None:
        arguments = argparse.Namespace(
            mode="test", architecture="x86_64", destination=destination, keep=keep, no_build=True
        )
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(publish.push(arguments), 0)

    def test_local_push_keeps_the_newest_builds(self) -> None:
        at = self.root / "share" / "desktop"
        self.check_destination(at, [b"one", b"two", b"three", b"two"], keep=2)

    def test_pushing_the_same_build_again_keeps_one_copy(self) -> None:
        at = self.root / "share"
        self.check_destination(at, [b"one", b"one"], keep=5)

    def test_remote_push_runs_through_ssh_and_rsync(self) -> None:
        tools = self.root / "bin"
        tools.mkdir()
        for name, script in (("ssh", FAKE_SSH), ("rsync", FAKE_RSYNC)):
            path = tools / name
            path.write_text(textwrap.dedent(script))
            path.chmod(path.stat().st_mode | stat.S_IXUSR)

        # A space in the path, which the remote shell must be given quoted.
        at = self.root / "web share" / "desktop"
        with mock.patch.dict(os.environ, {"PATH": f"{tools}{os.pathsep}{os.environ['PATH']}"}):
            self.assertIsInstance(publish.destination(f"nas:{at}"), publish.Remote)
            # check_destination pushes to the path given, so name the host here.
            original = publish.destination
            with mock.patch.object(publish, "destination", lambda text: original(f"nas:{text}")):
                self.check_destination(at, [b"one", b"two", b"three"], keep=2)
                with contextlib.redirect_stdout(io.StringIO()) as output:
                    self.assertEqual(publish.list_builds(argparse.Namespace(destination=str(at))), 0)
        self.assertIn("(Install.txt)", output.getvalue())

    def test_destinations(self) -> None:
        self.assertIsInstance(publish.destination("/Volumes/web/desktop"), publish.Local)
        self.assertIsInstance(publish.destination("relative/dir"), publish.Local)
        self.assertIsInstance(publish.destination("./a:b"), publish.Local)
        remote = publish.destination("admin@nas.local:/volume1/web/desktop")
        self.assertIsInstance(remote, publish.Remote)
        self.assertEqual((remote.host, remote.root), ("admin@nas.local", "/volume1/web/desktop"))


if __name__ == "__main__":
    unittest.main()
