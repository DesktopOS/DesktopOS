#!/usr/bin/env python3
"""Compile a set of SVG icons into the bundle library/drawing reads.

    tools/mkicons.py --manifest icons/cursors.json --output Cursors.icons --header cursors.h

The manifest names each icon and its SVG, and maps authored colors to the theme roles a caller
recolors at run time. See icons/README.md for the manifest, the SVG profile accepted here and the
bundle layout, and library/drawing/icons.cpp for the reader.

Everything is resolved here rather than on the running system: shapes and arcs become cubic
outlines, transforms are applied to the points, styles are resolved to one paint per layer, and
anything outside the profile is an error that names the file and the element."""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import struct
import sys
import xml.etree.ElementTree as ElementTree
from dataclasses import dataclass, field
from pathlib import Path

SVG = "http://www.w3.org/2000/svg"

MAGIC = b"DICN"
VERSION = 3
HEADER = struct.Struct("<4s12I")
ICON = struct.Struct("<2I4f6I")
ROLE = struct.Struct("<2I")
ANCHOR = struct.Struct("<2I4f")
LAYER = struct.Struct("<4B2I2f2IB3x")
NO_ROLE = 0xFFFFFFFF

MOVE, LINE, QUAD, CUBIC, CLOSE = range(5)
FILL, STROKE = 0, 1
NONZERO, EVENODD = 0, 1
CAPS = {"butt": 0, "round": 1, "square": 2}
JOINS = {"miter": 0, "round": 1, "bevel": 2}

NAME = re.compile(r"^[a-z][a-z0-9]*(-[a-z0-9]+)*$")
ROLE_NAME = re.compile(r"^[a-z][A-Za-z0-9]*$")

# Presentation properties this compiler supports, and those accepted only at their no-op value; editors write
# "stroke-dasharray:none" into every style they touch.
PROPERTIES = {
    "fill",
    "fill-opacity",
    "fill-rule",
    "stroke",
    "stroke-opacity",
    "stroke-width",
    "stroke-linecap",
    "stroke-linejoin",
    "stroke-miterlimit",
    "opacity",
    "clip-path",
    "clip-rule",
    "display",
    "visibility",
}
INERT = {
    "stroke-dasharray": {"none"},
    "stroke-dashoffset": None,
    "paint-order": {"normal", "fill stroke", "fill stroke markers", "fill"},
    "mix-blend-mode": {"normal"},
    "filter": {"none"},
    "mask": {"none"},
    "marker": {"none"},
    "marker-start": {"none"},
    "marker-mid": {"none"},
    "marker-end": {"none"},
    "vector-effect": {"none"},
    "color": None,
}
INHERITED = {
    "fill",
    "fill-opacity",
    "fill-rule",
    "stroke",
    "stroke-opacity",
    "stroke-width",
    "stroke-linecap",
    "stroke-linejoin",
    "stroke-miterlimit",
    "clip-rule",
    "visibility",
}
DEFAULTS = {
    "fill": "#000000",
    "fill-opacity": "1",
    "fill-rule": "nonzero",
    "stroke": "none",
    "stroke-opacity": "1",
    "stroke-width": "1",
    "stroke-linecap": "butt",
    "stroke-linejoin": "miter",
    "stroke-miterlimit": "4",
    "clip-rule": "nonzero",
    "visibility": "visible",
}
NAMED_COLORS = {"black": "#000000", "white": "#ffffff"}

SHAPES = {"path", "rect", "circle", "ellipse", "line", "polyline", "polygon"}
IGNORED = {"title", "desc", "metadata"}

# How far along the tangent a cubic's control points sit to approximate a quarter circle.
KAPPA = 4 * (math.sqrt(2) - 1) / 3


class IconError(Exception):
    pass


# --------------------------------------------------------------------------------------------------
# Affine transforms, as (a, b, c, d, e, f) mapping (x, y) to (a x + c y + e, b x + d y + f).
# --------------------------------------------------------------------------------------------------

IDENTITY = (1.0, 0.0, 0.0, 1.0, 0.0, 0.0)


def multiply(m, n):
    """The transform that applies n and then m."""
    a, b, c, d, e, f = m
    p, q, r, s, t, u = n
    return (a * p + c * q, b * p + d * q, a * r + c * s, b * r + d * s, a * t + c * u + e, b * t + d * u + f)


def apply(m, point):
    x, y = point
    a, b, c, d, e, f = m
    return (a * x + c * y + e, b * x + d * y + f)


def similarity(m) -> float | None:
    """The uniform scale m applies, or None if it stretches or skews: a stroke width is a single number, and only a
    uniform scale keeps it one.
    """
    a, b, c, d, _, _ = m
    first = a * a + b * b
    second = c * c + d * d
    if abs(first - second) > 1e-9 * max(1.0, first) or abs(a * c + b * d) > 1e-9 * max(1.0, first):
        return None
    return math.sqrt(first)


