#!/usr/bin/env python3
"""Test the icon compiler: path data, shapes, transforms, styles, clips, what it refuses, and the
bundle it writes. library/drawing/icons_test.cpp reads the installed bundles from the other side."""

from __future__ import annotations

import importlib.util
import json
import math
import struct
import sys
import tempfile
import unittest
from pathlib import Path


def load(name: str):
    path = Path(__file__).with_name(name)
    spec = importlib.util.spec_from_file_location(name.removesuffix(".py"), path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    # Registered before it runs, because its dataclasses look their own module up by name.
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


mkicons = load("mkicons.py")
MOVE, LINE, QUAD, CUBIC, CLOSE = mkicons.MOVE, mkicons.LINE, mkicons.QUAD, mkicons.CUBIC, mkicons.CLOSE


def decode_path(data: bytes):
    verbs, points = struct.unpack_from("<2I", data)
    kinds = list(data[8 : 8 + verbs])
    start = 8 + ((verbs + 3) & ~3)
    coordinates = [struct.unpack_from("<2f", data, start + 8 * i) for i in range(points)]
    return kinds, coordinates


class Workspace:
    """A manifest and its SVGs in a temporary directory."""

    def __init__(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)

    def svg(self, name: str, body: str, view: str = "0 0 10 10", extra: str = "") -> str:
        text = f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{view}" {extra}>{body}</svg>'
        (self.root / name).write_text(text)
        return name

    def manifest(self, icons: dict, colors: dict | None = None) -> Path:
        path = self.root / "set.json"
        content = {"icons": icons}
        if colors is not None:
            content["colors"] = colors
        path.write_text(json.dumps(content))
        return path

    def compile(self, body: str, colors: dict | None = None, **options):
        self.svg("icon.svg", body, **options)
        roles, icons = mkicons.read_manifest(self.manifest({"icon": {"source": "icon.svg"}}, colors))
        return roles, icons[0]

    def close(self):
        self.directory.cleanup()


class CompilerTest(unittest.TestCase):
    def setUp(self):
        self.work = Workspace()

    def tearDown(self):
        self.work.close()

    def layers(self, body: str, **options):
        return self.work.compile(body, **options)[1].layers

    def drawn(self, body: str):
        """The layers of an SVG, without the manifest's refusal of one that draws nothing."""
        return mkicons.Compiler(self.work.root / self.work.svg("icon.svg", body), {}).compile()[2]

    def refuses(self, body: str, fragment: str, **options):
        with self.assertRaises(mkicons.IconError) as raised:
            self.work.compile(body, **options)
        self.assertIn(fragment, str(raised.exception))

    def assertPoints(self, got, wanted):
        self.assertEqual(len(got), len(wanted), got)
        for (x, y), (u, v) in zip(got, wanted):
            self.assertAlmostEqual(x, u, places=4)
            self.assertAlmostEqual(y, v, places=4)


class PathDataTest(CompilerTest):
    def path(self, data: str):
        return decode_path(self.layers(f'<path d="{data}"/>')[0].path)

    def test_absolute_and_relative(self):
        verbs, points = self.path("M1 1 L3 1 l0 2 H0 v-1 h1 V0 z")
        self.assertEqual(verbs, [MOVE, LINE, LINE, LINE, LINE, LINE, LINE, CLOSE])
        self.assertPoints(points, [(1, 1), (3, 1), (3, 3), (0, 3), (0, 2), (1, 2), (1, 0)])

    def test_implicit_lineto_after_moveto(self):
        verbs, points = self.path("m1 1 2 0 0 2")
        self.assertEqual(verbs, [MOVE, LINE, LINE])
        self.assertPoints(points, [(1, 1), (3, 1), (3, 3)])

    def test_packed_numbers(self):
        _, points = self.path("M.5.5L-1-1 1e1,2E0")
        self.assertPoints(points, [(0.5, 0.5), (-1, -1), (10, 2)])

    def test_close_returns_to_the_subpath_start(self):
        _, points = self.path("M2 2 L4 2 Z l1 1")
        self.assertPoints(points, [(2, 2), (4, 2), (3, 3)])

    def test_smooth_curves_reflect_their_control_points(self):
        _, points = self.path("M0 0 C1 0 2 1 2 2 S3 4 4 4")
        self.assertPoints(points[4:6], [(2, 3), (3, 4)])
        _, points = self.path("M0 0 Q1 0 2 2 T4 4")
        self.assertPoints(points[3:5], [(3, 4), (4, 4)])
        # With no curve before it, a smooth curve's first control point is the current point.
        _, points = self.path("M1 1 S2 2 3 3")
        self.assertPoints(points[1:2], [(1, 1)])

    def test_arcs_become_cubics_on_the_circle(self):
        verbs, points = self.path("M0 5 A5 5 0 0 1 10 5")
        self.assertEqual(verbs, [MOVE, CUBIC, CUBIC])
        self.assertPoints(points[-1:], [(10, 5)])
        # The midpoint of the half circle over the top is its top.
        self.assertPoints(points[3:4], [(5, 0)])

    def test_arc_flags_may_run_into_numbers(self):
        _, packed = self.path("M0 5 a5 5 0 0110 0")
        _, spaced = self.path("M0 5 a5 5 0 0 1 10 0")
        self.assertEqual(packed, spaced)

    def test_arcs_with_radii_too_small_are_scaled_up(self):
        verbs, points = self.path("M0 5 A1 1 0 0 1 10 5")
        self.assertEqual(verbs[0], MOVE)
        self.assertPoints(points[3:4], [(5, 0)])

    def test_bad_path_data_is_refused(self):
        self.refuses('<path d="L1 1"/>', "does not begin with a moveto")
        self.refuses('<path d="1 1"/>', "begins with a number")
        self.refuses('<path d="M1 1 L2"/>', "ends in the middle")
        self.refuses('<path d="M1 1 X2 2"/>', "unknown path command")
        self.refuses('<path d="M0 0 A1 1 0 2 1 3 3"/>', "arc flag")


class ShapesTest(CompilerTest):
    def test_rect(self):
        verbs, points = decode_path(self.layers('<rect x="1" y="2" width="3" height="4"/>')[0].path)
        self.assertEqual(verbs, [MOVE, LINE, LINE, LINE, CLOSE])
        self.assertPoints(points, [(1, 2), (4, 2), (4, 6), (1, 6)])

    def test_rounded_rect_clamps_its_radii(self):
        verbs, points = decode_path(self.layers('<rect width="4" height="2" rx="5"/>')[0].path)
        self.assertEqual(verbs.count(CUBIC), 4)
        xs = [x for x, _ in points]
        ys = [y for _, y in points]
        self.assertAlmostEqual(min(xs), 0)
        self.assertAlmostEqual(max(xs), 4)
        self.assertAlmostEqual(max(ys), 2)

    def test_circle_and_ellipse(self):
        _, points = decode_path(self.layers('<circle cx="5" cy="5" r="2"/>')[0].path)
        self.assertPoints([points[0]], [(7, 5)])
        for x, y in [points[3], points[6], points[9]]:
            self.assertAlmostEqual(math.hypot(x - 5, y - 5), 2, places=5)
        _, points = decode_path(self.layers('<ellipse cx="5" cy="5" rx="3" ry="1"/>')[0].path)
        self.assertPoints([points[0], points[3]], [(8, 5), (5, 6)])

    def test_polygon_closes_and_polyline_does_not(self):
        verbs, _ = decode_path(self.layers('<polygon points="0,0 1,0 1,1"/>')[0].path)
        self.assertEqual(verbs[-1], CLOSE)
        verbs, _ = decode_path(self.layers('<polyline points="0 0 1 0 1 1"/>')[0].path)
        self.assertEqual(verbs, [MOVE, LINE, LINE])

    def test_a_line_is_never_filled(self):
        layers = self.layers('<line x1="0" y1="0" x2="5" y2="5" stroke="#000"/>')
        self.assertEqual([layer.style for layer in layers], [mkicons.STROKE])

    def test_empty_shapes_draw_nothing(self):
        self.assertEqual(self.drawn('<rect width="0" height="3"/><circle r="0"/><path d=""/>'), [])


class TransformTest(CompilerTest):
    def points(self, body: str):
        return decode_path(self.layers(body)[0].path)[1]

    def test_transforms_compose_outer_first(self):
        points = self.points('<g transform="translate(5 0)"><rect transform="scale(2)" width="1" height="1"/></g>')
        self.assertPoints(points, [(5, 0), (7, 0), (7, 2), (5, 2)])

    def test_a_list_applies_left_to_right_as_nesting(self):
        points = self.points('<rect transform="translate(5,0) scale(2)" width="1" height="1"/>')
        self.assertPoints(points, [(5, 0), (7, 0), (7, 2), (5, 2)])

    def test_rotate_about_a_point(self):
        points = self.points('<path d="M6 5 L7 5" transform="rotate(90 5 5)"/>')
        self.assertPoints(points, [(5, 6), (5, 7)])

    def test_the_view_box_origin_is_moved_to_zero(self):
        _, icon = self.work.compile('<rect x="10" y="20" width="1" height="1"/>', view="10 20 5 5")
        self.assertEqual((icon.width, icon.height), (5, 5))
        self.assertPoints(decode_path(icon.layers[0].path)[1][:1], [(0, 0)])

    def test_stroke_width_follows_a_uniform_scale(self):
        layers = self.layers('<path d="M0 0 L1 1" transform="scale(3)" stroke="#000" stroke-width="0.5"/>')
        self.assertAlmostEqual(layers[-1].width, 1.5)

    def test_a_stroke_under_a_stretch_is_refused(self):
        self.refuses('<path d="M0 0 L1 1" transform="scale(1 2)" stroke="#000"/>', "stretches or skews")
        self.refuses('<path d="M0 0 L1 1" transform="skewX(10)" stroke="#000"/>', "stretches or skews")
        # A fill under one is fine: its points carry the whole of the transform.
        self.assertEqual(len(self.layers('<path d="M0 0 L1 1 L0 1z" transform="scale(1 2)"/>')), 1)


class StyleTest(CompilerTest):
    def test_defaults_are_a_black_fill_and_no_stroke(self):
        layers = self.layers('<rect width="1" height="1"/>')
        self.assertEqual(len(layers), 1)
        self.assertEqual(layers[0].style, mkicons.FILL)
        self.assertEqual(layers[0].color, 0xFF000000)

    def test_fill_then_stroke(self):
        layers = self.layers(
            '<rect width="1" height="1" fill="#fff" stroke="#f00" stroke-linecap="round" stroke-linejoin="bevel"/>'
        )
        self.assertEqual([layer.style for layer in layers], [mkicons.FILL, mkicons.STROKE])
        self.assertEqual(layers[1].color, 0xFFFF0000)
        self.assertEqual((layers[1].cap, layers[1].join), (1, 2))

    def test_style_attribute_wins_and_properties_inherit(self):
        layers = self.layers(
            '<g fill="#00f" stroke-width="3"><rect width="1" height="1" fill="#0f0" style="fill:#f00;stroke:#000"/></g>'
        )
        self.assertEqual(layers[0].color, 0xFFFF0000)
        self.assertEqual(layers[1].width, 3)

    def test_opacity_is_folded_into_the_color(self):
        layers = self.layers('<g opacity="0.5"><rect width="1" height="1" fill-opacity="0.5"/></g>')
        self.assertEqual(layers[0].color >> 24, round(0.25 * 255))

    def test_editor_noise_is_accepted(self):
        body = (
            '<sodipodi:namedview xmlns:sodipodi="http://sodipodi.sourceforge.net/DTD/sodipodi-0.dtd"/>'
            "<title>t</title>"
            '<rect width="1" height="1" style="stroke-dasharray:none;paint-order:normal;-inkscape-stroke:none" '
            'xmlns:inkscape="http://www.inkscape.org/namespaces/inkscape" inkscape:label="x"/>'
        )
        self.assertEqual(len(self.layers(body)), 1)

    def test_hidden_things_draw_nothing(self):
        self.assertEqual(
            self.drawn('<rect width="1" height="1" display="none"/><rect width="1" height="1" visibility="hidden"/>'),
            [],
        )

    def test_what_is_outside_the_profile_is_refused(self):
        self.refuses("<text>x</text>", "<text> is not supported")
        self.refuses('<rect width="1" height="1" fill="url(#g)"/>', "color")
        self.refuses('<rect width="1" height="1" fill="currentColor"/>', "color")
        self.refuses('<rect width="1" height="1" style="filter:url(#f)"/>', "not supported")
        self.refuses('<rect width="1" height="1" style="font-size:3"/>', "font-size")
        self.refuses('<rect width="1em" height="1"/>', "user units")
        self.refuses('<g opacity="0.5"><rect width="1" height="1"/><rect width="1" height="1"/></g>', "group")
        self.refuses('<rect width="1" height="1" opacity="0.5" stroke="#000"/>', "both filled and stroked")

    def test_a_view_box_is_required(self):
        (self.work.root / "icon.svg").write_text('<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10"/>')
        with self.assertRaises(mkicons.IconError):
            mkicons.read_manifest(self.work.manifest({"icon": {"source": "icon.svg"}}))


class RoleTest(CompilerTest):
    def test_mapped_colors_carry_their_role(self):
        roles, icon = self.work.compile(
            '<rect width="1" height="1" fill="#FFF" stroke="#000"/><rect width="1" height="1" fill="#123456"/>',
            colors={"#000000": "text", "#ffffff": "background"},
        )
        self.assertEqual(roles, ["text", "background"])
        self.assertEqual([layer.role for layer in icon.layers], [1, 0, mkicons.NO_ROLE])
        # The authored color is kept, for a caller whose palette does not name the role.
        self.assertEqual(icon.layers[0].color, 0xFFFFFFFF)

    def test_bad_color_maps_are_refused(self):
        with self.assertRaises(mkicons.IconError):
            self.work.compile('<rect width="1" height="1"/>', colors={"#000000": "Not A Role"})
        with self.assertRaises(mkicons.IconError):
            self.work.compile('<rect width="1" height="1"/>', colors={"#000": "a", "#000000": "b"})


class ClipTest(CompilerTest):
    CLIP = '<defs><clipPath id="c"><rect width="4" height="4"/></clipPath></defs>'

    def test_a_clip_applies_to_the_shape_and_to_a_group(self):
        layers = self.layers(self.CLIP + '<rect width="9" height="9" clip-path="url(#c)" stroke="#000"/>')
        self.assertEqual(len(layers), 2)
        self.assertTrue(all(layer.clip is not None for layer in layers))
        self.assertEqual(layers[0].clip, layers[1].clip)
        layers = self.layers(
            self.CLIP + '<g clip-path="url(#c)"><rect width="9" height="9"/></g><rect width="1" height="1"/>'
        )
        self.assertIsNotNone(layers[0].clip)
        self.assertIsNone(layers[1].clip)

    def test_a_clip_follows_the_transform_of_what_it_clips(self):
        layers = self.layers(self.CLIP + '<rect transform="translate(1 1)" width="9" height="9" clip-path="url(#c)"/>')
        self.assertPoints(decode_path(layers[0].clip)[1][:1], [(1, 1)])

    def test_clips_outside_the_profile_are_refused(self):
        self.refuses('<rect width="1" height="1" clip-path="url(#missing)"/>', "does not name")
        self.refuses(
            '<defs><clipPath id="c"><rect width="1" height="1"/><rect width="2" height="2"/></clipPath></defs>'
            '<rect width="1" height="1" clip-path="url(#c)"/>',
            "exactly one shape",
        )
        self.refuses(
            self.CLIP + '<g clip-path="url(#c)"><rect width="1" height="1" clip-path="url(#c)"/></g>',
            "clip inside a clip",
        )
        self.refuses(
            '<defs><clipPath id="c" clipPathUnits="objectBoundingBox"><rect width="1" height="1"/></clipPath></defs>'
            '<rect width="1" height="1" clip-path="url(#c)"/>',
            "userSpaceOnUse",
        )


class ManifestTest(CompilerTest):
    def test_names_and_fields_are_checked(self):
        self.work.svg("icon.svg", '<rect width="1" height="1"/>')
        for icons in [
            {"Bad Name": {"source": "icon.svg"}},
            {"icon": {"source": "icon.svg", "size": [1, 1]}},
            {"icon": {"source": "icon.svg", "hotspot": [1]}},
            {"icon": {}},
            {},
        ]:
            with self.assertRaises(mkicons.IconError, msg=str(icons)):
                mkicons.read_manifest(self.work.manifest(icons))

    def test_an_icon_that_draws_nothing_is_refused(self):
        self.work.svg("icon.svg", "")
        with self.assertRaises(mkicons.IconError):
            mkicons.read_manifest(self.work.manifest({"icon": {"source": "icon.svg"}}))


class AnchorTest(CompilerTest):
    def compile(self, body: str, anchors: list):
        self.work.svg("icon.svg", body)
        _, icons = mkicons.read_manifest(self.work.manifest({"icon": {"source": "icon.svg", "anchors": anchors}}))
        return icons[0]

    def test_an_anchor_is_its_bounds_and_is_not_drawn(self):
        icon = self.compile(
            '<rect width="9" height="9"/><g transform="translate(1 2)"><circle id="dot" cx="2" cy="2" r="1"/></g>',
            ["dot"],
        )
        self.assertEqual(len(icon.layers), 1)
        x, y, width, height = icon.anchors["dot"]
        self.assertAlmostEqual(x, 2)
        self.assertAlmostEqual(y, 3)
        self.assertAlmostEqual(width, 2)
        self.assertAlmostEqual(height, 2)

    def test_bad_anchors_are_refused(self):
        for body, anchors, fragment in [
            ('<rect width="1" height="1"/>', ["missing"], "no shape"),
            ('<rect width="1" height="1"/><g id="group"><rect width="1" height="1"/></g>', ["group"], "not a group"),
            ('<rect width="1" height="1"/>', ["Bad"], "anchors are"),
            ('<rect width="1" height="1" id="a"/><rect width="1" height="1"/>', ["a", "a"], "anchors are"),
        ]:
            with self.subTest(anchors=anchors), self.assertRaises(mkicons.IconError) as raised:
                self.compile(body, anchors)
            self.assertIn(fragment, str(raised.exception))


class BundleTest(CompilerTest):
    def bundle(self):
        self.work.svg(
            "b.svg",
            '<path d="M0 0 L1 1" stroke="#000" clip-path="url(#c)"/>'
            '<defs><clipPath id="c"><path d="M0 0 L1 1"/></clipPath></defs>',
        )
        self.work.svg(
            "a.svg",
            '<rect width="2" height="3"/><rect id="spot" x="0.5" y="1" width="1" height="1.5"/>',
            view="0 0 2 3",
        )
        roles, icons = mkicons.read_manifest(
            self.work.manifest(
                {"zeta": {"source": "b.svg", "hotspot": [1, 2]}, "alpha": {"source": "a.svg", "anchors": ["spot"]}},
                {"#000000": "text"},
            )
        )
        return mkicons.build_bundle(roles, icons), icons

    def test_layout(self):
        data, _ = self.bundle()
        (
            magic,
            version,
            size,
            icon_count,
            icons,
            role_count,
            _,
            layer_count,
            layers,
            anchor_count,
            anchors,
            picture_count,
            _,
        ) = mkicons.HEADER.unpack_from(data)
        self.assertEqual((magic, version, size), (b"DICN", 3, len(data)))
        self.assertEqual(picture_count, 0)
        self.assertEqual(anchor_count, 1)
        name, length, *rectangle = mkicons.ANCHOR.unpack_from(data, anchors)
        self.assertEqual(data[name : name + length], b"spot")
        self.assertEqual(rectangle, [0.5, 1.0, 1.0, 1.5])
        self.assertEqual((icon_count, role_count), (2, 1))

        # Sorted by name, so the reader can search.
        entries = [mkicons.ICON.unpack_from(data, icons + i * mkicons.ICON.size) for i in range(icon_count)]
        names = [data[e[0] : e[0] + e[1]].decode() for e in entries]
        self.assertEqual(names, ["alpha", "zeta"])
        self.assertEqual(entries[0][2:4], (2.0, 3.0))
        self.assertEqual(entries[1][4:6], (1.0, 2.0))
        self.assertEqual(sum(e[7] for e in entries), layer_count)
        self.assertEqual((entries[0][8], entries[0][9]), (0, 1))
        self.assertEqual(entries[1][9], 0)
        self.assertEqual([e[11] for e in entries], [0, 0])

        # The stroke and its clip are the same outline, stored once.
        layer = mkicons.LAYER.unpack_from(data, layers + entries[1][6] * mkicons.LAYER.size)
        self.assertEqual(layer[8], layer[9])
        self.assertEqual(layer[5], 0)  # the text role

    def test_output_is_deterministic(self):
        first, _ = self.bundle()
        second, _ = self.bundle()
        self.assertEqual(first, second)

    def test_header(self):
        _, icons = self.bundle()
        header = mkicons.build_header(Path("my-set.json"), "MySet", icons)
        self.assertIn("namespace desktop::icons::my_set {", header)
        self.assertIn('kSet = "MySet"', header)
        self.assertIn('kAlpha = "alpha"', header)
        self.assertIn("namespace anchors {", header)
        self.assertIn('kSpot = "spot"', header)
        self.assertEqual(mkicons.constant("resize-ew"), "kResizeEw")
        self.assertEqual(mkicons.set_name(Path("text-cursors.json")), "TextCursors")


class InstalledSetsTest(unittest.TestCase):
    """Every manifest under icons/ compiles."""

    def test_every_set_compiles(self):
        directory = Path(__file__).resolve().parent.parent / "icons"
        manifests = sorted(directory.glob("*.json"))
        self.assertTrue(manifests)
        for manifest in manifests:
            with self.subTest(manifest=manifest.name):
                roles, icons = mkicons.read_manifest(manifest)
                self.assertTrue(icons)
                mkicons.build_bundle(roles, icons)


if __name__ == "__main__":
    unittest.main()
