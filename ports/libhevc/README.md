# libhevc

DesktopOS builds the decoder of [libhevc](../../external/libhevc), Android's HEVC decoder, pinned to
release 1.8.7 (`1a27996586d45083e5cd6712f83cdf17d78831c8`) with [one patch](#the-patch), into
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

## The patch

[qp-delta-range.patch](patches/qp-delta-range.patch), applied in the build directory rather than in
the submodule, corrects the least step a block may take from the quantizer predicted for it
(`cu_qp_delta_abs` with its sign). HEVC allows -(26 + QpBdOffset / 2), -32 at ten bits a sample, and
upstream takes anything below -20 there as an error, in 1.8.8 and on its main branch too. It then
leaves the rest of the slice undecoded, with no error reported: each block is copied from an earlier
picture, or gray where there is none. At eight bits the limit is right.

Apple's encoder takes such steps where a smooth block follows a busy one, often in the last row of
blocks, part of which is beyond the bottom of a picture whose height is not a multiple of the block's,
as 1080 is not. On 2026-12-16, 8 of its 10-bit films of moving textures, of 300 to 600 pictures at
1280x720, 400 at 1920x1080 and 200 at 3840x2160, were decoded on a Mac by this decoder, with its
x86-64 routines translated to portable C by SIMDe, and by Apple's. Without the patch 5 of them
differed, in 1 to 364 pictures. With it every sample of all 8 was the same.

The suite's `usePreviews` draws [a clip with such a step](../../apps/testsuite/README.md#the-fine-blocks-clip).

Upstream's [license](../../external/libhevc/LICENSE), the Apache License 2.0, and its
[notice](../../external/libhevc/NOTICE) are installed as `/Desktop/Licenses/libhevc/LICENSE` and
`/Desktop/Licenses/libhevc/NOTICE`.