NUMBER = re.compile(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")


def numbers(text: str) -> list[float]:
    return [float(n) for n in NUMBER.findall(text)]


def parse_transform(text: str, where: str):
    result = IDENTITY
    pattern = re.compile(r"\s*([a-zA-Z]+)\s*\(([^)]*)\)\s*,?")
    position = 0
    while text[position:].strip():
        match = pattern.match(text, position)
        if not match:
            raise IconError(f"{where}: cannot read transform '{text}'")
        position = match.end()
        name, values = match.group(1), numbers(match.group(2))
        if name == "matrix" and len(values) == 6:
            step = tuple(values)
        elif name == "translate" and len(values) in (1, 2):
            step = (1.0, 0.0, 0.0, 1.0, values[0], values[1] if len(values) == 2 else 0.0)
        elif name == "scale" and len(values) in (1, 2):
            step = (values[0], 0.0, 0.0, values[1] if len(values) == 2 else values[0], 0.0, 0.0)
        elif name == "rotate" and len(values) in (1, 3):
            angle = math.radians(values[0])
            cos, sin = math.cos(angle), math.sin(angle)
            step = (cos, sin, -sin, cos, 0.0, 0.0)
            if len(values) == 3:
                cx, cy = values[1], values[2]
                step = multiply((1, 0, 0, 1, cx, cy), multiply(step, (1, 0, 0, 1, -cx, -cy)))
        elif name == "skewX" and len(values) == 1:
            step = (1.0, 0.0, math.tan(math.radians(values[0])), 1.0, 0.0, 0.0)
        elif name == "skewY" and len(values) == 1:
            step = (1.0, math.tan(math.radians(values[0])), 0.0, 1.0, 0.0, 0.0)
        else:
            raise IconError(f"{where}: cannot read transform '{name}({match.group(2)})'")
        result = multiply(result, step)
    return result


# --------------------------------------------------------------------------------------------------
# Outlines: a list of (verb, points), in the icon's own coordinates once transformed.
# --------------------------------------------------------------------------------------------------


def arc_to_cubics(start, rx, ry, rotation, large, sweep, end):
    """SVG's endpoint arc as cubics, using the conversion in the SVG specification's implementation notes (F.6.5), split
    into pieces of at most a quarter turn.
    """
    x1, y1 = start
    x2, y2 = end
    if (x1, y1) == (x2, y2):
        return []
    rx, ry = abs(rx), abs(ry)
    if rx == 0 or ry == 0:
        return [(LINE, [end])]

    phi = math.radians(rotation % 360)
    cos, sin = math.cos(phi), math.sin(phi)
    dx, dy = (x1 - x2) / 2, (y1 - y2) / 2
    x1p = cos * dx + sin * dy
    y1p = -sin * dx + cos * dy

    # Scale up radii too small to reach the endpoint, as the specification requires, rather than rejecting them.
    scale = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry)
    if scale > 1:
        rx *= math.sqrt(scale)
        ry *= math.sqrt(scale)

    numerator = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p
    denominator = rx * rx * y1p * y1p + ry * ry * x1p * x1p
    factor = math.sqrt(max(0.0, numerator / denominator)) if denominator else 0.0
    if large == sweep:
        factor = -factor
    cxp = factor * rx * y1p / ry
    cyp = -factor * ry * x1p / rx
    cx = cos * cxp - sin * cyp + (x1 + x2) / 2
    cy = sin * cxp + cos * cyp + (y1 + y2) / 2

    def angle(ux, uy, vx, vy):
        return math.atan2(ux * vy - uy * vx, ux * vx + uy * vy)

    theta = angle(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry)
    delta = angle((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry)
    if not sweep and delta > 0:
        delta -= 2 * math.pi
    elif sweep and delta < 0:
        delta += 2 * math.pi

    pieces = max(1, math.ceil(abs(delta) / (math.pi / 2) - 1e-9))
    step = delta / pieces
    handle = 4 / 3 * math.tan(step / 4)

    def point(t):
        x, y = rx * math.cos(t), ry * math.sin(t)
        return (cos * x - sin * y + cx, sin * x + cos * y + cy)

    def tangent(t):
        x, y = -rx * math.sin(t), ry * math.cos(t)
        return (cos * x - sin * y, sin * x + cos * y)

    result = []
    for index in range(pieces):
        a = theta + index * step
        b = a + step
        p0, p3 = point(a), point(b)
        t0, t3 = tangent(a), tangent(b)
        p1 = (p0[0] + handle * t0[0], p0[1] + handle * t0[1])
        p2 = (p3[0] - handle * t3[0], p3[1] - handle * t3[1])
        if index == pieces - 1:
            p3 = end
        result.append((CUBIC, [p1, p2, p3]))
    return result


ARGUMENTS = {"M": 2, "L": 2, "H": 1, "V": 1, "C": 6, "S": 4, "Q": 4, "T": 2, "A": 7, "Z": 0}


def parse_path(data: str, where: str):
    stream = list(path_tokens(data, where))
    outline = []
    command = None
    current = (0.0, 0.0)
    start = (0.0, 0.0)
    control = None  # the last cubic or quadratic control point, for S and T
    previous = None
    index = 0

    def take(count):
        nonlocal index
        values = stream[index : index + count]
        if len(values) < count or any(isinstance(v, str) for v in values):
            raise IconError(f"{where}: path data ends in the middle of '{command}'")
        index += count
        return values

    while index < len(stream):
        item = stream[index]
        if isinstance(item, str):
            command = item
            index += 1
        elif command is None:
            raise IconError(f"{where}: path data begins with a number")
        elif command in "Zz":
            raise IconError(f"{where}: numbers after a close")

        upper = command.upper()
        relative = command.islower()
        if upper == "Z":
            outline.append((CLOSE, []))
            current = start
            control = None
            previous = "Z"
            continue

        values = take(ARGUMENTS[upper])
        base = current if relative else (0.0, 0.0)

        def at(x, y, base=base):
            return (base[0] + x, base[1] + y)

        if upper == "M":
            current = at(*values)
            start = current
            outline.append((MOVE, [current]))
            # Pairs after a moveto are linetos.
            command = "l" if relative else "L"
            control = None
        elif upper == "L":
            current = at(*values)
            outline.append((LINE, [current]))
            control = None
        elif upper == "H":
            current = ((current[0] if relative else 0.0) + values[0], current[1])
            outline.append((LINE, [current]))
            control = None
        elif upper == "V":
            current = (current[0], (current[1] if relative else 0.0) + values[0])
            outline.append((LINE, [current]))
            control = None
        elif upper == "C":
            c1, c2, end = at(*values[0:2]), at(*values[2:4]), at(*values[4:6])
            outline.append((CUBIC, [c1, c2, end]))
            control, current = c2, end
        elif upper == "S":
            c1 = reflect(current, control) if previous in ("C", "S") else current
            c2, end = at(*values[0:2]), at(*values[2:4])
            outline.append((CUBIC, [c1, c2, end]))
            control, current = c2, end
        elif upper == "Q":
            c, end = at(*values[0:2]), at(*values[2:4])
            outline.append((QUAD, [c, end]))
            control, current = c, end
        elif upper == "T":
            c = reflect(current, control) if previous in ("Q", "T") else current
            end = at(*values)
            outline.append((QUAD, [c, end]))
            control, current = c, end
        elif upper == "A":
            rx, ry, rotation, large, sweep = values[0:5]
            if large not in (0, 1) or sweep not in (0, 1):
                raise IconError(f"{where}: an arc flag is not 0 or 1")
            end = at(*values[5:7])
            outline.extend(arc_to_cubics(current, rx, ry, rotation, int(large), int(sweep), end))
            current = end
            control = None
        previous = upper
        if outline and outline[0][0] != MOVE:
            raise IconError(f"{where}: path data does not begin with a moveto")
    return outline


def path_tokens(data: str, where: str):
    """Commands as strings and arguments as floats. An arc's two flags are one character each and may run into the
    following number ('a1 1 0 015 5' is legal), so they are read as characters rather than by the number pattern,
    which would read '015' as fifteen.
    """
    position = 0
    command = None
    argument = 0
    length = len(data)
    while position < length:
        character = data[position]
        if character in " \t\r\n,":
            position += 1
            continue
        if character.isalpha():
            if character not in "MmZzLlHhVvCcSsQqTtAa":
                raise IconError(f"{where}: unknown path command '{character}'")
            command = character.upper()
            argument = 0
            position += 1
            yield character
            continue
        # The fourth and fifth arguments of each arc are flags: one character each.
        if command == "A" and argument % 7 in (3, 4):
            if character not in "01":
                raise IconError(f"{where}: an arc flag is not 0 or 1")
            argument += 1
            position += 1
            yield float(character)
            continue
        match = NUMBER.match(data, position)
        if not match:
            raise IconError(f"{where}: cannot read path data at '{data[position : position + 20]}'")
        position = match.end()
        argument += 1
        yield float(match.group(0))


def reflect(point, control):
    if control is None:
        return point
    return (2 * point[0] - control[0], 2 * point[1] - control[1])


def length(value: str | None, where: str, default: float | None = None) -> float:
    if value is None:
        if default is None:
            raise IconError(f"{where}: a required length is missing")
        return default
    text = value.strip()
    if text.endswith("px"):
        text = text[:-2]
    try:
        return float(text)
    except ValueError:
        raise IconError(f"{where}: '{value}' is not a length in user units") from None


def ellipse_outline(cx, cy, rx, ry):
    k = KAPPA
    return [
        (MOVE, [(cx + rx, cy)]),
        (CUBIC, [(cx + rx, cy + k * ry), (cx + k * rx, cy + ry), (cx, cy + ry)]),
        (CUBIC, [(cx - k * rx, cy + ry), (cx - rx, cy + k * ry), (cx - rx, cy)]),
        (CUBIC, [(cx - rx, cy - k * ry), (cx - k * rx, cy - ry), (cx, cy - ry)]),
        (CUBIC, [(cx + k * rx, cy - ry), (cx + rx, cy - k * ry), (cx + rx, cy)]),
        (CLOSE, []),
    ]


def shape_outline(element, tag: str, where: str):
    get = element.get
    if tag == "path":
        return parse_path(get("d", ""), where)
    if tag == "rect":
        x, y = length(get("x"), where, 0), length(get("y"), where, 0)
        width, height = length(get("width"), where), length(get("height"), where)
        if width <= 0 or height <= 0:
            return []
        rx_text, ry_text = get("rx"), get("ry")
        rx = length(rx_text, where, 0) if rx_text not in (None, "auto") else None
        ry = length(ry_text, where, 0) if ry_text not in (None, "auto") else None
        if rx is None and ry is None:
            rx = ry = 0.0
        elif rx is None:
            rx = ry
        elif ry is None:
            ry = rx
        rx, ry = min(rx, width / 2), min(ry, height / 2)
        if rx <= 0 or ry <= 0:
            return [
                (MOVE, [(x, y)]),
                (LINE, [(x + width, y)]),
                (LINE, [(x + width, y + height)]),
                (LINE, [(x, y + height)]),
                (CLOSE, []),
            ]
        kx, ky = KAPPA * rx, KAPPA * ry
        r, b = x + width, y + height
        return [
            (MOVE, [(x + rx, y)]),
            (LINE, [(r - rx, y)]),
            (CUBIC, [(r - rx + kx, y), (r, y + ry - ky), (r, y + ry)]),
            (LINE, [(r, b - ry)]),
            (CUBIC, [(r, b - ry + ky), (r - rx + kx, b), (r - rx, b)]),
            (LINE, [(x + rx, b)]),
            (CUBIC, [(x + rx - kx, b), (x, b - ry + ky), (x, b - ry)]),
            (LINE, [(x, y + ry)]),
            (CUBIC, [(x, y + ry - ky), (x + rx - kx, y), (x + rx, y)]),
            (CLOSE, []),
        ]
    if tag == "circle":
        r = length(get("r"), where)
        if r <= 0:
            return []
        return ellipse_outline(length(get("cx"), where, 0), length(get("cy"), where, 0), r, r)
    if tag == "ellipse":
        rx, ry = length(get("rx"), where), length(get("ry"), where)
        if rx <= 0 or ry <= 0:
            return []
        return ellipse_outline(length(get("cx"), where, 0), length(get("cy"), where, 0), rx, ry)
    if tag == "line":
        return [
            (MOVE, [(length(get("x1"), where, 0), length(get("y1"), where, 0))]),
            (LINE, [(length(get("x2"), where, 0), length(get("y2"), where, 0))]),
        ]
    if tag in ("polyline", "polygon"):
        values = numbers(get("points", ""))
        if len(values) % 2:
            raise IconError(f"{where}: an odd number of coordinates in points")
        points = list(zip(values[0::2], values[1::2]))
        if not points:
            return []
        outline = [(MOVE, [points[0]])] + [(LINE, [p]) for p in points[1:]]
        if tag == "polygon":
            outline.append((CLOSE, []))
        return outline
    raise AssertionError(tag)


def transform_outline(outline, matrix):
    return [(verb, [apply(matrix, p) for p in points]) for verb, points in outline]


# --------------------------------------------------------------------------------------------------
# Styles and paint.
# --------------------------------------------------------------------------------------------------


def local_name(tag: str) -> tuple[str | None, str]:
    if tag.startswith("{"):
        namespace, _, name = tag[1:].partition("}")
        return namespace, name
    return None, tag


def declared(element, where: str) -> dict[str, str]:
    """The properties an element sets itself, from its attributes and style attribute; the style attribute wins, as in a
    browser.
    """
    result = {}
    for key, value in element.attrib.items():
        namespace, name = local_name(key)
        if namespace is not None:
            continue
        if name in PROPERTIES or name in INERT:
            result[name] = value.strip()
    style = element.get("style")
    if style:
        for declaration in style.split(";"):
            if not declaration.strip():
                continue
            name, colon, value = declaration.partition(":")
            name = name.strip()
            if not colon:
                raise IconError(f"{where}: cannot read style '{declaration.strip()}'")
            if name.startswith("-inkscape-") or name.startswith("-sodipodi-"):
                continue
            if name not in PROPERTIES and name not in INERT:
                raise IconError(f"{where}: the style property '{name}' is not supported")
            result[name] = value.strip()
    for name, allowed in INERT.items():
        if name in result and allowed is not None and result[name] not in allowed:
            raise IconError(f"{where}: '{name}: {result[name]}' is not supported")
    return result


def parse_color(value: str, where: str) -> tuple[int, int, int] | None:
    text = value.strip().lower()
    if text == "none":
        return None
    text = NAMED_COLORS.get(text, text)
    if re.fullmatch(r"#[0-9a-f]{3}", text):
        return tuple(int(c * 2, 16) for c in text[1:])
    if re.fullmatch(r"#[0-9a-f]{6}", text):
        return tuple(int(text[i : i + 2], 16) for i in (1, 3, 5))
    match = re.fullmatch(r"rgb\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)", text)
    if match:
        channels = tuple(int(c) for c in match.groups())
        if all(0 <= c <= 255 for c in channels):
            return channels
    raise IconError(f"{where}: the color '{value}' is not supported; use #rrggbb")


def opacity(value: str, where: str) -> float:
    try:
        number = float(value[:-1]) / 100 if value.endswith("%") else float(value)
    except ValueError:
        raise IconError(f"{where}: '{value}' is not an opacity") from None
    return min(1.0, max(0.0, number))


@dataclass
class Layer:
    style: int
    fill_rule: int
    cap: int
    join: int
    color: int  # ARGB
    role: int
    width: float
    miter: float
    path: bytes
    clip: bytes | None
    clip_rule: int


@dataclass
class Icon:
    name: str
    width: float
    height: float
    hotspot: tuple[float, float]
    layers: list[Layer] = field(default_factory=list)
    sources: list[Path] = field(default_factory=list)
    anchors: dict[str, tuple[float, float, float, float]] = field(default_factory=dict)


def encode_path(outline, where: str) -> bytes:
    verbs = []
    points = []
    for verb, coordinates in outline:
        verbs.append(verb)
        points.extend(coordinates)
    for x, y in points:
        if not (math.isfinite(x) and math.isfinite(y)):
            raise IconError(f"{where}: a coordinate is not finite")
    data = struct.pack("<2I", len(verbs), len(points)) + bytes(verbs)
    data += b"\0" * (-len(data) % 4)
    for x, y in points:
        data += struct.pack("<2f", x, y)
    return data


class Compiler:
    def __init__(self, source: Path, colors: dict[tuple[int, int, int], int], anchors: list[str] = ()):
        self.source = source
        self.colors = colors
        self.layers: list[Layer] = []
        self.clips: dict[str, ElementTree.Element] = {}

        # Shapes the manifest names, by ID, as places code draws into. Each is recorded as its bounding rectangle and
        # not drawn, so it can be given any color for visibility while authoring.
        self.wanted = set(anchors)
        self.anchors: dict[str, tuple[float, float, float, float]] = {}

    def where(self, element) -> str:
        _, tag = local_name(element.tag)
        identifier = element.get("id")
        return f"{self.source}: <{tag}{' id=' + repr(identifier) if identifier else ''}>"

    def compile(self):
        try:
            root = ElementTree.parse(self.source).getroot()
        except ElementTree.ParseError as error:
            raise IconError(f"{self.source}: {error}") from None
        namespace, tag = local_name(root.tag)
        if namespace != SVG or tag != "svg":
            raise IconError(f"{self.source}: the root is not an SVG <svg> element")
        view = numbers(root.get("viewBox", ""))
        if len(view) != 4 or view[2] <= 0 or view[3] <= 0:
            raise IconError(f"{self.source}: the root needs a viewBox with a positive size")

        for element in root.iter():
            namespace, name = local_name(element.tag)
            if namespace == SVG and name == "clipPath" and element.get("id"):
                self.clips[element.get("id")] = element

        origin = (1.0, 0.0, 0.0, 1.0, -view[0], -view[1])
        properties = dict(DEFAULTS)
        self.visit_children(root, origin, properties, None)
        missing = sorted(self.wanted - set(self.anchors))
        if missing:
            raise IconError(f"{self.source}: no shape has the anchor id {', '.join(repr(m) for m in missing)}")
        return view[2], view[3], self.layers

    def visit_children(self, element, matrix, properties, clip):
        for child in element:
            self.visit(child, matrix, properties, clip)

    def visit(self, element, matrix, inherited, clip):
        namespace, tag = local_name(element.tag)
        if namespace != SVG:
            return  # an editor's own elements: sodipodi:namedview and the like
        if tag in IGNORED or tag == "defs" or tag == "clipPath":
            return
        where = self.where(element)
        if tag not in SHAPES and tag != "g":
            raise IconError(f"{where}: <{tag}> is not supported")

        own = declared(element, where)
        if own.get("display") == "none":
            return
        properties = {k: v for k, v in inherited.items() if k in INHERITED}
        properties.update(own)

        if "transform" in element.attrib:
            matrix = multiply(matrix, parse_transform(element.get("transform"), where))

        reference = own.get("clip-path")
        if reference and reference != "none":
            if clip is not None:
                raise IconError(f"{where}: a clip inside a clip is not supported")
            clip = self.clip(reference, matrix, where)

        identifier = element.get("id")
        if identifier in self.wanted:
            if tag == "g":
                raise IconError(f"{where}: an anchor is a shape, not a group")
            points = [p for _, ps in transform_outline(shape_outline(element, tag, where), matrix) for p in ps]
            if not points:
                raise IconError(f"{where}: an anchor has no extent")
            xs = [x for x, _ in points]
            ys = [y for _, y in points]
            self.anchors[identifier] = (min(xs), min(ys), max(xs) - min(xs), max(ys) - min(ys))
            return

        alpha = opacity(own.get("opacity", "1"), where)
        if tag == "g":
            if alpha < 1 and self.drawables(element) > 1:
                raise IconError(f"{where}: opacity on a group of more than one shape is not supported")
            properties["__opacity"] = str(alpha * float(inherited.get("__opacity", "1")))
            self.visit_children(element, matrix, properties, clip)
            return

        alpha *= float(inherited.get("__opacity", "1"))
        if properties.get("visibility") in ("hidden", "collapse"):
            return
        outline = shape_outline(element, tag, where)
        if not outline:
            return
        path = encode_path(transform_outline(outline, matrix), where)

        fill = parse_color(properties["fill"], where)
        stroke = parse_color(properties["stroke"], where)
        width = length(properties["stroke-width"], where)
        if fill is not None and stroke is not None and width > 0 and alpha < 1:
            raise IconError(f"{where}: opacity on a shape both filled and stroked is not supported")

        # A line has no interior. Everything else is filled, including open subpaths, as SVG fills them.
        if fill is not None and tag != "line":
            self.layers.append(
                Layer(
                    style=FILL,
                    fill_rule=self.rule(properties["fill-rule"], where),
                    cap=0,
                    join=0,
                    color=self.argb(fill, alpha * opacity(properties["fill-opacity"], where)),
                    role=self.colors.get(fill, NO_ROLE),
                    width=0.0,
                    miter=4.0,
                    path=path,
                    clip=clip[0] if clip else None,
                    clip_rule=clip[1] if clip else NONZERO,
                )
            )
        if stroke is not None and width > 0:
            scale = similarity(matrix)
            if scale is None:
                raise IconError(f"{where}: a stroke under a transform that stretches or skews is not supported")
            cap = properties["stroke-linecap"]
            join = properties["stroke-linejoin"]
            if cap not in CAPS:
                raise IconError(f"{where}: the line cap '{cap}' is not supported")
            if join not in JOINS:
                raise IconError(f"{where}: the line join '{join}' is not supported")
            self.layers.append(
                Layer(
                    style=STROKE,
                    fill_rule=NONZERO,
                    cap=CAPS[cap],
                    join=JOINS[join],
                    color=self.argb(stroke, alpha * opacity(properties["stroke-opacity"], where)),
                    role=self.colors.get(stroke, NO_ROLE),
                    width=width * scale,
                    miter=length(properties["stroke-miterlimit"], where),
                    path=path,
                    clip=clip[0] if clip else None,
                    clip_rule=clip[1] if clip else NONZERO,
                )
            )

    def drawables(self, element) -> int:
        count = 0
        for child in element.iter():
            namespace, tag = local_name(child.tag)
            if namespace == SVG and tag in SHAPES:
                count += 1
        return count

    def rule(self, value: str, where: str) -> int:
        if value == "nonzero":
            return NONZERO
        if value == "evenodd":
            return EVENODD
        raise IconError(f"{where}: the fill rule '{value}' is not supported")

    def argb(self, rgb, alpha: float) -> int:
        a = round(alpha * 255)
        return (a << 24) | (rgb[0] << 16) | (rgb[1] << 8) | rgb[2]

    def clip(self, reference: str, matrix, where: str):
        match = re.fullmatch(r"url\(\s*['\"]?#([^'\")]+)['\"]?\s*\)", reference)
        if not match or match.group(1) not in self.clips:
            raise IconError(f"{where}: the clip '{reference}' does not name a <clipPath> in this file")
        element = self.clips[match.group(1)]
        clip_where = self.where(element)
        if element.get("clipPathUnits", "userSpaceOnUse") != "userSpaceOnUse":
            raise IconError(f'{clip_where}: only clipPathUnits="userSpaceOnUse" is supported')
        if "clip-path" in element.attrib:
            raise IconError(f"{clip_where}: a clip inside a clip is not supported")
        if "transform" in element.attrib:
            matrix = multiply(matrix, parse_transform(element.get("transform"), clip_where))

        shapes = []
        for child in element:
            namespace, tag = local_name(child.tag)
            if namespace != SVG or tag in IGNORED:
                continue
            if tag not in SHAPES:
                raise IconError(f"{self.where(child)}: <{tag}> is not supported in a <clipPath>")
            shapes.append(child)
        if len(shapes) != 1:
            raise IconError(f"{clip_where}: a <clipPath> must hold exactly one shape")
        shape = shapes[0]
        _, tag = local_name(shape.tag)
        shape_where = self.where(shape)
        own = declared(shape, shape_where)
        if "clip-path" in own:
            raise IconError(f"{shape_where}: a clip inside a clip is not supported")
        rule = self.rule(own.get("clip-rule", element.get("clip-rule", "nonzero")), shape_where)
        if "transform" in shape.attrib:
            matrix = multiply(matrix, parse_transform(shape.get("transform"), shape_where))
        outline = shape_outline(shape, tag, shape_where)
        return encode_path(transform_outline(outline, matrix), shape_where), rule


# --------------------------------------------------------------------------------------------------
# Manifests and bundles.
# --------------------------------------------------------------------------------------------------


def read_manifest(path: Path):
    try:
        manifest = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise IconError(f"{path}: {error}") from None

    if not isinstance(manifest, dict) or set(manifest) - {"colors", "icons"}:
        raise IconError(f"{path}: a manifest holds only 'colors' and 'icons'")

    roles: list[str] = []
    colors: dict[tuple[int, int, int], int] = {}
    for color, role in manifest.get("colors", {}).items():
        rgb = parse_color(color, f"{path}: colors")
        if rgb is None:
            raise IconError(f"{path}: colors: 'none' is not a color")
        if not isinstance(role, str) or not ROLE_NAME.match(role):
            raise IconError(f"{path}: colors: '{role}' is not a role name")
        if rgb in colors:
            raise IconError(f"{path}: colors: {color} is listed twice")
        if role not in roles:
            roles.append(role)
        colors[rgb] = roles.index(role)

    icons = manifest.get("icons")
    if not isinstance(icons, dict) or not icons:
        raise IconError(f"{path}: 'icons' must name at least one icon")

    result = []
    for name, entry in icons.items():
        where = f"{path}: icons.{name}"
        if not NAME.match(name):
            raise IconError(f"{where}: an icon name is lower case words joined by hyphens")
        if not isinstance(entry, dict) or set(entry) - {"source", "hotspot", "anchors"} or "source" not in entry:
            raise IconError(f"{where}: an icon holds a 'source' and optionally a 'hotspot' and 'anchors'")
        anchors = entry.get("anchors", [])
        if (
            not isinstance(anchors, list)
            or not all(isinstance(a, str) and NAME.match(a) for a in anchors)
            or len(set(anchors)) != len(anchors)
        ):
            raise IconError(f"{where}: anchors are a list of distinct lower-case hyphenated ids")
        hotspot = entry.get("hotspot", [0, 0])
        if (
            not isinstance(hotspot, list)
            or len(hotspot) != 2
            or not all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in hotspot)
        ):
            raise IconError(f"{where}: a hotspot is [x, y]")
        source = path.parent / entry["source"]
        compiler = Compiler(source, colors, anchors)
        width, height, layers = compiler.compile()
        if not layers:
            raise IconError(f"{source}: draws nothing")
        result.append(
            Icon(name, width, height, (float(hotspot[0]), float(hotspot[1])), layers, [source], compiler.anchors)
        )
    return roles, result


