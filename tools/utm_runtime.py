"""Build local host helpers and launch a validated UTM Vulkan runtime."""

from __future__ import annotations

import hashlib
import os
import plistlib
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_APP = Path("/Applications/UTM.app")


class Unavailable(RuntimeError):
    pass


class Runtime:
    def __init__(self, directory: str, architecture: str, app: Path = DEFAULT_APP):
        self.app = app
        self.contents = app / "Contents"
        self.frameworks = self.contents / "Frameworks"
        self.directory = Path(directory).resolve() / "utm"
        self.launcher = self.directory / "desktop-qemu"
        self.hangup = self.directory / "libdesktop-hangup.dylib"
        self.renderer = self.directory / "desktop-render-server"
        self.viewer = self.directory / "Desktop Viewer.app"
        self.library = self.frameworks / f"qemu-{architecture}-softmmu.framework" / f"qemu-{architecture}-softmmu"
        self.architecture = architecture

    def validate(self) -> None:
        if sys.platform != "darwin":
            raise Unavailable("The UTM runtime requires macOS")
        for path in (self.library, self.icd, self.bundled_renderer):
            if not path.is_file():
                raise Unavailable(f"UTM runtime component is missing: {path}")

    @property
    def icd(self) -> Path:
        return self.contents / "Resources/vulkan/icd.d/MoltenVK_icd.json"

    @property
    def bundled_renderer(self) -> Path:
        return self.contents / (
            "XPCServices/QEMUHelper.xpc/Contents/MacOS/QEMURenderServer.app/Contents/MacOS/QEMURenderServer"
        )

    def environment(self) -> dict[str, str]:
        return dict(
            os.environ,
            VK_DRIVER_FILES=str(self.icd),
            ANGLE_DEFAULT_PLATFORM="metal",
            DYLD_FRAMEWORK_PATH=str(self.frameworks),
            RENDER_SERVER_EXEC_PATH=str(self.renderer),
        )

    def build(self, viewer: bool = False) -> None:
        self.validate()
        self.directory.mkdir(parents=True, exist_ok=True)
        source = ROOT / "tools/utm/launcher.c"
        entitlements = ROOT / "tools/utm/launcher.entitlements"
        hangup = ROOT / "tools/utm/hangup.c"
        if outdated(self.hangup, [hangup]):
            subprocess.run(
                [
                    "xcrun",
                    "clang",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-dynamiclib",
                    "-install_name",
                    "@executable_path/" + self.hangup.name,
                    str(hangup),
                    "-o",
                    str(self.hangup),
                ],
                check=True,
            )
            subprocess.run(["codesign", "--force", "--sign", "-", str(self.hangup)], check=True, capture_output=True)
        if outdated(self.launcher, [source, entitlements, self.library, self.hangup]):
            subprocess.run(
                [
                    "xcrun",
                    "clang",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(source),
                    str(self.hangup),
                    "-I" + str(ROOT / "external/skia/include/third_party/vulkan"),
                    "-Wl,-rpath," + str(self.frameworks),
                    "-o",
                    str(self.launcher),
                ],
                check=True,
            )
            subprocess.run(
                ["codesign", "--force", "--sign", "-", "--entitlements", str(entitlements), str(self.launcher)],
                check=True,
                capture_output=True,
            )
        renderer_digest = hashlib.sha256(self.bundled_renderer.read_bytes()).hexdigest()
        renderer_stamp = self.directory / "desktop-render-server.source-sha256"
        if (
            not self.renderer.is_file()
            or not renderer_stamp.is_file()
            or renderer_stamp.read_text().strip() != renderer_digest
        ):
            # UTM's helper links private renderer entry points unavailable in its shared library.
            # This build-local copy has standalone signing; the installed bundle is never changed.
            shutil.copyfile(self.bundled_renderer, self.renderer)
            self.renderer.chmod(0o755)
            subprocess.run(["codesign", "--force", "--sign", "-", str(self.renderer)], check=True, capture_output=True)
            renderer_stamp.write_text(renderer_digest + "\n")
        if viewer:
            self.build_viewer()

    def probe(self) -> str:
        result = subprocess.run(
            [str(self.launcher), "--probe"], env=self.environment(), capture_output=True, text=True, timeout=20
        )
        if result.returncode:
            raise Unavailable(result.stderr.strip() or "Host Vulkan probe failed")
        result_device = subprocess.run(
            [str(self.launcher), str(self.library), "-device", "virtio-gpu-gl-pci,help"],
            env=self.environment(),
            capture_output=True,
            text=True,
            timeout=20,
        )
        properties = result_device.stdout + result_device.stderr
        available = {line.strip().partition("=")[0] for line in properties.splitlines() if "=" in line}
        required = {"venus": "Venus", "blob": "blob resources", "hostmem": "host memory"}
        missing = [name for property_name, name in required.items() if property_name not in available]
        if result_device.returncode or missing:
            raise Unavailable("UTM's QEMU library lacks " + ", ".join(missing or ["virtio-gpu-gl-pci"]))
        return result.stdout.strip()

    def command(self, original: list[str], socket: str) -> list[str]:
        arguments: list[str] = []
        resolution = ""
        index = 1
        while index < len(original):
            argument = original[index]
            value = original[index + 1] if index + 1 < len(original) else ""
            if argument in ("-display", "-vga", "-spice", "-L"):
                index += 2
                continue
            if argument == "-device" and value.split(",")[0] in (
                "virtio-gpu-pci",
                "virtio-gpu-device",
                "virtio-vga",
                "VGA",
                "ramfb",
            ):
                resolution = ",".join(part for part in value.split(",")[1:] if part.startswith(("xres=", "yres=")))
                index += 2
                continue
            if self.architecture == "aarch64" and argument.startswith("virt,"):
                # UTM's virt machine predates the msi selector. Its board
                # still routes PCI INTx interrupts, which virtio-gpu can use.
                argument = argument.replace(",msi=gicv2m", "")
            arguments.append(argument)
            index += 1
        gpu = "virtio-gpu-gl-pci,hostmem=1G,blob=true,venus=true"
        if resolution:
            gpu += "," + resolution
        return [
            str(self.launcher),
            str(self.library),
            *arguments,
            "-L",
            str(self.contents / "Resources/qemu"),
            "-vga",
            "none",
            "-display",
            "none",
            "-spice",
            f"unix=on,addr={socket},disable-ticketing=on,gl=es",
            "-device",
            gpu,
        ]

    def build_viewer(self) -> None:
        cocoa = ROOT / "external/cocoaspice/Sources/CocoaSpice"
        renderer = ROOT / "external/cocoaspice/Sources/CocoaSpiceRenderer"
        sources = [ROOT / "tools/utm/viewer.m", renderer / "CSMetalRenderer.m"]
        sources += sorted(p for p in cocoa.glob("*.m") if not p.name.startswith("CSUSB") and p.name != "gst_ios_init.m")
        resources = self.viewer / "Contents/Resources"
        resources.mkdir(parents=True, exist_ok=True)
        shaders = self.contents / "Resources/CocoaSpice_CocoaSpiceRenderer.bundle"
        shader_copy = resources / shaders.name
        if shader_copy.exists():
            shutil.rmtree(shader_copy)
        shutil.copytree(shaders, shader_copy)
        executable = self.viewer / "Contents/MacOS/DesktopViewer"
        if not outdated(executable, sources + list(cocoa.rglob("*.h")) + [Path(__file__)]):
            return
        executable.parent.mkdir(parents=True, exist_ok=True)
        with (self.viewer / "Contents/Info.plist").open("wb") as into:
            plistlib.dump(
                {
                    "CFBundleExecutable": "DesktopViewer",
                    "CFBundleIdentifier": "org.desktopos.viewer",
                    "CFBundleName": "DesktopOS",
                    "CFBundlePackageType": "APPL",
                    "NSHighResolutionCapable": True,
                },
                into,
            )
        # The pinned renderer omits its successful BOOL result after encoding the draw.
        original = sources[1].read_text()
        before = "    [renderEncoder endEncoding];\n}"
        if original.count(before) != 1:
            raise Unavailable("CocoaSpice render completion patch no longer matches")
        patched = self.directory / "CSMetalRenderer.m"
        patched.write_text(original.replace(before, "    [renderEncoder endEncoding];\n    return YES;\n}"))
        sources[1] = patched
        includes = [cocoa / "include", renderer / "include", cocoa / "ExternalHeaders"]
        includes += [
            cocoa / "ExternalHeaders" / name
            for name in ("glib-2.0", "gstreamer-1.0", "spice-1", "spice-client-glib-2.0")
        ]
        frameworks = [
            "Cocoa",
            "Metal",
            "MetalKit",
            "CoreImage",
            "IOSurface",
            "CoreGraphics",
            "glib-2.0.0",
            "gobject-2.0.0",
            "gio-2.0.0",
            "spice-client-glib-2.0.8",
            "gstreamer-1.0.0",
        ]
        module = self.directory / "CocoaSpiceRenderer.modulemap"
        module.write_text(
            'module CocoaSpiceRenderer { umbrella header "'
            + str(renderer / "include/CocoaSpiceRenderer.h")
            + '" export * }\n'
        )
        command = [
            "xcrun",
            "clang",
            "-O2",
            "-fobjc-arc",
            "-fmodules",
            "-fmodule-map-file=" + str(module),
            "-fmodules-cache-path=" + str(self.directory / "modules"),
            "-F" + str(self.frameworks),
            "-Wl,-rpath," + str(self.frameworks),
        ]
        command += ["-I" + str(path) for path in includes]
        for framework in frameworks:
            command += ["-framework", framework]
        subprocess.run(command + [str(p) for p in sources] + ["-o", str(executable)], check=True)


def outdated(output: Path, inputs: list[Path]) -> bool:
    return not output.exists() or any(path.stat().st_mtime_ns > output.stat().st_mtime_ns for path in inputs)
