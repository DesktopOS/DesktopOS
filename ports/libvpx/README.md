# libvpx

DesktopOS builds the unmodified [libvpx source](../../external/libvpx), the WebM project's VP8 and
VP9 codecs, at the revision Chromium 156's `DEPS` pins (`v1.17.0-66-g2eb729d98`), into
`/Desktop/Libraries/libvpx.so` in test and production system images. The
[media engine](../../library/media/README.md) decodes VP8 and VP9 with it, on the processor,
VP9's profiles 0 to 3 in 8, 10 and 12 bits.

[The port build](meson.build) builds it as Chromium builds it, from what Chromium keeps of libvpx's
own configure script's output, copied into
[external/chromium/third_party/libvpx](../../external/chromium/README.md): the sources each
configuration builds (`libvpx_srcs.gni`, which [tools/libvpx-sources.py](../../tools/libvpx-sources.py)
reads), and the configuration and function tables (`vpx_config.h`, `*_rtcd.h`) for Linux on 64-bit
ARM with VP9's high bit depths and on x86-64. So the encoders are built with the decoders, since
the function tables name both, and the SIMD code is chosen at run time: NEON, and the dot product,
matrix multiplication and SVE code where the processor has them, on aarch64, and SSE2 through AVX2,
with NASM assembling the assembly, on x86-64. Each group of SIMD code is compiled for its extension,
as Chromium's build compiles it.

libvpx detects an ARM processor's extensions only as Linux reports them, through `getauxval`'s
`AT_HWCAP` and `AT_HWCAP2`, which this kernel reports in the same encoding, so
`vpx_ports/aarch64_cpudetect.c` is compiled as for Linux (`-D__linux__`). The kernel reports the
dot product extension but neither SVE nor the matrix multiplication extension, so that code stays
unused.

The library exports libvpx's API, the `vpx_codec_*` and `vpx_img_*` names libvpx's own exports
lists give ([libvpx.map](libvpx.map)); its codecs' functions, many named `vpx_` too, stay inside it.

The SDK does not export it.

Upstream's [license](../../external/libvpx/LICENSE), the three-clause BSD license, and its
[patent grant](../../external/libvpx/PATENTS) are installed as `/Desktop/Licenses/libvpx/LICENSE`
and `/Desktop/Licenses/libvpx/PATENTS`.
