# libavc

DesktopOS builds the decoder of the unmodified [libavc source](../../external/libavc), Android's
H.264 decoder, pinned to release 1.10.0 (`ddc061bd80b60667248ff185b8d31bf6edd115de`), into
`/Desktop/Libraries/libavcdec.so` in test and production system images. The
[media engine](../../library/media/README.md) decodes H.264 with it, on the processor.

[The port build](meson.build) compiles the sources upstream's builds name for the decoder, with
the assembly for the architecture chosen at build time rather than detected at run time: on
aarch64 the NEON code Android's build names (upstream's CMake build adds the 32-bit ARM function
selector, which a shared library would have to link), and on x86-64, whose baseline here is
x86-64-v3, the SSSE3, SSE4.2 and AVX2 code, with AVX2 as the default architecture. The encoder,
the scalable (SVC) and multiview (MVC) decoders and the test programs are not built. The library
exports only the decoder's entry point, `ih264d_api_function` ([libavcdec.map](libavcdec.map)): its
thread functions have the same names as libhevc's, which would otherwise answer each other's calls.

The SDK does not export it.

Upstream's [license](../../external/libavc/LICENSE), the Apache License 2.0, and its
[notice](../../external/libavc/NOTICE) are installed as `/Desktop/Licenses/libavc/LICENSE` and
`/Desktop/Licenses/libavc/NOTICE`.
