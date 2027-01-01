#!/usr/bin/env python3
"""Drive the production desktop under QEMU the way a person would: wait for the console, type, click, resize the
display and photograph it. For agents and for the golden images in tools/drive/.

    tools/drive.py run   aarch64 STEPS.json [STEPS.json...]   boot, run the steps, end QEMU
    tools/drive.py start aarch64                              boot and keep the machine for later steps
    tools/drive.py steps aarch64 STEPS.json                   run steps against the started machine
    tools/drive.py stop  aarch64                              end it

`run` builds out/<arch>/production as tools/run.py does, boots it with no window, runs every step file in order, and
ends QEMU however the steps went. `start` builds and boots the same way and keeps the machine in a background process,
so one step file can take a screenshot and the next can click on what it showed. That process ends QEMU on `stop`, after
--idle seconds without steps (600 by default), or when it is signalled. Either way the console is in
out/<arch>/production/drive.log, and the directory is claimed as tools/run.py claims it, so a second machine cannot
share its volumes. A step file named `-` is read from standard input.

A step file is a JSON list of steps, each an object with one action:

    {"wait": "Desktop shell is ready", "timeout": 180}   until the console shows this text, which must come after
                                                         what the previous wait matched. Fails early when the console
                                                         shows a panic or a crash. timeout is seconds (default 180)
    {"type": "ls /User\\n"}                               type text: US keyboard characters, \\n for Enter, \\t for Tab
    {"key": "meta-spc"}                                  press keys together: QEMU qcode names joined by "-", plus
                                                         the aliases meta, super, ctrl, enter, space, escape and
                                                         single characters ("ctrl-c", "shift-tab", "meta-q"),
                                                         and fn with --mac ("fn-f1")
    {"key": "meta", "hold": 2}                           hold them down this many seconds rather than 0.03; the
                                                         steps after it run while they are held
    {"click": [x, y], "button": "left", "count": 1}      move to a pixel and click; button left, right, middle, back or
                                                         forward (a mouse's side buttons), and count 2 for a
                                                         double click
    {"move": [x, y]}                                     move the pointer there
    {"nudge": [dx, dy]}                                  move the pointer by this much, for a machine started
                                                         with --relative-pointer, whose mouse reports
                                                         motion; the compositor may accelerate it
    {"drag": [[x, y], [x, y]], "button": "left"}         press at the first pixel and release at the second
    {"press": [x, y], "button": "left"}                  move to a pixel and press, holding the button
    {"release": [x, y], "button": "left"}                move there in steps from where the pointer last went, as
                                                         drag does, and let go: with press, a drag the steps
                                                         between can move and photograph while it is held
    {"wheel": [x, y], "notches": 1}                      move to a pixel and turn the wheel this many notches,
                                                         toward the end of what is there, or with a negative
                                                         number toward its start (default 1)
    {"resize": [width, height], "head": 0}               ask an output for this size, through its VNC server, and
                                                         wait until the guest has taken it. head is the output,
                                                         counted from 0 (default 0)
    {"plug": [width, height], "head": 1}                 plug a display of this size into an output, without
                                                         waiting: the guest decides whether to light it. QEMU
                                                         shows an output --outputs added only once one is
    {"unplug": 1}                                        take an output's display away, as unplugging a monitor
                                                         does; plug or resize puts one back
    {"screenshot": "shot.png", "head": 0}                write an output's picture as a PNG; a relative path is
                                                         from the directory tools/drive.py was run in
    {"golden": "desktop", "ignore": [[x, y, w, h]],      compare an output (head, default 0) with
     "timeout": 10, "head": 0}                           tools/drive/golden/<name>.png outside
                                                         the ignored rectangles, until it matches or timeout seconds
                                                         pass (default 10). A channel may differ by one level.
                                                         --update writes the screen as it is instead. See
                                                         tools/drive/README.md
    {"touch": [[x, y], [x, y]], "fingers": 1,            with --mac, put fingers side by side on the touchpad, the
     "press": false, "seconds": 0.2}                     first at the first place, and slide them to the second in
                                                         this time; press holds the button down meanwhile. Places
                                                         are in millimeters on its 160x100 surface
    {"lid": "shut"}                                      with --mac, shut the lid, or with "open" open it
    {"charger": false}                                   with --mac, take the charger away, or with true connect it
    {"power_button": true}                               with --mac, press the power button and let it go
    {"usb_port": "out"}                                  with --mac, take the plug out of the USB-C port, or put it
                                                         "in", "flipped" the other way up, or a "charger" in. What
                                                         is on the port is the same each time
    {"monitor": true}                                    with --mac, plug a monitor into the HDMI port, or with
                                                         false take it out. Its picture cannot be photographed
    {"sleep": 2}                                         wait this many seconds
    {"link": false}                                      take the network's cable out, or with true put it back:
                                                         QEMU's set_link on the machine's network, net0

Pixels are the display's, with the origin at the top left, so a screenshot shows where to click. The machine boots at
the size the build gives the display unless --size gives another; 1280x800 makes screenshots a quarter of the size.
--outputs N gives the virtio GPU N outputs, each with a VNC server of its own; the pointer's positions are the first
output's. --audio-device attaches sound controllers as tools/run.py's does, playing into a silent backend, so
--audio-device virtio,virtio gives the volume two outputs to choose between.
Keys and clicks go to whatever has them when they arrive, so wait for what is meant to receive them: a key typed before
a program's window is ready reaches another.

--graphics vulkan gives the guest a Venus GPU, as tools/run.py --graphics vulkan does, for programs that draw with
Vulkan. Its display gives QMP no picture, so the screenshot and golden steps fail with it. On Linux the VNC server in
/tmp/desktop-drive-*/vnc.sock shows it. On macOS it boots the UTM machine, which keys and the pointer reach as they
reach ordinary QEMU, but which has no VNC server, so the resize, plug and unplug steps fail as well; see
tools/utm/README.md.

--mac boots the aarch64 build on the stand-in for a MacBook Pro tools/run.py --mac uses, with its panel, keyboard and
touchpad (tools/macmodel/README.md). Keys go to that keyboard and touch steps to that touchpad, and the click and move
steps to a USB tablet. The steps that change displays fail, and so does --size.

"Desktop shell is ready" in the log is how to know the desktop is up. Writes the guest made in the last few seconds
before QEMU ends may not reach Data.img; --fresh starts from the data volume the build made. --encrypt PASSWORD
encrypts Data.img under PASSWORD first, if it is in the clear, so the machine asks for it at boot before the desktop
starts; "Asking for the password" in the log is how to know it is asking (services/lock.md). --volume IMAGE attaches
another volume, as an NVMe drive. One made with mkdesktopfs.py --user-volume has the machine ask which user volume to
start with, which "Asking for the user volume" in the log says. --usb IMAGE attaches an image as a USB disk. The lock
screen goes dark after a minute, and the key or click that lights it again does nothing else. --tpm gives the machine a
TPM through swtpm, as tools/run.py --tpm does, whose state is kept in out/<arch>/production/tpm until --fresh.
--private-network SOCKET puts the machine on a network another QEMU serves at SOCKET, a Unix socket it listens on with
-netdev stream,server=on, so the two machines reach each other and neither this machine nor its networks.
--bluetooth gives it the Bluetooth controller, mouse and keyboard the test suite pairs with, a gamepad, headphones,
and a phone that broadcasts what it is told to, as one offering a passkey does, simulated on this machine
(drivers/bluetooth.md#testing-under-qemu), which the bar's Bluetooth item or `bt pair` in a Terminal pairs with;
drive-server.log beside drive.log names the ports their control connections listen on, whose commands each
script in tools/bluetooth describes. --camera plugs in the suite's simulated cameras
(drivers/camera.md#testing-under-qemu), with the port of their control connection in drive-server.log too."""

