# dav1d

DesktopOS builds the unmodified [dav1d source](../../external/dav1d), pinned to release 1.5.4
(`54706fc6bc0cdecab7e9593974a4039cc038fca7`), into `/Desktop/Libraries/libdav1d.so` in test and
production system images. It is an AV1 decoder; [libavif](../libavif/README.md) decodes AVIF
images with it. It uses mlibc in `libbase.so` and loads from the system volume.

[The port build](meson.build) compiles the sources upstream's Meson build names for a release
build, writing down the answers to the questions upstream's build asks of the compiler and the C
library rather than asking them: both bit depths, threads, logging, and the assembly, which
chooses what the processor has at run time. On aarch64 that is the NEON code, and the dot product
code where `AT_HWCAP` reports the extension, which the kernel gives in Linux's encoding; the kernel
reports neither SVE nor the matrix multiplication extension, so that code stays unused. On x86-64
it is the SSE, AVX2 and AVX-512 code, which NASM assembles, encoded with VEX since x86-64-v3 code
uses AVX. The C versions of what the assembly always replaces are left out
(`TRIM_DSP_FUNCTIONS`), as upstream's release builds leave them. The library exports only what
upstream marks `DAV1D_API`. The command-line tool is not built.

[The SDK](../../library/sdk.md) exports the `dav1d/` headers and the `dav1d` pkg-config package
with the upstream version.

[The SDK fixture](../../apps/testsuite/sdk/image.cpp), which `useBundles` runs, decodes upstream
libavif's AVIF test images through libavif, which decodes with dav1d, on both headless
architecture suites.

Upstream's [license](../../external/dav1d/COPYING) is installed as `/Desktop/Licenses/dav1d`.
