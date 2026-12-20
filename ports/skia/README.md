# Skia port

The source submodule is pinned to `8dd5129a33854d117f550aa9e2fb495a6d4b209c`
(upstream `chrome/m159`). Its BSD license is in
[external/skia/LICENSE](../../external/skia/LICENSE). A few upstream files are built from patched
copies, which leaves the submodule as upstream has it ([Patches](#patches)).
Initialize it with `git submodule update --init --depth 1 external/skia`.

[meson.build](meson.build) reads the pinned checkout's exported GN source lists
through [skia-sources.py](../../tools/skia-sources.py). The parser accepts literal
lists and verifies their files; this is an explicit Meson port, not a general GN
interpreter. Review the selections against upstream `BUILD.gn` when updating the
submodule. SkSL's checked-in generated module data is used without regeneration.

The build includes CPU raster surfaces, Graphite's Vulkan backend, SPIR-V generation,
paths, image filters, gradients, SkSL runtime effects, path operations, BMP/WBMP
decoding, the bundled skcms color management implementation, whose API libskia.so exports
(`SKCMS_DLL`) for the compositor's display profiles, and the text stack described below.
Ganesh, the PDF and SVG writers, the JPEG and WebP encoders, other codecs and Perfetto are not
enabled.

`libskia.so` also decodes PNG and ICO through [libpng](../libpng/README.md), JPEG through
[libjpeg-turbo](../libjpeg-turbo/README.md), without JPEG gain maps, WebP, still and animated,
through [libwebp](../libwebp/README.md), AVIF through [libavif](../libavif/README.md), and GIF
through [Wuffs](../../external/wuffs): upstream's `png_decode_libpng`, `jpeg_decode`, `webp_decode`,
`crabbyavif` and `wuffs` targets, whose files [meson.build](meson.build) names, since `BUILD.gn` lists them
inline rather than in a `.gni`. Wuffs is the release mirror's single C file at the revision Skia's
`DEPS` names (`e3f919ccfe3ef542cfc983a82146070258fb57f8`, Wuffs 0.3), compiled with only its GIF and
LZW modules into `libskia.so`; its Apache-2.0 license is installed as `/Desktop/Licenses/wuffs`. They
are compiled only into the target library, so `SkCodec::MakeFromData` finds them there, and the
host build used by tests decodes BMP alone. The [wallpaper](../../services/windows.md#the-desktop)
is their first user. The target library also encodes PNG through libpng, with the files of upstream's
`png_encode_common` and `png_encode_libpng`, in place of the stub the host build keeps;
[screenshots](../../apps/shell/README.md#screenshots) are its first user. The suite's `useWallpaper` checks the PNG and JPEG decoders, its
`ImageFixture` the WebP and AVIF ones, through the SDK, and `usePreviews` the GIF one, animated. The one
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

## Patches

[patched](patched) mirrors the source tree: each `<file>.patch` there changes the upstream `<file>`
at the same path, beginning with what it changes and why, and the `meson.build` beside it lists the
files of its directory that are patched. The build makes a patched copy with the build machine's
`patch` and builds it in place of the original, and its copies of the tree are searched for
headers before `external/skia`, so a patched header replaces upstream's everywhere. A patch that
no longer applies to an updated submodule fails the build.

Graphite's Vulkan render passes ([VulkanRenderPass.cpp.patch](patched/src/gpu/graphite/vk/VulkanRenderPass.cpp.patch)
and the two `VulkanFramebuffer` patches beside it): upstream gives every render pass's color
attachment as an input attachment too, in the general layout, so that pipelines that read the
destination share render passes with those that do not. Mesa's render pass code makes such an
attachment a feedback loop, which RADV never keeps compressed, so Graphite drew nothing with DCC on
the AMD GPU, and each render pass began by decompressing its target. With the patches only a
render pass that reads its destination has the input attachment, and its key says so, so a
pipeline used in both kinds of render pass is made twice, and a texture's cached framebuffer serves
only the kind it was made for. The AMD display scans compressed targets out as they are
([Compressed surfaces](../../drivers/amdgpu/README.md#compressed-surfaces)).

The AVIF decoder ([SkCrabbyAvifCodec.cpp.patch](patched/src/codec/SkCrabbyAvifCodec.cpp.patch)):
upstream's only AVIF decoder is written for CrabbyAvif, a Rust library with a libavif-compatible C
API in a `crabbyavif` namespace. [libavif_compat.h](crabbyavif/avif/libavif_compat.h) gives those
names over libavif instead, so `libskia.so` has no Rust in it. Like CrabbyAvif's, its check of
whether a file is AVIF reads the brands in the 32 bytes Skia sniffs, which libavif's refuses when
the file type box runs past them. Upstream's decoder takes the file's ICC profile, or else only
the PQ and HLG transfers, and decodes 8 bits a channel, as Android's hardware decoder gives it. The patch also takes the CICP primaries and an SDR transfer function
Skia can describe exactly, so a phone's Display P3 photograph keeps its colors
([color management](../../services/color-proposal.md#images)), and decodes a picture of more than
8 bits at 16. libavif has no packed 10-bit format, so a decode to `kRGBA_1010102` fails.

## SVG

`libskia.so` holds Skia's SVG renderer, `SkSVGDOM`: the SVG module, the XML parser it reads
documents with, over [Expat](../expat/README.md), which `libskia.so` links, and the resources module
it asks for images and fonts through. `skia-sources.py --svg` reads their source lists from
`gn/xml.gni` and the modules' `.gni` files. Like the decoders, they are compiled into the target
library only. Text in an SVG is shaped by the shaper the document is given, Skia's primitive one by
default, in the fonts of the font manager it is given. [Previewer](../../library/ui/files.md#svg)
draws SVG files with it.

## Text

`libskia.so` holds Skia's text stack: its FreeType typeface over the
FreeType port ([modules.cfg](../freetype/modules.cfg)), `SkShaper` over [HarfBuzz](../harfbuzz/README.md),
`SkUnicode` over [ICU](../icu/README.md) and `SkParagraph`. `skia-sources.py --text` reads their
source lists from `gn/ports.gni` and the modules' `.gni` files. `SKSHAPER_DLL` and `SKUNICODE_DLL`
export those modules' APIs; SkParagraph's classes have no export annotation, so its sources are
compiled with default visibility. ICU's symbol renaming stays on, unlike Skia's bundled build.

[fonts.cpp](fonts.cpp) exports `desktop::skia::makeFontManager`
([skia/fonts.h](../../user-include/skia/fonts.h)), a font manager over directories of font files
on Skia's custom font manager:

- **Families and styles** are read from the fonts, a directory's files in name order. A family can
  be asked for by any family name its fonts carry (name IDs 1, 16 and 21), in any ASCII case. A
  variable font's styles are its named instances. An earlier directory's family and style hide a
  later one's.
- **An index**, `Index.txt` in a directory, holds what its fonts say about themselves: each style's
  file, face, weight, width, slant and pitch, and the names its family goes by. The manager reads
  it in place of opening the fonts, so a font is first opened when it is drawn. The build writes
  `/Desktop/Fonts`'s with [font_index.cpp](font_index.cpp), through the same FreeType scanner, over
  exactly the fonts the image installs. A directory without one, such as `/User/Fonts`, is scanned
  by every process that makes a manager. An index is trusted, which suits the sealed system volume
  it is built for and no directory that changes; one with a header this does not know is passed
  over for the fonts beside it. Making a manager over the 54 system fonts took 0.27 ms with the
  index and 38 ms without, warm, 6.5 ms and 103 ms on the first pass (timed around
  `makeFontManager` in `useUserFonts`, `tools/run.py test aarch64 --headless` under HVF, 2026-11-08).
- **`Families.txt`** in a directory adds what fonts do not say about themselves; the system's,
  [fonts/Families.txt](../../fonts/Families.txt), describes its lines. An alias gives a name, such
  as Arial or `serif`, the first of its families that is installed, unless a family is installed
  under that name. `fallback` lines order fallback, and `language` lines give the languages a
  family's glyphs are drawn for. A directory read earlier decides an alias or a family's languages
  first, and its `fallback` lines come ahead of a later one's.
- **Fallback** gives a font for a character the requested one lacks: from the families named in
  `fallback` lines in order, then the rest in the order they were read, taking color fonts first
  when emoji presentation is asked for or is the character's default. Among the families with a
  glyph, one drawn for the caller's most significant language, then for the process's ICU default
  locale, comes first when the character is written in that language's script. That is how a Han
  character takes the forms of the region the text is in. Answers are kept, up to 4096 before they
  are dropped and found again. Skia's own custom manager offers no fallback.

The SDK exports the same source as `share/skia/fonts.cpp`, with its header, for a program that
builds its own Skia, as Chromium does, to compile against that Skia
([SDK](../../library/sdk.md)). So fonts.cpp includes only Skia headers whose paths both have, and
ICU and the C++ library besides.

[text_test.cpp](text_test.cpp) checks the stack on the build machine with the installed fonts and
ICU's data: family lookup, aliases, kerning through HarfBuzz, paragraph wrapping, hit testing,
fallback by script and language, and painting.

See the [drawing demo](../../apps/ui-demo/README.md) for tests, measurements,
and limits. The [native UI document](../../library/ui.md#rendering-and-text)
describes the GPU direction and remaining framework work.

### Coverage

Glyphs are blended on sRGB-encoded values, as everything is
([color](../../services/color-proposal.md)), which puts down too much of dark text's edges and too
little of light text's. Skia corrects for that by adjusting each glyph's coverage for the
luminance of the text's color as it rasterizes the glyph, on the CPU whether the CPU or Graphite
then draws it, and keeps one rasterization of a glyph for each of eight levels of luminance it is
drawn in. The correction looks only at the text's color and assumes a background that contrasts
with it. [meson.build](meson.build) sets it up:

- `SK_GAMMA_APPLY_TO_A8` applies it to text antialiased in gray, which Skia's FreeType typeface
  otherwise leaves uncorrected.
- `SK_GAMMA_EXPONENT` is 1.8, the gamma DirectWrite corrects for by default. Skia's own default,
  sRGB's transfer function, makes light text heavier than DirectWrite does.
- `SK_GAMMA_CONTRAST` is 1, the most Skia takes, which adds coverage back to dark text. Without it
  the correction leaves small dark text looking washed out.

Compared on the build machine on 2026-12-20, by a scratch program over the host build of Skia, with
Noto Sans at 13 pixels, as the light a line puts down or takes away relative to the same line drawn
8 times larger, black on white comes to 124% and the Ember scheme's light text on its dark window to
99%. Uncorrected they are 121% and 77%, and with DirectWrite's grayscale blend and its default
parameters, over the same glyphs, 119% and 94%.
