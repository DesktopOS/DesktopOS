# Icons

The system's vector pictures (the pointer, a window frame's buttons and icon, and the UI framework's
icons) are authored as SVG here and compiled at build time into one bundle per set. The running
system reads the bundles, not the SVGs, so nothing that draws parses XML or loads an SVG renderer.

| Set | Manifest | Installed at | Used by |
|---|---|---|---|
| Apps | [apps.json](apps.json) | `/Desktop/Icons/Apps.icons` | the icons of the system's applications, which their manifests' launcher entries name; drawn as authored, with no color roles. See [launcher.md](../apps/shell/launcher.md#icons) |
| Controls | [controls.json](controls.json) | `/Desktop/Icons/Controls.icons` | the UI framework's control and status pictures through `ui::Pictures`; see [icons](../library/ui/README.md#icons-and-alignment) |
| Cursors | [cursors.json](cursors.json) | `/Desktop/Icons/Cursors.icons` | the Compositor's pointer; the names are what `Window.setCursor` accepts ([cursors](../services/windows.md#cursors)) |
| Window | [window.json](window.json) | `/Desktop/Icons/Window.icons` | the Compositor's window frames |

A bundle can carry a set of its own, `Icons.icons`, which the SDK compiles with the same tool; see
[bundle icons](../library/sdk.md#bundle-icons).

## Pipeline

```mermaid
flowchart LR
  A[icons/set.json + SVGs] --> B[tools/mkicons.py]
  B --> C[Set.icons on the system volume]
  B --> D["icons/set.h: generated names"]
  C --> E[drawing::Icons, mapped read-only]
  E --> F[drawing::Icon: SkPaths it owns]
  D --> G[callers name icons by constant]
```

[tools/mkicons.py](../tools/mkicons.py) resolves everything it can: shapes and arcs become cubic
outlines, transforms are applied to the points, styles are resolved to one paint per layer, and
identical outlines are stored once. Anything outside the profile below is a build error naming the
file and element. [icons/meson.build](meson.build) runs it once per set, with a depfile so editing
an SVG rebuilds its bundle.

[`drawing::Icons`](../user-include/drawing/icons.h) opens a set by name, checks every table, path
and offset in it once, and afterwards finds icons by binary search over their names. `find` builds
an `Icon` holding Skia paths and paints; it owns them and does not borrow the bundle, so a caller
keeps the icons it needs and can close the set. The bundle and its protocol carry no Skia types.
`Icon::draw` issues ordinary canvas commands, so it is not tied to CPU pixels.

## Adding an icon

1. Draw it as SVG with a `viewBox` whose size is the icon's size in logical units. The Window set's
   close glyph is `0 0 8 8`, which is eight by eight logical units at every density.
2. Add it to its set's manifest. A new set is a new manifest here and an entry in `icon_sets` in
   [meson.build](meson.build).
3. Refer to it by the generated constant: `#include <icons/window.h>` declares
   `desktop::icons::window::kClose`, so a misspelled name does not compile. The build root must be on
   the include path, which `icon_include_flags` supplies.

`tools/mkicons_test.py` compiles every manifest here, and the `icon sets` host test
([icons_test.cpp](../library/drawing/icons_test.cpp)) draws every installed icon at scales 1, 1.5 and
2, checking that each draws more ink at a larger scale and none outside its size.

### Drawing for every scale

Icons other than cursors are [fitted](../library/drawing/README.md#fitted-icons) to whole pixels at
the scale they are drawn at. What helps them come out well at 125%, 150% and 167% as well as at 100%:

- Put the edges of filled shapes on whole units, and the middles of 1-unit strokes on half units.
- Use strokes 1 unit wide for an outline and at least 1.4 for a bolder line. A width such as 1.2
  rounds up to 2 pixels at 125%, where everything else is 1.
- Make repeated details, such as teeth and chips, at least 2 units wide, and give shapes above one
  another the same sides. Rows of single units come out uneven.
- Make the icon symmetric about the middle of its viewBox where the subject is.
- Draw curves and slopes as contours of their own, apart from the straight strokes, so that they
  keep their weight.

## Manifest

```json
{
  "colors": { "#000000": "text", "#ffffff": "background" },
  "icons": {
    "arrow": { "source": "cursors/arrow.svg", "hotspot": [1, 1] },
    "battery": { "source": "controls/battery.svg", "anchors": ["level"] }
  }
}
```

- **icons**: lower-case hyphenated names, each with a `source` SVG relative to the manifest and
  optionally:
  - `hotspot`: the point in viewBox units a caller positions the icon by, such as a cursor's tip. It
    defaults to the origin.
  - `anchors`: ids of shapes in the SVG that mark where code draws something the picture cannot
    know, such as a battery's level. Each becomes a named rectangle, the bounds of the shape after
    its transforms, read with `Icon::anchor`. The shape is not drawn, so it can be given any color
    to see it by while editing. The generated header declares the anchor names in a nested
    `anchors` namespace.

  Any other key is an error.
- **colors**: authored colors that stand for theme roles. The compiler records the role on every
  layer painted in that color, and a caller's `drawing::Palette` supplies the role's color at draw
  time. The authored color is kept too, so a role the palette does not name draws as authored.
  Colors not listed stay literal. Mapping by color rather than by an SVG attribute survives any
  editor, because every editor keeps colors and some drop unknown attributes. Author with the
  theme's current values so the SVG previews as the system draws it.

The set's installed name is the manifest's file name capitalized: `window.json` is `Window.icons`
and `text-cursors.json` would be `TextCursors.icons`.

## SVG profile

Accepted:

- `path`, `rect` (with `rx`/`ry`), `circle`, `ellipse`, `line`, `polyline`, `polygon` and `g`. All
  path commands, including arcs and the smooth forms.
- `transform` on any element. A stroke must be under a transform that scales both axes alike, because
  a stroke width is one number.
- Solid `fill` and `stroke` as `#rgb`, `#rrggbb`, `rgb()`, `black`, `white` or `none`.
  `fill-rule`, `stroke-width`, `stroke-linecap`, `stroke-linejoin`, `stroke-miterlimit`,
  `opacity`, `fill-opacity` and `stroke-opacity`, as attributes or in `style`.
- `clip-path` referring to a `<clipPath>` of one shape in user space. A clip cannot be nested inside
  another.
- `display="none"` and `visibility="hidden"`, which draw nothing. `title`, `desc`, `metadata`,
  `defs`, and elements and attributes in other namespaces (an editor's own, such as
  `sodipodi:namedview`) are ignored, as are inert values editors write, such as
  `stroke-dasharray:none`.

Refused: text, images, gradients, patterns, filters, masks, markers, `use`, CSS classes and
`currentColor`. Units other than user units are refused too. Opacity is folded into each layer's
color, so `opacity` below 1 is refused on a group of more than one shape and on a shape both
filled and stroked, where folding would not match group opacity. Gradients are left out until an
icon needs one.

SVG has no stroke that stays on one side of a shape. For an outline outside it, as the cursors'
white outlines are, stroke the shape at twice the width, then fill it again over the stroke; see
[arrow.svg](cursors/arrow.svg). Round joins keep the outline's corners from mitering into spikes.
For an outline inside it, clip the stroke to the same shape.

## Bundle layout

Little-endian, every table four-byte aligned. Offsets are from the start of the file. Version 3.

| Part | Contents |
|---|---|
| Header, 52 bytes | `DICN`, version, file size, icon count and offset, role count and offset, layer count and offset, anchor count and offset, picture count and offset |
| Icons, 48 bytes each | name offset and length, width, height, hotspot x and y (floats), first layer, layer count, first anchor, anchor count, first picture, picture count; sorted by name bytes |
| Roles, 8 bytes each | name offset and length |
| Anchors, 24 bytes each | name offset and length, x, y, width, height (floats); each icon's sorted by name bytes |
| Layers, 32 bytes each | style (fill or stroke), fill rule, cap, join; ARGB color; role index or `0xffffffff`; stroke width; miter limit; path offset; clip offset or 0; clip rule |
| Pictures, 16 bytes each | width and height in pixels, pixel offset and length; each icon's narrowest first |
| Pixels | premultiplied BGRA, row after row |
| Paths | verb count, point count, verbs (move, line, quad, cubic, close) padded to four bytes, then x/y float pairs |
| Strings | UTF-8 names, unterminated |

Nothing outside this tree reads the format, so it changes with the compiler and reader together.

### Pictures

An icon is drawn from layers or from pictures, never both. The compiler makes only layers. Pictures
are for an icon a program gives while the system runs, such as a web application's, which nothing
on the machine compiles from SVG: `drawing::Icons::pictured` writes a set of one icon from them,
each a different width and at most 256 pixels a side, and the reader refuses a picture whose colors
exceed its alpha, which drawing it premultiplied relies on. `Icon::draw` draws the narrowest picture
at least as wide in pixels as the icon covers on the device, or else the widest, scaled to the
icon's size with mipmaps, so a picture is drawn at its own size where one fits. A palette changes
nothing in one, and its silhouette is its whole size.

## Proposed work

These are proposals, in order:

1. **Animated cursors.** Frames and an interval in the manifest, and a Compositor timer that advances
   them, so that `busy` turns.
2. **Sizes and themes.** Optional hand-tuned variants for small pixel sizes, selected by the size
   drawn. A theme could supply a set of the same name that replaces the system's.

The Compositor draws the pointer's paths and its shadow on every composite that includes it and
keeps no raster of it; nothing yet shows that one is needed
([cursors](../services/windows.md#cursors)).
