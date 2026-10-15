#!/usr/bin/env python3
"""Render the boot splash artwork into the QOI images the EFI loader embeds, and the scene into the
default desktop wallpaper.

Run by hand after editing artwork/scene.svg or artwork/logo.svg; the build uses the committed
results and needs no SVG renderer. Rendering uses headless Chrome, which draws the gradients, blur
and text the artwork uses, and encodes the wallpaper's JPEG. See artwork/README.md.
"""

from __future__ import annotations

import argparse
import base64
import html
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
ARTWORK = ROOT / "artwork"
FONTS = ROOT / "fonts"

# Pixels per scene unit for each picture. The logo is rendered for a 2160-line screen, so the loader
# only ever shrinks it and its edges stay sharp. The background is all soft gradients, so it is
# rendered small and enlarged, which keeps the loader under a megabyte. The wallpaper is the same
# scene rendered for a 2160-line screen, since it costs little as a JPEG and the compositor decodes
# it reduced for a smaller one.
RENDERS = [
    ("scene.svg", "boot/background.qoi", 0.6),
    ("logo.svg", "boot/logo.qoi", 2.4),
    ("scene.svg", "wallpapers/Hills.jpg", 2.4),
]

# The wallpaper's JPEG quality, for Chrome's encoder. 0.92 is about 220 KB for the scene.
JPEG_QUALITY = 0.92

CHROME_CANDIDATES = [
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
    "google-chrome",
    "google-chrome-stable",
    "chromium",
    "chromium-browser",
]


def find_chrome(requested: str | None) -> str:
    for candidate in [requested] if requested else CHROME_CANDIDATES:
        found = shutil.which(candidate) or (candidate if os.path.isfile(candidate) else None)
        if found:
            return found
    sys.exit("render-artwork: no Chrome found; pass --chrome")


def font_faces() -> str:
    """The artwork's fonts as data URLs: a page loaded from a file may not fetch other files."""
    faces = []
    for weight, name in ((400, "NotoSans-Regular.ttf"), (700, "NotoSans-Bold.ttf")):
        data = base64.b64encode((FONTS / name).read_bytes()).decode()
        faces.append(f'@font-face{{font-family:"Noto Sans";font-weight:{weight};src:url(data:font/ttf;base64,{data})}}')
    return "".join(faces)


def render(chrome: str, svg: pathlib.Path, scale: float, work: pathlib.Path) -> tuple[int, int, bytes]:
    text = svg.read_text()
    width = float(text.split('width="', 1)[1].split('"', 1)[0])
    height = float(text.split('height="', 1)[1].split('"', 1)[0])
    pixels_wide, pixels_high = round(width * scale), round(height * scale)
    page = work / "page.html"
    page.write_text(
        f"<!doctype html><style>{font_faces()}html,body{{margin:0;background:transparent}}"
        f"svg{{display:block;width:{pixels_wide}px;height:{pixels_high}px}}</style>{text}"
    )
    png = work / "page.png"
    subprocess.run(
        [
            chrome,
            "--headless",
            "--disable-gpu",
            "--hide-scrollbars",
            "--force-device-scale-factor=1",
            "--default-background-color=00000000",
            f"--window-size={pixels_wide},{pixels_high}",
            "--virtual-time-budget=2000",
            f"--screenshot={png}",
            page.as_uri(),
        ],
        check=True,
        capture_output=True,
    )
    found_wide, found_high, rgba = decode_png(png.read_bytes())
    if (found_wide, found_high) != (pixels_wide, pixels_high):
        sys.exit(f"render-artwork: {svg.name} rendered {found_wide}x{found_high}, not {pixels_wide}x{pixels_high}")
    return pixels_wide, pixels_high, rgba


