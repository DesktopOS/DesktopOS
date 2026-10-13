# libpng

DesktopOS builds the pinned, unmodified [libpng source](../../external/libpng)
into `/Desktop/Libraries/libpng.so` in test and production system images. It
links the system [zlib](../zlib/README.md) and mlibc in `libbase.so`; it is loaded
from the system volume, so it is unavailable before that volume mounts.

[meson.build](meson.build) selects upstream's standard prebuilt `pnglibconf.h`
and compiles the read/write, progressive and simplified APIs, including stdio,
custom I/O, setjmp error recovery, transforms and ancillary chunks. AArch64 uses
upstream NEON filters and palette expansion; x86-64 uses upstream SSE filters.
The private implementation symbols have hidden visibility. There are no local
source patches, host capability probes or target configuration scripts.

The [SDK](../../library/sdk.md) exports `png.h`, `pngconf.h`, `pnglibconf.h` and a
`libpng` pkg-config package with the pinned upstream version. It requires `zlib`.
An SDK Meson consumer uses `dependency('libpng', version: '>=1.6')`; it does not
need to bundle either shared library. Public headers use the standard libpng API.
Skia's PNG decoder uses this library; see [its port](../skia/README.md). FreeType's PNG
support is not enabled.

[The SDK fixture](../../apps/testsuite/sdk/png.c) checks the installed shared
libraries: header/runtime versions, RGBA memory encoding and decoding, stdio
Adam7 palette images with transparency and compressed text, truncated input and
setjmp recovery from an invalid signature.
It also exercises the zlib dependency. Both headless architecture suites invoke
it through `useBundles`; see [the test commands](../../AGENTS.md#testing).

Upstream's [license](../../external/libpng/LICENSE) remains with the source.
