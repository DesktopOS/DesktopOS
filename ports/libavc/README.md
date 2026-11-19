# libavc

DesktopOS builds the decoder of the unmodified [libavc source](../../external/libavc), Android's
H.264 decoder, pinned to release 1.9.0 (`40a5577c961b687aba7a6201728827500503cab4`), into
`/Desktop/Libraries/libavcdec.so` in test and production system images. The
[media engine](../../library/media/README.md) decodes H.264 with it, on the processor.

[The port build](meson.build) compiles the sources upstream's builds name for the decoder, with
the assembly for the architecture chosen at build time rather than detected at run time: on
aarch64 the NEON code Android's build names (upstream's CMake build adds the 32-bit ARM function
selector, which a shared library would have to link), and on x86-64, whose baseline here is
x86-64-v3, the SSSE3, SSE4.2 and AVX2 code, with AVX2 as the default architecture. The encoder,
the scalable (SVC) and multiview (MVC) decoders and the test programs are not built. Upstream marks
nothing for export, and the library exports every external name, as upstream's builds do.

The SDK does not export it.

Upstream's [license](../../external/libavc/LICENSE), the Apache License 2.0, and its
[notice](../../external/libavc/NOTICE) are installed as `/Desktop/Licenses/libavc/LICENSE` and
`/Desktop/Licenses/libavc/NOTICE`.
