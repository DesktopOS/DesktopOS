# Skia port

The source submodule is pinned to `9bb16a741cdbcbde46a0d4caf8ac73f4d07a89e2`
(upstream `chrome/m149`). Its BSD license is in
[external/skia/LICENSE](../../external/skia/LICENSE). No upstream files are patched.
Initialize it with `git submodule update --init --depth 1 external/skia`.

[meson.build](meson.build) reads the pinned checkout's exported GN source lists
through [skia-sources.py](../../tools/skia-sources.py). The parser accepts literal
lists and verifies their files; this is an explicit Meson port, not a general GN
interpreter. Review the selections against upstream `BUILD.gn` when updating the
submodule. SkSL's checked-in generated module data is used without regeneration.

The build includes CPU raster surfaces, Graphite's Vulkan backend, SPIR-V generation,
paths, image filters, gradients, SkSL runtime effects, path operations, BMP/WBMP
decoding, the bundled skcms color management implementation and the text stack described below.
Ganesh, PDF/SVG, encoders, other codecs and Perfetto are not enabled.

`libskia.so` also decodes PNG and ICO through [libpng](../libpng/README.md), JPEG through
[libjpeg-turbo](../libjpeg-turbo/README.md), without JPEG gain maps, WebP, still and animated,
through [libwebp](../libwebp/README.md), and AVIF through [libavif](../libavif/README.md): upstream's
`png_decode_libpng`, `jpeg_decode`, `webp_decode` and `avif` targets, whose files
[meson.build](meson.build) names, since `BUILD.gn` lists them inline rather than in a `.gni`. They
are compiled only into the target library, so `SkCodec::MakeFromData` finds them there, and the
host build used by tests decodes BMP alone. The [wallpaper](../../services/windows.md#the-desktop)
is their first user. The suite's `useWallpaper` checks the PNG and JPEG decoders, and its
`ImageFixture` the WebP and AVIF ones, through the SDK. The one
GPU dependency is AMD's Vulkan Memory Allocator (VMA), the allocator behind Skia's own
`VulkanMemoryAllocator`, pinned in `external/vulkanmemoryallocator` at the revision
Skia's `DEPS` names; its license is in that directory. Effect deserialization is disabled. The [drawing library](../../library/drawing/README.md) builds
the system's text and CPU surfaces on it.

Skia is compiled with Clang at `-O3`, `SK_RELEASE`, little-endian BGRA channel
order and baseline SIMD. The x86 target also builds Skia's AVX2 dispatch object;
Skia selects it only when CPU feature detection permits it. skcms uses its
baseline implementation; its separate AVX2/AVX512 objects are disabled. These
choices are part of the measured configuration, not a claim of optimal tuning.
`SK_GRAPHITE` and `SK_VULKAN` are compiled into the same library as raster. Vulkan
entry points are supplied through `VulkanBackendContext`; the library does not require
a Vulkan loader merely to load or create a raster surface.

[vulkan.cpp](vulkan.cpp), compiled into `libskia.so`, exports the functions declared in
[skia/vulkan.h](../../user-include/skia/vulkan.h). Skia's VMA allocator factory is private,
and `ContextFactory::MakeVulkan` and `BackendSemaphores::MakeVulkan`, although declared
`SK_API`, are defined in files that never include those declarations, so hidden visibility
keeps them out of the export table. The
[drawing library's Vulkan context](../../library/drawing/README.md#vulkan) uses them.
Host tests use the same CPU sources, with the host allocator and C++ runtime.
On macOS only the allocator source uses the upstream macOS capacity query.

[libskia.so](../../library/skia/meson.build) links against DesktopOS libc++ and
libbase. It is installed on the system volume and is not needed in the boot
archive. It exports Skia's annotated API; service protocols carry no Skia types.
Skia is the selected general drawing dependency for the DesktopOS-owned native
UI framework; the framework's applications, the Terminal and the compositor draw with
it. Applications built in this tree use the pinned headers and library together; the exported C++ API is not a stable
system graphics ABI or a requirement for a later Chromium port.

## Text

`libskia.so` holds Skia's text stack: its FreeType typeface over the
FreeType port ([modules.cfg](../freetype/modules.cfg)), `SkShaper` over [HarfBuzz](../harfbuzz/README.md),
`SkUnicode` over [ICU](../icu/README.md) and `SkParagraph`. `skia-sources.py --text` reads their
source lists from `gn/ports.gni` and the modules' `.gni` files. `SKSHAPER_DLL` and `SKUNICODE_DLL`
export those modules' APIs; SkParagraph's classes have no export annotation, so its sources are
compiled with default visibility. ICU's symbol renaming stays on, unlike Skia's bundled build.

[fonts.cpp](fonts.cpp) exports `desktop::skia::makeFontManager`
([skia/fonts.h](../../user-include/skia/fonts.h)), a font manager over directories of font files
on Skia's custom font manager. Families and styles are read from the fonts, and a family can be
asked for by any family name its fonts carry (name IDs 1, 16 and 21). An earlier directory's family
and style hide a later one's. A character the requested font lacks comes from the first family, in
directory order, with a glyph for it, and from a color font first when emoji presentation is asked
for. Skia's own custom manager offers no such fallback.

[text_test.cpp](text_test.cpp) checks the stack on the build machine with the installed fonts and
ICU's data: family lookup, kerning through HarfBuzz, paragraph wrapping, hit testing, fallback and
painting.

See the [drawing demo](../../apps/ui-demo/README.md) for tests, measurements,
and limits. The [native UI document](../../library/ui.md#rendering-and-text)
describes the GPU direction and remaining framework work.