from __future__ import annotations

import argparse
import codecs
import json
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from contextlib import suppress

import macmodel
import run
from layout import ARCHITECTURES, ROOT, build_directory, output_directory
from utm_runtime import Unavailable

MODE = "production"

GOLDEN = os.path.join(ROOT, "tools", "drive", "golden")

# What a wait step looks for by default, and how long it gives the console.
WAIT_SECONDS = 180.0

# How long a resize may take to reach the screen.
RESIZE_SECONDS = 15.0

# How long the Mac model may take to draw its screen.
DRAW_SECONDS = 15.0

# How long a golden step waits for the screen to match.
GOLDEN_SECONDS = 10.0

# How far a channel may differ from a golden's. The two architectures round some of the bar's gradient differently by
# one level, which nobody could see.
TOLERANCE = 1

# How long a typed or pressed key is held down, and the pause after each typed character.
KEY_HOLD = 0.03
KEY_GAP = 0.04

# The background machine's record, in the mode's directory: its process and control socket.
SESSION = "drive.json"

# Characters by the key that types them, without and with Shift, on a US layout.
PLAIN = {character: character for character in "abcdefghijklmnopqrstuvwxyz0123456789"}
PLAIN.update(
    {
        " ": "spc",
        "\n": "ret",
        "\t": "tab",
        "-": "minus",
        "=": "equal",
        "/": "slash",
        ".": "dot",
        ",": "comma",
        ";": "semicolon",
        "'": "apostrophe",
        "[": "bracket_left",
        "]": "bracket_right",
        "\\": "backslash",
        "`": "grave_accent",
    }
)
SHIFTED = {character.upper(): character for character in "abcdefghijklmnopqrstuvwxyz"}
SHIFTED.update(
    {
        "!": "1",
        "@": "2",
        "#": "3",
        "$": "4",
        "%": "5",
        "^": "6",
        "&": "7",
        "*": "8",
        "(": "9",
        ")": "0",
        "_": "minus",
        "+": "equal",
        ":": "semicolon",
        '"': "apostrophe",
        "<": "comma",
        ">": "dot",
        "?": "slash",
        "{": "bracket_left",
        "}": "bracket_right",
        "|": "backslash",
        "~": "grave_accent",
    }
)
ALIASES = {
    "meta": "meta_l",
    "super": "meta_l",
    "control": "ctrl",
    "enter": "ret",
    "return": "ret",
    "space": "spc",
    "escape": "esc",
}

# Each action, and the other keys its step may have.
ACTIONS = {
    "wait": {"timeout"},
    "type": set(),
    "key": {"hold"},
    "click": {"button", "count"},
    "move": set(),
    "nudge": set(),
    "drag": {"button"},
    "press": {"button"},
    "release": {"button"},
    "wheel": {"notches"},
    "resize": {"head"},
    "plug": {"head"},
    "unplug": set(),
    "screenshot": {"head"},
    "golden": {"ignore", "timeout", "head"},
    "touch": {"fingers", "press", "seconds"},
    "lid": set(),
    "charger": set(),
    "power_button": set(),
    "usb_port": set(),
    "monitor": set(),
    "sleep": set(),
    "link": set(),
}


class StepError(Exception):
    pass


# The buttons a step names, as QEMU names them: a mouse's side buttons are its side and extra.
BUTTONS = {"left": "left", "right": "right", "middle": "middle", "back": "side", "forward": "extra"}


def button_of(step) -> str:
    name = step.get("button", "left")
    if name not in BUTTONS:
        raise StepError("button is left, right, middle, back or forward")
    return BUTTONS[name]


def action_of(step) -> str:
    if not isinstance(step, dict):
        raise StepError("a step is a JSON object")
    actions = ["touch"] if "touch" in step else [key for key in step if key in ACTIONS]
    if len(actions) != 1:
        raise StepError("a step has exactly one of " + ", ".join(ACTIONS))
    action = actions[0]
    unknown = set(step) - {action} - ACTIONS[action]
    if unknown:
        raise StepError(action + " takes no " + ", ".join(sorted(unknown)))
    return action


def load_steps(path: str) -> list[dict]:
    """A step file's steps, checked, with screenshot paths made absolute while the caller's directory is known."""
    try:
        if path == "-":
            steps = json.load(sys.stdin)
        else:
            with open(path, encoding="utf-8") as source:
                steps = json.load(source)
    except (OSError, ValueError) as error:
        raise SystemExit(path + ": " + str(error)) from None
    if not isinstance(steps, list):
        raise SystemExit(path + ": a step file is a JSON list of steps")
    for step in steps:
        try:
            if action_of(step) == "screenshot":
                step["screenshot"] = os.path.abspath(step["screenshot"])
        except StepError as error:
            raise SystemExit(path + ": " + json.dumps(step) + ": " + str(error)) from None
    return steps


def key_codes(text: str) -> list[str]:
    codes = []
    for name in text.split("-") if len(text) > 1 else [text]:
        lowered = name.lower()
        if lowered in ALIASES:
            codes.append(ALIASES[lowered])
        elif len(name) == 1 and name in PLAIN:
            codes.append(PLAIN[name])
        elif len(name) > 1:
            codes.append(lowered)
        else:
            raise StepError("no key types " + repr(name) + " on its own; name it as shift-" + SHIFTED.get(name, "?"))
    return codes


def shown(path: str) -> str:
    """A path as short as it can be put: from the current directory if it is under it."""
    relative = os.path.relpath(path)
    return path if relative.startswith("..") else relative


def point(value) -> tuple[int, int]:
    if not (isinstance(value, list) and len(value) == 2 and all(isinstance(item, int) for item in value)):
        raise StepError("a point is [x, y] in whole pixels")
    return value[0], value[1]


# Images. QEMU writes the screen as a PPM; the goldens and screenshots are PNGs, read and written here since the tools'
# Python has no imaging library.


