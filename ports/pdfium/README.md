# PDFium

DesktopOS builds the unmodified [PDFium source](../../external/pdfium), pinned to the head of its
`chromium/8154` release branch (`0e1e2a6f7b72d979f6771d922c61c3c52323632a`), into
`/Desktop/Libraries/libpdfium.so` in test and production system images. That is the branch of the
Chromium milestone the pinned [Skia](../skia/README.md) comes from, Chromium 159.
[Previewer](../../library/ui/files.md#documents) draws PDF pages with it. It uses mlibc in
`libbase.so` and loads from the system volume.

## What is built

[meson.build](meson.build) compiles the targets upstream's `pdfium` library is made of, reading
their source lists from the pinned checkout's `BUILD.gn` files with
[pdfium-sources.py](../../tools/pdfium-sources.py). That script reads only as much GN as PDFium's
build files use: targets, `sources` set, added to and taken from, and `if` blocks over the build
options it names. A condition naming an option it does not know stops the build, so an option
upstream adds is decided here rather than guessed. The options are:

- **Drawing with AGG**, PDFium's bundled copy of Anti-Grain Geometry, not Skia. PDFium's Skia
  renderer follows Skia's head, and the system's Skia is pinned to a Chromium release, so the two
  would have to move together.
- **No JavaScript and no XFA forms.** Without V8, PDFium's JavaScript runtime is its stub: a form's
  scripts do not run, and its fields show the appearance the document stores. XFA forms need V8.
- **No PartitionAlloc and no libyuv**: plain `malloc`, and PDFium's own C++ pixel conversions.
- **The system's FreeType, libjpeg-turbo, libpng, zlib and ICU** (`libicuuc.so`, for bidirectional
  text), and HarfBuzz's subsetter, `libharfbuzz-subset.so`, which PDFium uses to cut a font it
  embeds in a document it writes down to the glyphs used. FreeType is linked in rather than
  shared, since libskia.so links its own; `--exclude-libs` keeps either library from answering the
  other's calls. The system's FreeType has the Type 1 and CID drivers PDF documents need (see
  [modules.cfg](../freetype/modules.cfg)).
- **PDFium's own lcms2 and OpenJPEG**, which carry patches upstream keeps for it, for ICC color and
  JPEG 2000 images.

PDFium includes its other dependencies by where a Chromium checkout keeps them, which `include/`
answers: `build/build_config.h` and `build/buildflag.h` stand in for Chromium's, taking this system
as Linux, so the Linux platform layer is the one built, which finds a document's fonts in the
folders `FPDF_InitLibraryWithConfig` names. `third_party/` holds links to the submodules:

| Dependency | Pinned at | Built |
|---|---|---|
| [Abseil](../../external/abseil-cpp) | LTS `20260817.0` | The hash table and hash function behind `absl::flat_hash_set`, and what they log and check with. [abseil.cc](abseil.cc) defines the one function of the table sampler they call as upstream does when sampling is compiled out, which it always is outside Google, rather than build the sampler and the mutex, clock and stack traces it needs. |
| [Highway](../../external/highway) | `2607d3b5b0113992fe84d3848859eae13b3b52c1`, as PDFium's `DEPS` names | The library `hwy.gni` lists, for PDFium's pixel compositing and stretching, which picks the processor's widest instructions at run time. |
| [fast_float](../../external/fast_float) | `42f254836ee416ffcf2f4e6576260003ac33d48c`, as `DEPS` names | Headers only. |
| [dragonbox](../../external/dragonbox) | `beeeef91cf6fef89a4d4ba5e95d47ca64ccb3a44`, as `DEPS` names | Headers only. |

Each is compiled into `libpdfium.so` alone. The library exports what upstream marks `FPDF_EXPORT`,
which a `COMPONENT_BUILD` keeps visible: the `FPDF_`, `FORM_` and `FSDK_` API of `public/`. It is
not in [the SDK](../../library/sdk.md) yet.

## Licenses

PDFium's [license](../../external/pdfium/LICENSE), and those of AGG, lcms2 and OpenJPEG from its
`third_party/`, Abseil's, Highway's, fast_float's (MIT, of its three) and dragonbox's (Boost, of
its two) are installed under `/Desktop/Licenses/pdfium`.

## Tests

The suite's `usePreviews` draws generated documents through Previewer: two pages of filled shapes
with a title, a page of Helvetica the document names without embedding, and an encrypted document
no empty password opens. See [library/ui/files.md](../../library/ui/files.md#documents).
