# libwebp

DesktopOS builds the unmodified [libwebp source](../../external/libwebp), pinned to release 1.6.0
(`4fa21912338357f89e4fd51cf2368325b59e9bd9`), into the four libraries upstream's CMake build makes,
in `/Desktop/Libraries` in test and production system images: `libwebp.so`, the decoder and
encoder, `libsharpyuv.so`, the RGB to YUV conversion the encoder uses, and `libwebpdemux.so` and
`libwebpmux.so`, which read and write the container, animations among it. They use mlibc in
`libbase.so` and load from the system volume.

[The port build](meson.build) compiles each library from upstream's source directories without a
configuration header, so `src/dsp/cpu.h` chooses the SIMD code from what the compiler targets:
NEON on aarch64, and SSE2, SSE4.1 and AVX2 on x86-64, whose baseline is x86-64-v3; the files for
other processors compile to nothing. Decoding can use worker threads (`WEBP_USE_THREAD`), and the
encoder has its near-lossless mode, as upstream's CMake build has them by default. The libraries
export only what upstream marks `WEBP_EXTERN`. The command-line tools and `libwebpdecoder`, the
decoder-only library, are not built.

[The SDK](../../library/sdk.md) exports the headers where upstream installs them, `webp/` and
`webp/sharpyuv/`, and the `libwebp`, `libsharpyuv`, `libwebpdemux` and `libwebpmux` pkg-config
packages with the upstream version. As upstream's does, `libsharpyuv`'s adds `webp/` to the include
path, so its headers are `<sharpyuv/sharpyuv.h>`. [Skia](../skia/README.md) decodes WebP images, still and
animated, with it.

[The SDK fixture](../../apps/testsuite/sdk/image.cpp), which `useBundles` runs, checks lossless and
lossy round trips, a three-frame animation written with `libwebpmux` and read with
`libwebpdemux`, and Skia's decoding of both, on both headless architecture suites.

Upstream's [license](../../external/libwebp/COPYING) is installed as `/Desktop/Licenses/libwebp`. Its
[patent grant](../../external/libwebp/PATENTS) stays with the source.
