# libjpeg-turbo

DesktopOS builds the unmodified [libjpeg-turbo source](../../external/libjpeg-turbo),
pinned to release 3.2.0 (`c85e6b905bf237038faa936dab160ebfc5da0344`), into
`/Desktop/Libraries/libjpeg.so` and `/Desktop/Libraries/libturbojpeg.so` in test
and production system images. Both use mlibc in `libbase.so` and become available
when the system volume mounts.

[The port build](meson.build) selects the codec and precision wrappers from
upstream's [CMake build](../../external/libjpeg-turbo/CMakeLists.txt). It configures
the default libjpeg v6b API/ABI (`JPEG_LIB_VERSION=62`), memory and stdio source
and destination managers, sequential and progressive Huffman coding, arithmetic
coding, 8/12-bit lossy coding, and 2–16-bit lossless coding. The memory manager is
upstream's `jmemnobs.c`: virtual arrays stay in memory, without disk backing.
AArch64 uses upstream NEON intrinsics; x86-64 requires NASM to assemble upstream's
PIC ELF routines and uses upstream CPU dispatch for SSE/SSE2 and AVX2. The
checked-in NASM configuration matches the default v6b layout. Configuration
headers are generated from upstream templates for the target; the build does
not run host capability probes or patch upstream sources.

[The shared-library links](../../library/libjpeg-turbo/meson.build) use upstream
export maps. TurboJPEG embeds its own private JPEG implementation and PNG helper,
with BMP, PNG and PPM image loading/saving enabled. The PNG helper is upstream's
bundled libspng, linked against the system [zlib](../zlib/README.md); its symbols
and TurboJPEG's JPEG implementation are private to `libturbojpeg.so`.
The port includes the legacy TurboJPEG and `tj3` APIs, coefficient transforms,
YUV operations and the higher-precision APIs. Java bindings, profiling and the
upstream command-line tools are not built. Skia's selected codecs are described
in [its port](../skia/README.md).

[The SDK](../../library/sdk.md) exports `jpeglib.h`, `jmorecfg.h`, `jerror.h`, the
generated `jconfig.h`, and `turbojpeg.h`. As upstream requires, C callers include
`stddef.h` and `stdio.h` before `jpeglib.h`. Meson consumers use
`dependency('libjpeg', version: '>=3.2')` or
`dependency('libturbojpeg', version: '>=3.2')`. Both pkg-config packages report the
pinned upstream version. The public JPEG API uses the v6b layout; the package
version identifies libjpeg-turbo, not the emulated IJG version. Programs link the
system libraries without bundling copies of them or of zlib.

[The SDK fixture](../../apps/testsuite/sdk/jpeg.c), invoked by `useBundles`, checks
the installed libraries through their exported headers and pkg-config packages:
stdio progressive RGB images, memory encoding/decoding with chroma subsampling
and arithmetic coding, 12-bit lossy and 12/16-bit lossless pixels, reversible
coefficient transforms, legacy TurboJPEG headers, malformed input and setjmp
error recovery, BMP/PNG/PPM helpers, and forced scalar decoding/encoding. Image
sizes cross vector and MCU boundaries. See [the headless test commands](../../AGENTS.md#testing).

Upstream's [licenses](../../external/libjpeg-turbo/LICENSE.md), including the
[IJG license](../../external/libjpeg-turbo/README.ijg), remain with the source.
This software is based in part on the work of the Independent JPEG Group.
