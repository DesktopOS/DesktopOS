# brotli

DesktopOS builds the unmodified [brotli source](../../external/brotli), pinned to release 1.2.1
(`db24a98aed38a16de78cc05ca15cdd8dc2a0d92d`), into the three libraries upstream's CMake build
makes, in `/Desktop/Libraries` in test and production system images: `libbrotlicommon.so`, with
the static dictionary and transforms both sides share, `libbrotlidec.so`, the decoder, and
`libbrotlienc.so`, the encoder, each linking the common one. They use mlibc in `libbase.so` and
load from the system volume.

[The port build](meson.build) compiles each library from its own source directory, as upstream's
CMake build does, with `BROTLI_SHARED_COMPILATION`, so each exports only what upstream marks as its
API. The command-line tool and the language bindings are not built.

[The SDK](../../library/sdk.md) exports the `brotli/` headers and the `libbrotlicommon`,
`libbrotlidec` and `libbrotlienc` pkg-config packages with the upstream version.
[curl](../curl/README.md) decodes `br` content with the decoder. The system's FreeType does not use
it: FreeType is built without compressed fonts, WOFF2 among them (see its
[configuration](../freetype/ftoption.h)).

[The SDK fixture](../../apps/testsuite/sdk/compression.c), which `useBundles` runs, checks a round
trip at the best quality and a corrupt stream, on both headless architecture suites.

Upstream's [license](../../external/brotli/LICENSE) is installed as `/Desktop/Licenses/brotli`.