def read_ppm(path: str) -> tuple[int, int, bytes]:
    with open(path, "rb") as source:
        data = source.read()
    fields = []
    at = 0
    while len(fields) < 4:
        while data[at : at + 1].isspace():
            at += 1
        start = at
        while not data[at : at + 1].isspace():
            at += 1
        fields.append(data[start:at])
    if fields[0] != b"P6" or fields[3] != b"255":
        raise StepError("QEMU wrote a screen this cannot read")
    width, height = int(fields[1]), int(fields[2])
    return width, height, data[at + 1 : at + 1 + width * height * 3]


def write_png(path: str, width: int, height: int, rgb: bytes) -> None:
    """8-bit RGB with every row unfiltered, which suits a desktop's flat colors and is the fastest form to read."""
    stride = width * 3
    raw = b"".join(b"\x00" + rgb[row * stride : (row + 1) * stride] for row in range(height))

    def chunk(kind: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    with open(path, "wb") as into:
        into.write(b"\x89PNG\r\n\x1a\n")
        into.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        into.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        into.write(chunk(b"IEND", b""))


def read_png(path: str) -> tuple[int, int, bytes]:
    """8-bit RGB or RGBA without interlacing, the forms a golden is written in or an image editor would keep it in."""
    with open(path, "rb") as source:
        data = source.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise StepError(path + " is not a PNG")
    at = 8
    compressed = []
    header = None
    while at < len(data):
        (length,) = struct.unpack(">I", data[at : at + 4])
        kind = data[at + 4 : at + 8]
        body = data[at + 8 : at + 8 + length]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            compressed.append(body)
        at += 12 + length
    width, height, depth, color, _, _, interlace = header
    if depth != 8 or color not in (2, 6) or interlace:
        raise StepError(path + " is not 8-bit RGB or RGBA without interlacing")
    channels = 3 if color == 2 else 4
    stride = width * channels
    raw = zlib.decompress(b"".join(compressed))
    previous = bytearray(stride)
    rows = []
    for row in range(height):
        kind = raw[row * (stride + 1)]
        line = bytearray(raw[row * (stride + 1) + 1 : (row + 1) * (stride + 1)])
        if kind == 2:
            line = bytearray((a + b) & 0xFF for a, b in zip(line, previous))
        elif kind != 0:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                up = previous[i]
                corner = previous[i - channels] if i >= channels else 0
                if kind == 1:
                    line[i] = (line[i] + left) & 0xFF
                elif kind == 3:
                    line[i] = (line[i] + (left + up) // 2) & 0xFF
                else:
                    guess = left + up - corner
                    a, b, c = abs(guess - left), abs(guess - up), abs(guess - corner)
                    line[i] = (line[i] + (left if a <= b and a <= c else up if b <= c else corner)) & 0xFF
        rows.append(bytes(line))
        previous = line
    pixels = b"".join(rows)
    if channels == 4:
        pixels = b"".join(pixels[i : i + 3] for i in range(0, len(pixels), 4))
    return width, height, pixels


def differences(
    width: int, height: int, expected: bytes, actual: bytes, ignore: list[tuple[int, int, int, int]]
) -> list[tuple[int, int]]:
    """The pixels outside the ignored rectangles that differ by more than TOLERANCE in a channel."""
    stride = width * 3
    found = []
    for y in range(height):
        start = y * stride
        if expected[start : start + stride] == actual[start : start + stride]:
            continue
        skipped = [(x, x + w) for x, top, w, h in ignore if top <= y < top + h]
        for x in range(width):
            at = start + x * 3
            if any(abs(expected[at + i] - actual[at + i]) > TOLERANCE for i in range(3)) and not any(
                a <= x < b for a, b in skipped
            ):
                found.append((x, y))
    return found


def rectangles(value) -> list[tuple[int, int, int, int]]:
    if not isinstance(value, list) or not all(
        isinstance(item, list) and len(item) == 4 and all(isinstance(number, int) for number in item) for item in value
    ):
        raise StepError("ignore is a list of [x, y, width, height] rectangles")
    return [tuple(item) for item in value]


class Machine:
    """One production machine under QEMU, with no window: its console read into drive.log, QMP for input and screens,
    and a VNC server on a private socket for resizing."""

    def __init__(self, architecture: str, arguments) -> None:
        self.architecture = architecture
        self.directory = output_directory(architecture, MODE)
        self.update = False
        self.lock = run.claim(self.directory)
        self.private = tempfile.mkdtemp(prefix="desktop-drive-")
        self.process = None
        self.qmp = None
        self.qmp_lock = threading.Lock()
        self.releases: list[threading.Timer] = []
        self.log = None
        try:
            self.boot(arguments)
        except BaseException:
            self.end()
            raise

    def boot(self, arguments) -> None:
        self.mac = arguments.mac
        self.held: set[str] = set()
        command = run.qemu_command(self.directory, self.mac)
        self.size = (macmodel.SCREEN_WIDTH, macmodel.SCREEN_HEIGHT) if self.mac else configured_size(command)
        if arguments.size:
            self.size = set_size(command, arguments.size)
        self.outputs = arguments.outputs
        if self.outputs != 1:
            run.set_outputs(command, self.outputs)
        if arguments.relative_pointer:
            run.use_relative_pointer(command)
        if arguments.memory:
            run.set_memory(command, arguments.memory)
        if arguments.forward:
            command = run.forward_ports(command, arguments.forward)
        if arguments.private_network:
            command = run.use_private_network(command, os.path.abspath(arguments.private_network))
        for index, image in enumerate(arguments.volume):
            command += [
                "-drive",
                f"if=none,format=raw,id=volume{index},discard=unmap,file={os.path.abspath(image)}",
                "-device",
                f"nvme,drive=volume{index},serial=volume{index}",
            ]
        for index, image in enumerate(arguments.usb):
            command += [
                "-drive",
                f"if=none,format=raw,id=usb{index},file={os.path.abspath(image)}",
                "-device",
                f"usb-storage,bus=xhci.0,drive=usb{index},serial=usb{index},removable=on",
            ]
        if arguments.tpm:
            command = run.add_tpm(command, self.architecture, run.start_tpm(self.directory, True), arguments.tpm)
        if arguments.bluetooth:
            started = run.start_bluetooth(self.directory)
            if not started:
                raise SystemExit("RootCanal and Bumble could not be installed.")
            command = run.add_bluetooth(command, started[0], False)
            listening = ", ".join(f"the {name} on {port}" for name, port in zip(run.PERIPHERALS, started[1:]))
            print(f"The simulated Bluetooth peripherals listen for control: {listening}.", flush=True)
        if arguments.camera:
            cameras = run.start_usb(self.directory, command[0], "cameras")
            if not cameras:
                raise SystemExit("This QEMU has no usb-redir, which the simulated cameras need.")
            command = run.add_cameras(command, cameras)
            print(f"The simulated cameras listen for control on {cameras[-1]}.", flush=True)
        if arguments.audio_device:
            run.attach_audio(
                command,
                self.architecture,
                "none",
                run.audio_controllers(arguments.audio_device, self.architecture),
                microphone=True,
            )
        self.qmp_path = os.path.join(self.private, "qmp.sock")
        self.vnc_path = os.path.join(self.private, "vnc.sock")
        vulkan = arguments.graphics == "vulkan"
        self.utm = vulkan and sys.platform == "darwin"
        command += ["-display", "none", "-qmp", "unix:" + self.qmp_path + ",server=on,wait=off"]
        if not self.utm and not self.mac:
            command += ["-vnc", "unix:" + self.vnc_path]
            for head in range(1, self.outputs):
                command += ["-vnc", f"unix:{self.vnc_for(head)},id=head{head},display={run.GPU_ID},head={head}"]
        run.set_command_line(self.directory, command, arguments.command_line)
        if self.mac:
            memory = macmodel.megabytes(command[command.index("-m") + 1]) * 0x100000
            self.pixels = macmodel.screen_address(memory)
            command = macmodel.convert(command, self.directory, True)
        environment = None
        if vulkan:
            runtime = run.graphics_runtime(build_directory(self.architecture), self.architecture)
            try:
                runtime.build()
                print(runtime.probe(), flush=True)
            except (Unavailable, OSError, subprocess.SubprocessError) as error:
                raise SystemExit(f"Vulkan host unavailable: {error}") from error
            command = runtime.command(command, os.path.join(self.private, "spice.sock"))
            environment = runtime.environment()

        self.log_path = os.path.join(self.directory, "drive.log")
        self.log = open(self.log_path, "w", encoding="utf-8")  # noqa: SIM115
        self.transcript = ""
        self.cursor = 0
        self.process = subprocess.Popen(
            command,
            cwd=self.directory,
            env=environment,
            stdin=subprocess.PIPE if self.mac else subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        threading.Thread(target=self.read_console, args=(self.process.stdout, self.log), daemon=True).start()
        self.qmp = run.Qmp(self.qmp_path, time.monotonic() + 30.0)

    def read_console(self, stream, log) -> None:
        decoder = codecs.getincrementaldecoder("utf-8")("replace")
        with suppress(OSError, ValueError):
            while data := os.read(stream.fileno(), 65536):
                text = decoder.decode(data)
                log.write(text)
                log.flush()
                self.transcript += text

    def end(self) -> None:
        """Ends QEMU, which writes nothing more to the volumes once it is gone, and releases the directory."""
        for release in self.releases:
            release.cancel()
        with self.qmp_lock:
            if self.qmp is not None:
                self.qmp.close()
                self.qmp = None
        if self.process is not None:
            run.stop(self.process)
            self.process = None
        if self.log is not None:
            self.log.close()
            self.log = None
        shutil.rmtree(self.private, ignore_errors=True)
        if self.lock is not None:
            self.lock.close()
            self.lock = None

    def running(self) -> bool:
        return self.process is not None and self.process.poll() is None

    def console_tail(self, lines: int = 15) -> str:
        return "\n".join(self.transcript.rstrip("\n").split("\n")[-lines:])

    # Steps.

    def step(self, step: dict) -> str:
        """Performs one step and returns what to report about it, or raises StepError."""
        if not self.running():
            raise StepError("QEMU has exited")
        action = action_of(step)
        value = step[action]
        return getattr(self, "do_" + action)(value, step) or ""

    def do_wait(self, text, step) -> str:
        if not isinstance(text, str) or not text:
            raise StepError("wait takes the text to wait for")
        deadline = time.monotonic() + float(step.get("timeout", WAIT_SECONDS))
        while True:
            transcript = self.transcript
            found = transcript.find(text, self.cursor)
            if found >= 0:
                self.cursor = found + len(text)
                return ""
            failure = run.FAILURE.search(transcript, self.cursor)
            if failure:
                raise StepError("the console shows " + repr(failure.group(0)) + " first")
            if not self.running():
                raise StepError("QEMU exited first")
            if time.monotonic() >= deadline:
                raise StepError("not on the console after " + str(step.get("timeout", WAIT_SECONDS)) + " seconds")
            time.sleep(0.1)

    def command(self, name: str, arguments: dict | None = None) -> None:
        """Sends a QMP command. A held key's release comes from a timer thread, so commands take turns."""
        with self.qmp_lock:
            if self.qmp is None:
                raise StepError("QEMU has exited")
            self.qmp.execute(name, arguments)

    def send_report(self, line: bytes) -> None:
        """Sends what the modeled keyboard, touchpad or SMC reports, through the machine's serial port."""
        with self.qmp_lock:
            if self.process is None:
                raise StepError("QEMU has exited")
            self.process.stdin.write(line)
            self.process.stdin.flush()

    def key_event(self, code: str, down: bool) -> None:
        if self.mac:
            held = self.held | {code} if down else self.held - {code}
            try:
                self.send_report(macmodel.key_report(held))
            except KeyError:
                raise StepError("the modeled keyboard has no key " + code) from None
            self.held = held
            return
        self.command(
            "input-send-event",
            {"events": [{"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": code}}}]},
        )

    def press_keys(self, codes: list[str]) -> None:
        for code in codes:
            self.key_event(code, True)

    def release_keys(self, codes: list[str]) -> None:
        for code in reversed(codes):
            self.key_event(code, False)

    def send_keys(self, codes: list[str]) -> None:
        # Each press and release goes to the guest as it is sent, timed here rather than by QEMU's send-key. That
        # queues them behind delays of its own and drops what arrives once 50 are waiting, which a long typed line
        # overruns, losing keys and leaving Shift up or down partway through.
        self.press_keys(codes)
        time.sleep(KEY_HOLD)
        self.release_keys(codes)

    def do_type(self, text, step) -> str:
        if not isinstance(text, str):
            raise StepError("type takes text")
        chords = []
        for character in text:
            if character in PLAIN:
                chords.append([PLAIN[character]])
            elif character in SHIFTED:
                chords.append(["shift", SHIFTED[character]])
            else:
                raise StepError("no key on a US keyboard types " + repr(character))
        for codes in chords:
            self.send_keys(codes)
            time.sleep(KEY_GAP)
        return ""

    def do_key(self, text, step) -> str:
        if not isinstance(text, str) or not text:
            raise StepError("key takes key names joined by -")
        codes = key_codes(text)
        if "hold" not in step:
            self.send_keys(codes)
            return ""
        hold = step["hold"]
        if isinstance(hold, bool) or not isinstance(hold, (int, float)) or not 0 < hold <= 10:
            raise StepError("hold is seconds, more than 0 and at most 10")
        self.press_keys(codes)
        release = threading.Timer(hold, self.release_held, args=(codes,))
        release.daemon = True
        self.releases.append(release)
        release.start()
        return ""

    def release_held(self, codes: list[str]) -> None:
        with suppress(StepError, OSError, ConnectionError, RuntimeError):
            self.release_keys(codes)

    def pointer(self, x: int, y: int) -> None:
        width, height = self.size
        if not (0 <= x < width and 0 <= y < height):
            raise StepError(f"({x}, {y}) is off the {width}x{height} screen")

        # The tablet's axes run from 0 to 32767 over the whole screen, and the compositor takes the pixel as
        # value * size / 32768, rounding down: the smallest value that rounds down to x.
        def scaled(position: int, size: int) -> int:
            return min(32767, (position * 32768 + size - 1) // size)

        self.command(
            "input-send-event",
            {
                "events": [
                    {"type": "abs", "data": {"axis": "x", "value": scaled(x, width)}},
                    {"type": "abs", "data": {"axis": "y", "value": scaled(y, height)}},
                ]
            },
        )
        self.at = (x, y)
        time.sleep(0.03)

    def arrive(self, x: int, y: int) -> None:
        """Moves to a pixel by way of a neighbor. A move to where the pointer already is delivers no motion, so the
        window under it would stay whatever was there when it last moved."""
        self.pointer(x + 1 if x + 1 < self.size[0] else x - 1, y)
        self.pointer(x, y)

    def button(self, name: str, down: bool) -> None:
        self.command("input-send-event", {"events": [{"type": "btn", "data": {"down": down, "button": name}}]})
        time.sleep(0.04)

    def do_click(self, value, step) -> str:
        x, y = point(value)
        name = button_of(step)
        self.arrive(x, y)
        for _ in range(int(step.get("count", 1))):
            self.button(name, True)
            self.button(name, False)
        return ""

    def do_nudge(self, value, step) -> str:
        if not (isinstance(value, list) and len(value) == 2 and all(isinstance(each, int) for each in value)):
            raise StepError("nudge takes [dx, dy]")
        events = [{"type": "rel", "data": {"axis": axis, "value": delta}} for axis, delta in zip(("x", "y"), value)]
        self.command("input-send-event", {"events": events})
        return ""

    def do_move(self, value, step) -> str:
        self.arrive(*point(value))
        return ""

    def do_drag(self, value, step) -> str:
        if not (isinstance(value, list) and len(value) == 2):
            raise StepError("drag takes [[x, y], [x, y]]")
        (x0, y0), (x1, y1) = point(value[0]), point(value[1])
        name = button_of(step)
        self.arrive(x0, y0)
        self.button(name, True)
        for index in range(1, 11):
            self.pointer(x0 + (x1 - x0) * index // 10, y0 + (y1 - y0) * index // 10)
        self.button(name, False)
        return ""

    def do_press(self, value, step) -> str:
        x, y = point(value)
        self.arrive(x, y)
        self.button(button_of(step), True)
        return ""

    def do_release(self, value, step) -> str:
        x1, y1 = point(value)
        x0, y0 = getattr(self, "at", (x1, y1))
        for index in range(1, 11):
            self.pointer(x0 + (x1 - x0) * index // 10, y0 + (y1 - y0) * index // 10)
        self.button(button_of(step), False)
        return ""

    def do_wheel(self, value, step) -> str:
        x, y = point(value)
        notches = step.get("notches", 1)
        if not isinstance(notches, int) or not notches:
            raise StepError("notches is a whole number other than 0")
        self.arrive(x, y)
        for _ in range(abs(notches)):
            self.button("wheel-down" if notches > 0 else "wheel-up", True)
            self.button("wheel-down" if notches > 0 else "wheel-up", False)
        return ""

    def do_touch(self, value, step) -> str:
        if not self.mac:
            raise StepError("only --mac gives the machine a touchpad")
        if not (isinstance(value, list) and len(value) == 2):
            raise StepError("touch takes [[x, y], [x, y]]")
        (x0, y0), (x1, y1) = point(value[0]), point(value[1])
        fingers = step.get("fingers", 1)
        seconds = step.get("seconds", 0.2)
        if not isinstance(fingers, int) or not 1 <= fingers <= 5:
            raise StepError("fingers is from 1 to 5")
        if not isinstance(seconds, (int, float)) or not 0 < seconds <= 10:
            raise StepError("seconds is more than 0 and at most 10")

        # A report every 10 ms, near what the touchpad sends, with the fingers 20 mm apart.
        reports = max(2, round(seconds * 100))
        pressed = bool(step.get("press", False))
        for index in range(reports):
            x, y = (100 * (a + (b - a) * index / (reports - 1)) for a, b in ((x0, x1), (y0, y1)))
            places = [(round(x) + 2000 * finger, round(y)) for finger in range(fingers)]
            self.send_report(macmodel.touch_report(places, pressed))
            time.sleep(0.01)
        self.send_report(macmodel.touch_report([], False))
        time.sleep(0.05)
        return ""

    def tell_smc(self, keys: dict[str, int], *notices: int) -> str:
        if not self.mac:
            raise StepError("only --mac gives the machine an SMC")
        for name, value in keys.items():
            self.send_report(macmodel.key_change(name, value))
        for what in notices:
            self.send_report(macmodel.notice(what))
        return ""

    def do_lid(self, value, step) -> str:
        if value not in ("open", "shut"):
            raise StepError('lid is "open" or "shut"')
        shut = value == "shut"
        return self.tell_smc({"MSLD": shut}, 0x72030000 | shut << 8)

    def do_charger(self, value, step) -> str:
        if not isinstance(value, bool):
            raise StepError("charger is true or false")
        keys = (
            {"B0AC": 3000, "B0TE": 0xFFFF, "B0TF": 80}
            if value
            else {"B0AC": -950 & 0xFFFF, "B0TE": 325, "B0TF": 0xFFFF}
        )
        return self.tell_smc({"CHIS": value, **keys}, 0x71130000)

    def do_power_button(self, value, step) -> str:
        return self.tell_smc({}, 0x72010101, 0x72010100)

    def do_usb_port(self, value, step) -> str:
        if not self.mac:
            raise StepError("only --mac gives the machine a USB-C port")
        if value not in macmodel.PLUGS:
            raise StepError("usb_port is one of " + ", ".join(macmodel.PLUGS))
        self.send_report(macmodel.plug_change(value))
        return ""

    def do_monitor(self, value, step) -> str:
        if not self.mac:
            raise StepError("only --mac gives the machine an HDMI port; plug and unplug are for other outputs")
        if not isinstance(value, bool):
            raise StepError("monitor is true or false")
        self.send_report(macmodel.monitor_change(value))
        return ""

    def do_sleep(self, value, step) -> str:
        if not isinstance(value, (int, float)) or value < 0:
            raise StepError("sleep takes seconds")
        time.sleep(value)
        return ""

    def do_link(self, value, step) -> str:
        if not isinstance(value, bool):
            raise StepError("link takes true or false")
        self.command("set_link", {"name": "net0", "up": value})
        return ""

    def vnc_for(self, head: int) -> str:
        return self.vnc_path if head == 0 else os.path.join(self.private, f"vnc-{head}.sock")

    def head_of(self, step: dict) -> int:
        head = step.get("head", 0)
        if not isinstance(head, int) or isinstance(head, bool) or not 0 <= head < self.outputs:
            raise StepError(f"head is an output from 0 to {self.outputs - 1}; --outputs adds more")
        return head

    def screen(self, head: int = 0) -> tuple[int, int, bytes]:
        if self.utm:
            raise StepError("the UTM machine's display gives QMP no picture")
        path = os.path.join(self.private, "screen.ppm")
        if self.mac:
            width, height = self.size
            drawn = self.read_memory(self.pixels + macmodel.SCREEN_DRAWN, 8)
            self.send_report(macmodel.DRAW)
            deadline = time.monotonic() + DRAW_SECONDS
            while self.read_memory(self.pixels + macmodel.SCREEN_DRAWN, 8) == drawn:
                if time.monotonic() >= deadline:
                    raise StepError("the model did not draw its screen")
                time.sleep(0.05)
            return width, height, macmodel.picture(self.read_memory(self.pixels, width * height * 4))
        arguments = {"filename": path}
        if self.outputs != 1:
            arguments |= {"device": run.GPU_ID, "head": head}
        self.command("screendump", arguments)
        width, height, rgb = read_ppm(path)
        os.remove(path)
        if head == 0:
            self.size = (width, height)
        return width, height, rgb

    def read_memory(self, address: int, size: int) -> bytes:
        path = os.path.join(self.private, "memory")
        self.command("pmemsave", {"val": address, "size": size, "filename": path})
        with open(path, "rb") as source:
            contents = source.read()
        os.remove(path)
        return contents

    def do_screenshot(self, path, step) -> str:
        if not isinstance(path, str) or not path.endswith(".png"):
            raise StepError("screenshot takes a path ending in .png")
        width, height, rgb = self.screen(self.head_of(step))
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        write_png(path, width, height, rgb)
        return f"{width}x{height}"

    def do_resize(self, value, step) -> str:
        width, height = point(value)
        if width < 64 or height < 64:
            raise StepError("too small a screen")
        if self.utm or self.mac:
            raise StepError("this machine has no VNC server to ask for a size")
        head = self.head_of(step)
        run.request_size(self.vnc_for(head), width, height)
        deadline = time.monotonic() + RESIZE_SECONDS
        while (shown_size := self.screen(head)[:2]) != (width, height):
            if time.monotonic() >= deadline:
                raise StepError(f"the screen is still {shown_size[0]}x{shown_size[1]}")
            time.sleep(0.25)
        return ""

    def do_plug(self, value, step) -> str:
        width, height = point(value)
        if width < 64 or height < 64:
            raise StepError("too small a screen")
        if self.utm or self.mac:
            raise StepError("this machine has no VNC server to plug an output in through")
        run.request_size(self.vnc_for(self.head_of(step)), width, height)
        return ""

    def do_unplug(self, value, step) -> str:
        """A size of nothing, which QEMU passes to the guest as the output's display going away.

        QEMU passes a size on only when it differs from the last one asked for, and the first output starts with none
        asked for, which is a size of nothing already; so that output is first asked for the size it has."""
        if self.utm or self.mac:
            raise StepError("this machine has no VNC server to unplug an output through")
        head = self.head_of({"head": value})
        if head == 0:
            run.request_size(self.vnc_for(head), *self.screen(0)[:2])
        run.request_size(self.vnc_for(head), 0, 0)
        return ""

    def do_golden(self, name, step) -> str:
        if not isinstance(name, str) or not re.fullmatch(r"[a-z0-9-]+", name):
            raise StepError("golden takes a name of lowercase letters, digits and hyphens")
        ignore = rectangles(step.get("ignore", []))
        path = os.path.join(GOLDEN, name + ".png")
        deadline = time.monotonic() + float(step.get("timeout", GOLDEN_SECONDS))
        if self.update:
            width, height, actual = self.screen(self.head_of(step))
            os.makedirs(GOLDEN, exist_ok=True)
            write_png(path, width, height, actual)
            return "wrote " + shown(path)
        if not os.path.exists(path):
            raise StepError(shown(path) + " does not exist; --update writes it")
        golden_width, golden_height, expected = read_png(path)

        # Compared until it matches, so a step need not guess how long the screen takes to settle.
        while True:
            width, height, actual = self.screen(self.head_of(step))
            found = None
            if (width, height) == (golden_width, golden_height):
                found = differences(width, height, expected, actual, ignore)
                if not found:
                    return ""
            if time.monotonic() >= deadline:
                break
            time.sleep(0.25)
        if found is None:
            raise StepError(f"the screen is {width}x{height} and the golden {golden_width}x{golden_height}")

        # The screen as it was, and the same with every differing pixel magenta, beside the console log.
        kept = os.path.join(self.directory, "golden")
        os.makedirs(kept, exist_ok=True)
        write_png(os.path.join(kept, name + ".png"), width, height, actual)
        marked = bytearray(actual)
        for x, y in found:
            marked[(y * width + x) * 3 : (y * width + x) * 3 + 3] = b"\xff\x00\xff"
        write_png(os.path.join(kept, name + "-diff.png"), width, height, bytes(marked))
        left, top = min(x for x, _ in found), min(y for _, y in found)
        right, bottom = max(x for x, _ in found), max(y for _, y in found)
        raise StepError(
            f"{len(found)} pixels differ within [{left}, {top}, {right - left + 1}, {bottom - top + 1}]; the screen"
            f" and the differences are in {shown(kept)}"
        )

    def perform(self, steps: list[dict], report) -> bool:
        """Runs steps in order until one fails, calling report(text) for each; whether they all passed."""
        for step in steps:
            started = time.monotonic()
            try:
                note = self.step(step)
            except (StepError, RuntimeError, OSError, TimeoutError, ConnectionError) as error:
                report(f"failed {json.dumps(step)}: {error}")
                report("The console ends:\n" + self.console_tail())
                return False
            elapsed = time.monotonic() - started
            report(
                f"ok {json.dumps(step)}"
                + (f" {note}" if note else "")
                + (f" ({elapsed:.1f} s)" if elapsed >= 1 else "")
            )
        return True


def display_argument(command: list[str]) -> int:
    for index in range(1, len(command)):
        if command[index - 1] == "-device" and command[index].startswith("virtio-gpu"):
            return index
    raise SystemExit("The build's machine has no virtio GPU, whose size this sets.")


def configured_size(command: list[str]) -> tuple[int, int]:
    device = command[display_argument(command)]
    width = re.search(r"\bxres=(\d+)", device)
    height = re.search(r"\byres=(\d+)", device)
    # QEMU's own default, when the build names none.
    return (int(width[1]) if width else 1280, int(height[1]) if height else 800)


def set_size(command: list[str], size: str) -> tuple[int, int]:
    found = re.fullmatch(r"(\d+)x(\d+)", size)
    if not found:
        raise SystemExit("--size is WIDTHxHEIGHT, such as 1280x800.")
    index = display_argument(command)
    device = re.sub(r",[xy]res=\d+", "", command[index])
    command[index] = device + f",xres={found[1]},yres={found[2]}"
    return int(found[1]), int(found[2])


# The background machine.


def session_path(architecture: str) -> str:
    return os.path.join(output_directory(architecture, MODE), SESSION)


def read_session(architecture: str) -> dict | None:
    try:
        with open(session_path(architecture), encoding="utf-8") as source:
            session = json.load(source)
        os.kill(session["pid"], 0)
        return session
    except (OSError, ValueError, KeyError):
        return None


def end_on_signals() -> None:
    """Turns the signals that end a process into an exit that unwinds, so QEMU is ended on the way out."""

    def leave(number, frame):
        raise SystemExit(128 + number)

    for number in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT):
        signal.signal(number, leave)


def serve(arguments) -> int:
    """The background half of `start`: boots, then runs the step files `steps` sends until `stop`, idleness or a
    signal ends it."""
    end_on_signals()
    machine = Machine(arguments.architecture, arguments)
    control_path = os.path.join(machine.private, "control.sock")
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    listener.bind(control_path)
    listener.listen(1)
    record = session_path(arguments.architecture)
    try:
        with open(record, "w", encoding="utf-8") as into:
            json.dump({"pid": os.getpid(), "socket": control_path, "log": machine.log_path}, into)
        listener.settimeout(arguments.idle)
        while machine.running():
            try:
                connection, _ = listener.accept()
            except TimeoutError:
                print(f"Nothing came for {arguments.idle:g} seconds, so the machine was ended.", flush=True)
                return 0
            # A client that goes away mid-request, such as one interrupted, leaves the machine running for the next.
            with connection, connection.makefile("rwb") as stream, suppress(OSError, ValueError):
                request = json.loads(stream.readline())

                def report(text: str) -> None:
                    stream.write(json.dumps({"report": text}).encode("utf-8") + b"\n")
                    stream.flush()

                if request.get("stop"):
                    return 0
                machine.update = bool(request.get("update"))
                passed = machine.perform(request["steps"], report)
                stream.write(json.dumps({"passed": passed}).encode("utf-8") + b"\n")
        print("QEMU exited.", flush=True)
        return 1
    finally:
        listener.close()
        machine.end()
        with suppress(FileNotFoundError):
            os.remove(record)


def send(architecture: str, request: dict) -> int:
    session = read_session(architecture)
    if session is None:
        raise SystemExit(
            "No machine is running for " + architecture + "; tools/drive.py start " + architecture + " boots one."
        )
    connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    connection.connect(session["socket"])
    with connection, connection.makefile("rwb") as stream:
        stream.write(json.dumps(request).encode("utf-8") + b"\n")
        stream.flush()
        for line in stream:
            message = json.loads(line)
            if "report" in message:
                print(message["report"], flush=True)
            elif "passed" in message:
                return 0 if message["passed"] else 1
    if request.get("stop"):
        # The connection closes as the machine begins to end; done once the process that held QEMU is gone.
        deadline = time.monotonic() + 30.0
        while read_session(architecture) is not None and time.monotonic() < deadline:
            time.sleep(0.1)
        print("QEMU has ended. Its console is in " + shown(session["log"]) + ".", file=sys.stderr)
        return 0
    print("The machine ended before replying; its console is in " + shown(session["log"]) + ".", file=sys.stderr)
    return 1


def prepare(arguments) -> None:
    if arguments.no_build:
        if arguments.fresh:
            raise SystemExit("--fresh needs the build, which --no-build leaves alone.")
        if not os.path.exists(os.path.join(output_directory(arguments.architecture, MODE), "Boot.disk")):
            raise SystemExit("out/" + arguments.architecture + "/production holds nothing for --no-build to boot.")
    else:
        run.prepare(MODE, arguments.architecture, fresh=arguments.fresh)
    if arguments.add:
        add_data(arguments.architecture, arguments.add)
    if arguments.encrypt:
        encrypt_data(arguments.architecture, arguments.encrypt)


def rewrite_data(architecture: str, what: str, options: list[str]) -> None:
    """Writes the staged Data.img again with mkdesktopfs.py's `options`; `what` names doing so."""
    image = os.path.join(output_directory(architecture, MODE), "Data.img")
    result = subprocess.run(
        [sys.executable, os.path.join(ROOT, "tools", "mkdesktopfs.py"), "--update", image, *options],
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode:
        raise SystemExit(what + " Data.img failed: " + result.stderr.strip())


def add_data(architecture: str, added: list[list[str]]) -> None:
    """Puts files, and what directories hold, in the staged Data.img at the paths given with each."""
    options = ["--grow"]
    for path, source in added:
        if os.path.isdir(source):
            options += ["--remove", path, "--tree", path, source]
        elif os.path.isfile(source):
            options += ["--executable" if os.access(source, os.X_OK) else "--entry", path, source]
        else:
            raise SystemExit(source + " does not exist.")
    rewrite_data(architecture, "Adding to", options)


def encrypt_data(architecture: str, password: str) -> None:
    """Encrypts the staged Data.img under `password`, or under the key it is already under, which the same password
    must open."""
    with tempfile.NamedTemporaryFile("w", suffix=".password") as written:
        written.write(password + "\n")
        written.flush()
        rewrite_data(architecture, "Encrypting", ["--encrypt", "--password-file", written.name])


def start(arguments) -> int:
    if read_session(arguments.architecture) is not None:
        raise SystemExit(
            "A machine is already running for " + arguments.architecture + "; tools/drive.py stop ends it."
        )
    prepare(arguments)
    directory = output_directory(arguments.architecture, MODE)
    record = session_path(arguments.architecture)
    with suppress(FileNotFoundError):
        os.remove(record)
    server_log = os.path.join(directory, "drive-server.log")
    command = [
        sys.executable,
        os.path.abspath(__file__),
        "serve",
        arguments.architecture,
        "--idle",
        str(arguments.idle),
    ]
    if arguments.size:
        command += ["--size", arguments.size]
    if arguments.outputs != 1:
        command += ["--outputs", str(arguments.outputs)]
    if arguments.relative_pointer:
        command += ["--relative-pointer"]
    if arguments.memory:
        command += ["--memory", arguments.memory]
    for here, there in arguments.forward:
        command += ["--forward", f"{here}:{there}"]
    if arguments.private_network:
        command += ["--private-network", os.path.abspath(arguments.private_network)]
    if arguments.command_line:
        command += ["--command-line", arguments.command_line]
    if arguments.audio_device:
        command += ["--audio-device", arguments.audio_device]
    for image in arguments.volume:
        command += ["--volume", os.path.abspath(image)]
    for image in arguments.usb:
        command += ["--usb", os.path.abspath(image)]
    if arguments.tpm:
        command += ["--tpm", arguments.tpm]
    if arguments.bluetooth:
        command += ["--bluetooth"]
    if arguments.camera:
        command += ["--camera"]
    if arguments.mac:
        command += ["--mac"]
    command += ["--graphics", arguments.graphics]
    with open(server_log, "w", encoding="utf-8") as output:
        server = subprocess.Popen(
            command, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT, start_new_session=True
        )
    deadline = time.monotonic() + 60.0
    while read_session(arguments.architecture) is None:
        if server.poll() is not None or time.monotonic() >= deadline:
            if server.poll() is None:
                server.terminate()
            with open(server_log, encoding="utf-8") as source:
                sys.stderr.write(source.read())
            raise SystemExit("The machine did not start.")
        time.sleep(0.1)
    print(
        "The machine is booting. Its console is in "
        + shown(os.path.join(directory, "drive.log"))
        + '; wait for "Desktop shell is ready" before the first input.'
    )
    return 0


def run_once(arguments) -> int:
    step_files = [load_steps(path) for path in arguments.steps]
    if read_session(arguments.architecture) is not None:
        raise SystemExit("A machine started with tools/drive.py start is running; send it steps, or stop it first.")
    prepare(arguments)
    end_on_signals()
    machine = Machine(arguments.architecture, arguments)
    try:
        machine.update = arguments.update
        passed = all(machine.perform(steps, lambda text: print(text, flush=True)) for steps in step_files)
    finally:
        machine.end()
    print("QEMU has ended. Its console is in " + shown(machine.log_path) + ".", file=sys.stderr)
    return 0 if passed else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    def machine_options(command) -> None:
        command.add_argument("architecture", choices=ARCHITECTURES)
        command.add_argument("--size", metavar="WxH", help="the display's size at boot, such as 1280x800")
        command.add_argument(
            "--outputs",
            type=int,
            default=1,
            metavar="N",
            help="give the virtio GPU N outputs, each with a VNC server; QEMU shows the others once resized",
        )
        command.add_argument(
            "--relative-pointer",
            action="store_true",
            help="a mouse in place of the tablet, which nudge steps move and click steps cannot place",
        )
        command.add_argument("--memory", metavar="SIZE", help="RAM in QEMU's notation, in place of the build's")
        command.add_argument(
            "--command-line", default="", metavar="WORDS", help="more boot arguments; see library/commandline.md"
        )
        command.add_argument(
            "--forward",
            type=run.forwarded_port,
            action="append",
            default=[],
            metavar="PORT[:GUEST]",
            help="connect TCP PORT on this machine's loopback to the guest's, as tools/run.py --forward does",
        )
        command.add_argument(
            "--private-network",
            metavar="SOCKET",
            help="put the guest on the network another QEMU serves at this Unix socket, and on no other; not with"
            " --forward",
        )
        command.add_argument(
            "--audio-device",
            metavar="LIST",
            help="attach sound controllers, comma-separated, as tools/run.py does, playing into a silent backend",
        )
        command.add_argument(
            "--volume",
            action="append",
            default=[],
            metavar="IMAGE",
            help="attach IMAGE, a volume tools/mkdesktopfs.py made, as an NVMe drive, which is written to; repeatable",
        )
        command.add_argument(
            "--usb",
            action="append",
            default=[],
            metavar="IMAGE",
            help="attach IMAGE as a USB disk, which is written to; repeatable",
        )
        command.add_argument(
            "--tpm",
            nargs="?",
            const="fifo",
            choices=run.TPM_INTERFACES,
            help="a TPM 2.0 through swtpm, as tools/run.py --tpm gives one, its state kept until --fresh",
        )
        command.add_argument(
            "--bluetooth",
            action="store_true",
            help="the suite's simulated Bluetooth controller, mouse and keyboard, a gamepad, headphones and a phone",
        )
        command.add_argument(
            "--camera",
            action="store_true",
            help="the suite's simulated USB cameras, one color and one infrared",
        )
        command.add_argument(
            "--graphics",
            choices=("cpu", "vulkan"),
            default="cpu",
            help="cpu: the guest draws with the CPU. vulkan: a Venus GPU, with no screenshots",
        )
        command.add_argument(
            "--mac",
            action="store_true",
            help="a stand-in for a MacBook Pro with an M1 Pro, with its panel, keyboard and touchpad",
        )

    def build_options(command) -> None:
        command.add_argument("--fresh", action="store_true", help="start from the data volume the build made")
        command.add_argument("--no-build", action="store_true", help="boot what out/<arch>/production holds")
        command.add_argument(
            "--add",
            nargs=2,
            action="append",
            default=[],
            metavar=("PATH", "FILE"),
            help="put FILE, or what a directory holds, at PATH on the data volume before booting: /Home/a is"
            " /User/Home/a; repeatable",
        )
        command.add_argument(
            "--encrypt",
            metavar="PASSWORD",
            help="encrypt Data.img under PASSWORD before booting, which the machine then asks for",
        )

    once = commands.add_parser("run", help="boot, run step files, and end QEMU")
    machine_options(once)
    build_options(once)
    once.add_argument("steps", nargs="+", metavar="STEPS", help="a JSON step file, or - for standard input")
    once.add_argument("--update", action="store_true", help="write golden images rather than comparing with them")

    started = commands.add_parser("start", help="boot a machine that later step files drive")
    machine_options(started)
    build_options(started)
    started.add_argument("--idle", type=float, default=600.0, help="seconds without steps before QEMU is ended")

    server = commands.add_parser("serve", help=argparse.SUPPRESS)
    machine_options(server)
    server.add_argument("--idle", type=float, default=600.0)

    stepping = commands.add_parser("steps", help="run a step file against the started machine")
    stepping.add_argument("architecture", choices=ARCHITECTURES)
    stepping.add_argument("steps", metavar="STEPS", help="a JSON step file, or - for standard input")
    stepping.add_argument("--update", action="store_true", help="write golden images rather than comparing with them")

    stopping = commands.add_parser("stop", help="end the started machine")
    stopping.add_argument("architecture", choices=ARCHITECTURES)

    arguments = parser.parse_args()
    if getattr(arguments, "private_network", None) and arguments.forward:
        parser.error("--forward needs the user network, which --private-network takes the place of")
    if getattr(arguments, "mac", False):
        if arguments.architecture != "aarch64":
            parser.error("--mac is a machine for the aarch64 build")
        if arguments.size or arguments.outputs != 1 or arguments.tpm or arguments.graphics != "cpu":
            parser.error("--size, --outputs, --tpm and --graphics need the virt board, which --mac replaces")
    if arguments.command == "run":
        return run_once(arguments)
    if arguments.command == "start":
        return start(arguments)
    if arguments.command == "serve":
        return serve(arguments)
    if arguments.command == "steps":
        return send(arguments.architecture, {"steps": load_steps(arguments.steps), "update": arguments.update})
    return send(arguments.architecture, {"stop": True})


if __name__ == "__main__":
    sys.exit(main())
