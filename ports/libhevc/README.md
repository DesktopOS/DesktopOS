# libhevc

DesktopOS builds the decoder of the unmodified [libhevc source](../../external/libhevc), Android's
HEVC decoder, pinned to release 1.8.7 (`1a27996586d45083e5cd6712f83cdf17d78831c8`), into
`/Desktop/Libraries/libhevcdec.so` in test and production system images. The
[media engine](../../library/media/README.md) decodes HEVC with it, on the processor: Main and
Main 10, and the range extensions profile the library decodes, in 4:2:0.

[The port build](meson.build) compiles the sources Android's build names for the decoder, with its
flags: the range extensions profile, and the assembly or intrinsics for the architecture chosen at
build time, NEON on aarch64 and SSSE3 and SSE4.2 on x86-64 (the decoder has no AVX2 code). The
encoder and the test programs are not built.

The library exports only the decoder's entry point, `ihevcd_cxa_api_function`
([libhevcdec.map](libhevcdec.map)): its thread functions have the same names as libavc's, which
would otherwise answer each other's calls. On aarch64, `ihevcd_fmt_conv_420sp_to_420sp.s` names
the 32-bit ARM routine's symbol in a `.type` directive meant for its own, which leaves the symbol
undefined though nothing calls it; the link defines it as the routine the file has.

The SDK does not export it.

Upstream's [license](../../external/libhevc/LICENSE), the Apache License 2.0, and its
[notice](../../external/libhevc/NOTICE) are installed as `/Desktop/Licenses/libhevc/LICENSE` and
`/Desktop/Licenses/libhevc/NOTICE`.
