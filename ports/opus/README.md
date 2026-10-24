# opus

DesktopOS builds the unmodified [opus source](../../external/opus), pinned to release 1.6.1
(`22244de5a79bd1d6d623c32e72bf1954b56235be`), into `/Desktop/Libraries/libopus.so` in test and
production system images. It uses mlibc in `libbase.so` and loads from the system volume.

[The port build](meson.build) compiles the floating-point build upstream's Meson build makes by
default, with its run-time hardening (`ENABLE_HARDENING`), writing down the answers to the
questions upstream's build asks of the compiler rather than asking them. The SIMD code is what the
target has, without run-time detection: NEON on aarch64, and SSE through AVX2 on x86-64, whose
baseline is x86-64-v3. The neural network extensions, deep packet loss concealment, DRED and
OSCE, are left off, as upstream leaves them; they need model data upstream does not keep in its
repository. Custom modes are off. The library exports only what upstream marks `OPUS_EXPORT`.

[The SDK](../../library/sdk.md) exports the headers in `opus/` and the `opus` pkg-config package
with the upstream version, whose flags add that directory, as upstream's package does, so programs
include `<opus.h>`.

[The SDK fixture](../../apps/testsuite/sdk/opus.c), which `useBundles` runs, encodes a second of
a stereo tone at 64 kbit/s, decodes it, compares it with the original after the encoder's delay,
and conceals a lost packet, on both headless architecture suites.

Upstream's [license](../../external/opus/COPYING), which carries its patent notes, is installed as
`/Desktop/Licenses/opus`.