def build_bundle(roles: list[str], icons: list[Icon]) -> bytes:
    icons = sorted(icons, key=lambda icon: icon.name.encode())
    layers = [layer for icon in icons for layer in icon.layers]

    anchor_count = sum(len(icon.anchors) for icon in icons)

    icons_offset = HEADER.size
    roles_offset = icons_offset + ICON.size * len(icons)
    anchors_offset = roles_offset + ROLE.size * len(roles)
    layers_offset = anchors_offset + ANCHOR.size * anchor_count
    paths_offset = layers_offset + LAYER.size * len(layers)

    # Each outline once, however many layers draw or clip with it.
    paths: dict[bytes, int] = {}
    path_data = bytearray()
    for layer in layers:
        for data in (layer.path, layer.clip):
            if data is not None and data not in paths:
                paths[data] = paths_offset + len(path_data)
                path_data += data

    strings_offset = paths_offset + len(path_data)
    strings = bytearray()

    def string(text: str) -> tuple[int, int]:
        encoded = text.encode()
        offset = strings_offset + len(strings)
        strings.extend(encoded)
        return offset, len(encoded)

    icon_table = bytearray()
    anchor_table = bytearray()
    first = 0
    first_anchor = 0
    for icon in icons:
        offset, size = string(icon.name)
        icon_table += ICON.pack(
            offset,
            size,
            icon.width,
            icon.height,
            *icon.hotspot,
            first,
            len(icon.layers),
            first_anchor,
            len(icon.anchors),
            # Compiled icons are drawn from layers; only the system's own writer makes pictures.
            0,
            0,
        )
        first += len(icon.layers)
        # Sorted by name within the icon, so the reader can binary search them as it does icons.
        for anchor in sorted(icon.anchors, key=str.encode):
            anchor_table += ANCHOR.pack(*string(anchor), *icon.anchors[anchor])
        first_anchor += len(icon.anchors)

    role_table = bytearray()
    for role in roles:
        role_table += ROLE.pack(*string(role))

    layer_table = bytearray()
    for layer in layers:
        layer_table += LAYER.pack(
            layer.style,
            layer.fill_rule,
            layer.cap,
            layer.join,
            layer.color,
            layer.role,
            layer.width,
            layer.miter,
            paths[layer.path],
            paths[layer.clip] if layer.clip is not None else 0,
            layer.clip_rule,
        )

    total = strings_offset + len(strings)
    header = HEADER.pack(
        MAGIC,
        VERSION,
        total,
        len(icons),
        icons_offset,
        len(roles),
        roles_offset,
        len(layers),
        layers_offset,
        anchor_count,
        anchors_offset,
        0,
        paths_offset,
    )
    return header + icon_table + role_table + anchor_table + layer_table + path_data + strings


