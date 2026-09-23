# Skia drawing support

The demo, Console and compositor draw with the pinned [Skia port](../../ports/skia/README.md).
Scene and chrome painting use `SkCanvas` directly. The support library supplies
font integration and an explicit CPU surface adapter, not another canvas API.

[`drawing::Text`](../../user-include/drawing/skia.h) borrows one FreeType face and
owns immutable A8 Skia images copied from its glyph coverage. The face must outlive
the text object. Recreate both when the font size changes. Skia commands retain
these images independently, so a recorded picture can outlive the text object and
face. Image allocation failure makes `valid()` false. The cache grows with the
codepoints used and currently has no eviction policy.

[`drawing::Icons`](../../user-include/drawing/icons.h) reads the vector icon sets compiled from
SVG at build time; see [icons](../../icons/README.md) for the format, the SVG profile and palettes.

Text uses the existing [font metrics and codepoint layout](../font/README.md).
Drawing returns the final pen position. The caller supplies the color, canvas
transform and clip. There is no shaping, bidirectional layout or font fallback.

[`drawing::wrapRaster`](../../user-include/drawing/raster.h) wraps borrowed opaque
BGRA pixels with a byte stride. It returns an empty surface for invalid storage.
The writable allocation must outlive the surface. Raster drawing completes
synchronously; destroy the surface before committing, reusing or unmapping its
storage. The Console keeps a surface over its private image and destroys it before
resizing that image. Scrolling temporarily holds a full-image Skia snapshot so
the source stays unchanged during the overlapping draw. That adds pixel storage
beyond the private image and two presentation buffers. Window frame copies and
compositor buffer release follow the
[presentation contract](../../services/windows.md#client-frames).

The compositor wraps client images only during synchronous raster composition.
Those image views borrow the submitted mappings; the compositor retains each
buffer until its release boundary. A GPU path will need imported resources and
render/release fences rather than retaining these borrowed CPU views. See the
[UI architecture](../ui.md#rendering-and-text).

`libdrawing.so` links the font and Skia libraries and is installed on the system
volume. None is needed by the boot archive. The font library remains independent
of Skia and supplies file mapping, metrics and FreeType glyph coverage.

Host tests cover text clipping and recorded-image lifetime, chrome clipping,
scaled partial composition and padded strides at scales 120, 150, 180 and 240.
Target tests exercise Console updates during pending presentation, scrolling,
cursor restoration, resizing, demo pacing and shutdown on both architectures and
device sets. Interactive appearance and input feel remain manual checks.