def encode_jpeg(chrome: str, png: pathlib.Path, work: pathlib.Path) -> bytes:
    """Chrome's own JPEG encoder, reached through a canvas, so the tool needs no image library."""
    page = work / "encode.html"
    source = "data:image/png;base64," + base64.b64encode(png.read_bytes()).decode()
    page.write_text(
        "<!doctype html><body><script>"
        "const image = new Image();"
        "image.onload = () => {"
        "  const canvas = document.createElement('canvas');"
        "  canvas.width = image.width;"
        "  canvas.height = image.height;"
        "  canvas.getContext('2d').drawImage(image, 0, 0);"
        "  const out = document.createElement('pre');"
        f"  out.textContent = canvas.toDataURL('image/jpeg', {JPEG_QUALITY});"
        "  document.body.appendChild(out);"
        "};"
        f"image.src = '{source}';"
        "</script>"
    )
    dom = subprocess.run(
        [chrome, "--headless", "--disable-gpu", "--virtual-time-budget=10000", "--dump-dom", page.as_uri()],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    found = re.search(r"data:image/jpeg;base64,([A-Za-z0-9+/=]+)", html.unescape(dom))
    if not found:
        sys.exit(f"render-artwork: Chrome did not encode {png.name} as a JPEG")
    return base64.b64decode(found.group(1))


def decode_png(data: bytes) -> tuple[int, int, bytes]:
    """Eight-bit RGB or RGBA without interlacing, which is what Chrome writes. Returns RGBA."""
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
    at, compressed = 8, b""
    width = height = channels = 0
    while at < len(data):
        length, kind = struct.unpack(">I4s", data[at : at + 8])
        body = data[at + 8 : at + 8 + length]
        at += 12 + length
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", body)
            assert depth == 8 and color in (2, 6) and not interlace, "unsupported PNG layout"
            channels = 4 if color == 6 else 3
        elif kind == b"IDAT":
            compressed += body
    raw = zlib.decompress(compressed)
    stride = width * channels
    rows, previous = [], bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        row = bytearray(raw[y * (stride + 1) + 1 : (y + 1) * (stride + 1)])
        for x in range(stride):
            left = row[x - channels] if x >= channels else 0
            up = previous[x]
            corner = previous[x - channels] if x >= channels else 0
            if kind == 1:
                row[x] = (row[x] + left) & 0xFF
            elif kind == 2:
                row[x] = (row[x] + up) & 0xFF
            elif kind == 3:
                row[x] = (row[x] + (left + up) // 2) & 0xFF
            elif kind == 4:
                guess = left + up - corner
                pa, pb, pc = abs(guess - left), abs(guess - up), abs(guess - corner)
                row[x] = (row[x] + (left if pa <= pb and pa <= pc else up if pb <= pc else corner)) & 0xFF
        rows.append(bytes(row))
        previous = row
    pixels = b"".join(rows)
    if channels == 3:
        pixels = b"".join(pixels[i : i + 3] + b"\xff" for i in range(0, len(pixels), 3))
    return width, height, pixels


def encode_qoi(width: int, height: int, rgba: bytes, channels: int) -> bytes:
    """The QOI format (qoiformat.org), which the loader's decoder in splash.cpp reads."""
    out = bytearray(struct.pack(">4sIIBB", b"qoif", width, height, channels, 0))
    index = [(0, 0, 0, 0)] * 64
    previous = (0, 0, 0, 255)
    run = 0
    count = width * height
    for i in range(count):
        pixel = tuple(rgba[i * 4 : i * 4 + 4])
        if channels == 3:
            pixel = (*pixel[:3], 255)
        if pixel == previous:
            run += 1
            if run == 62 or i == count - 1:
                out.append(0xC0 | (run - 1))
                run = 0
            continue
        if run:
            out.append(0xC0 | (run - 1))
            run = 0
        r, g, b, a = pixel
        slot = (r * 3 + g * 5 + b * 7 + a * 11) % 64
        if index[slot] == pixel:
            out.append(slot)
        else:
            index[slot] = pixel
            if a == previous[3]:
                dr = (r - previous[0] + 128) % 256 - 128
                dg = (g - previous[1] + 128) % 256 - 128
                db = (b - previous[2] + 128) % 256 - 128
                if -2 <= dr <= 1 and -2 <= dg <= 1 and -2 <= db <= 1:
                    out.append(0x40 | (dr + 2) << 4 | (dg + 2) << 2 | (db + 2))
                elif -32 <= dg <= 31 and -8 <= dr - dg <= 7 and -8 <= db - dg <= 7:
                    out += bytes([0x80 | (dg + 32), (dr - dg + 8) << 4 | (db - dg + 8)])
                else:
                    out += bytes([0xFE, r, g, b])
            else:
                out += bytes([0xFF, r, g, b, a])
        previous = pixel
    out += b"\x00" * 7 + b"\x01"
    return bytes(out)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--chrome", help="the Chrome or Chromium executable")
    parser.add_argument("--png", type=pathlib.Path, help="also write the renders as PNGs to this directory")
    arguments = parser.parse_args()
    chrome = find_chrome(arguments.chrome)
    with tempfile.TemporaryDirectory(prefix="render-artwork-") as work:
        for source, output, scale in RENDERS:
            width, height, rgba = render(chrome, ARTWORK / source, scale, pathlib.Path(work))
            png = pathlib.Path(work) / "page.png"
            if output.endswith(".jpg"):
                encoded = encode_jpeg(chrome, png, pathlib.Path(work))
            else:
                opaque = all(rgba[i] == 255 for i in range(3, len(rgba), 4))
                encoded = encode_qoi(width, height, rgba, 3 if opaque else 4)
            (ARTWORK / output).parent.mkdir(exist_ok=True)
            (ARTWORK / output).write_bytes(encoded)
            if arguments.png:
                arguments.png.mkdir(parents=True, exist_ok=True)
                shutil.copy(png, arguments.png / (pathlib.Path(output).stem + ".png"))
            print(f"{output}: {width}x{height}, {len(encoded)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