def constant(name: str) -> str:
    return "k" + "".join(part.capitalize() for part in name.split("-"))


def build_header(manifest: Path, set_name: str, icons: list[Icon]) -> str:
    namespace = manifest.stem.replace("-", "_")
    lines = [
        f"// Generated by tools/mkicons.py from icons/{manifest.name}. Do not edit.",
        "#pragma once",
        "#include <string_view>",
        "",
        f"namespace desktop::icons::{namespace} {{",
        f"// The bundle's name, for drawing::Icons::open: /Desktop/Icons/{set_name}.icons.",
        f'inline constexpr std::string_view kSet = "{set_name}";',
        "",
    ]
    for icon in sorted(icons, key=lambda icon: icon.name):
        lines.append(f'inline constexpr std::string_view {constant(icon.name)} = "{icon.name}";')
    anchors = sorted({anchor for icon in icons for anchor in icon.anchors})
    if anchors:
        lines += ["", "// The anchors the set's icons declare, for drawing::Icon::anchor.", "namespace anchors {"]
        for anchor in anchors:
            lines.append(f'inline constexpr std::string_view {constant(anchor)} = "{anchor}";')
        lines.append("} // namespace anchors")
    lines.append(f"}} // namespace desktop::icons::{namespace}")
    return "\n".join(lines) + "\n"


def set_name(manifest: Path) -> str:
    return "".join(part.capitalize() for part in manifest.stem.split("-"))


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--header", type=Path)
    parser.add_argument("--depfile", type=Path)
    arguments = parser.parse_args(argv)

    try:
        roles, icons = read_manifest(arguments.manifest)
    except IconError as error:
        print(f"mkicons: {error}", file=sys.stderr)
        return 1

    arguments.output.write_bytes(build_bundle(roles, icons))
    if arguments.header:
        arguments.header.write_text(build_header(arguments.manifest, set_name(arguments.manifest), icons))
    if arguments.depfile:
        sources = [arguments.manifest] + [source for icon in icons for source in icon.sources]
        escaped = " ".join(str(os.path.abspath(s)).replace(" ", "\\ ") for s in sources)
        arguments.depfile.write_text(f"{arguments.output}: {escaped}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
