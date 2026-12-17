"""The machine --graphics vulkan boots on Linux: QEMU's own, whose GPU passes the guest's Vulkan to this machine's
through Venus and whose display OpenGL draws. See tools/utm_runtime.py for a Mac's."""

from __future__ import annotations

import glob
import os
import re
import shutil
import subprocess

import hosttools
from utm_runtime import Unavailable

# How much of the guest's address space the GPU may map this machine's memory into.
HOST_MEMORY = "4G"


def has_window_system() -> bool:
    """Whether QEMU could open a window: not over ssh, nor on a machine without a desktop."""
    return bool(os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"))


def intel_processor() -> bool:
    with open("/proc/cpuinfo", encoding="utf-8") as information:
        return "GenuineIntel" in information.read()


class Runtime:
    def __init__(self, architecture: str):
        self.architecture = architecture

    def build(self, viewer: bool = False) -> None:
        """Everything here is the distribution's, so there is nothing to build."""

    def probe(self) -> str:
        """Names the GPU the guest will reach, or says why it would reach none."""
        nodes = glob.glob("/dev/dri/renderD*")
        if not nodes:
            raise Unavailable("This machine has no GPU (/dev/dri has no render node)")
        if not any(os.access(node, os.R_OK | os.W_OK) for node in nodes):
            raise Unavailable(f"{nodes[0]} is not yours to open; join its group: sudo usermod -aG render $USER")

        qemu = hosttools.find(f"qemu-system-{self.architecture}")
        if not qemu:
            raise Unavailable(f"qemu-system-{self.architecture} is not installed")
        device = subprocess.run([qemu, "-device", "virtio-gpu-gl-pci,help"], capture_output=True, text=True, timeout=20)
        available = {line.strip().partition("=")[0] for line in device.stdout.splitlines()}
        missing = [name for name in ("venus", "blob", "hostmem") if name not in available]
        if device.returncode or missing:
            hint = hosttools.install("qemu", "qemu-system-modules-opengl")
            raise Unavailable(f"QEMU's virtio-gpu-gl-pci lacks {', '.join(missing)}. Install it with:  {hint}")

        vulkaninfo = shutil.which("vulkaninfo")
        if not vulkaninfo:
            raise Unavailable("vulkaninfo is not installed. Install it with:  " + hosttools.install("", "vulkan-tools"))
        summary = subprocess.run([vulkaninfo, "--summary"], capture_output=True, text=True, timeout=20).stdout
        found = re.findall(r"deviceType\s*=\s*(\w+)\s*\n\s*deviceName\s*=\s*(.*)", summary)
        name = next((name for kind, name in found if kind != "PHYSICAL_DEVICE_TYPE_CPU"), None)
        if not name:
            hint = hosttools.install("", "mesa-vulkan-drivers")
            raise Unavailable("Vulkan finds no GPU on this machine. Install its driver with:  " + hint)
        return "Host Vulkan device: " + name.strip()

    def environment(self) -> dict[str, str] | None:
        return None

    def command(self, original: list[str], socket: str) -> list[str]:
        """`original` with the Venus GPU in place of its virtio one, with the same size, outputs and identifier, and
        a display that OpenGL draws: a window where there can be one, and otherwise one only QMP and VNC read."""
        command = original[:1]
        for option, value in zip(original, original[1:]):
            device, separator, properties = value.partition(",")
            if option == "-device" and device in ("virtio-gpu-pci", "virtio-gpu-device"):
                value = f"virtio-gpu-gl-pci,hostmem={HOST_MEMORY},blob=true,venus=true" + separator + properties
            elif option == "-display" and device == "none":
                value = "egl-headless"
            elif option == "-display" and device in ("sdl", "gtk"):
                value += ",gl=on"
            command.append(value)
            if option == "-M" and "accel=kvm" in value.split(",") and intel_processor():
                # KVM maps memory to the guest write-back on an Intel processor, whatever caching the guest asks for,
                # and the GPU's write-combined memory is then not coherent with it (Mesa's docs/drivers/venus.rst).
                # Only -accel takes the option that changes that, and QEMU refuses it beside the machine's accel=.
                command[-1] = ",".join(part for part in value.split(",") if part != "accel=kvm")
                command += ["-accel", "kvm,honor-guest-pat=on"]
        return command
