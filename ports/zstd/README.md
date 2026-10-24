# zstd

DesktopOS builds the unmodified [zstd source](../../external/zstd), pinned to release 1.5.7
(`f8745da6ff1ad1e7bab384bd1f9d742439278e99`), into `/Desktop/Libraries/libzstd.so` in test and
production system images. It uses mlibc in `libbase.so` and loads from the system volume.

[The port build](meson.build) compiles the sources upstream's own Meson build names: the
compressor, the decompressor and the dictionary builder (`zdict.h`). Compression can use worker
threads (`ZSTD_MULTITHREAD`, over pthreads), and frames from before 1.0 cannot be read
(`ZSTD_LEGACY_SUPPORT=0`). On x86-64 the decoder includes upstream's assembly Huffman loops,
which it uses when the processor has BMI2; aarch64 uses the C ones. The library exports only what
upstream marks `ZSTDLIB_API` and `ZDICTLIB_API`, so the experimental API behind
`ZSTD_STATIC_LINKING_ONLY` is not available to programs. The command-line tool is not built.

[The SDK](../../library/sdk.md) exports `zstd.h`, `zstd_errors.h` and `zdict.h` and the `libzstd`
pkg-config package with the upstream version. [curl](../curl/README.md) decodes `zstd`
content with it, and [Python](../python/README.md)'s `_zstd` module, behind
`compression.zstd`, links it.

[The SDK fixture](../../apps/testsuite/sdk/compression.c), which `useBundles` runs, checks
one-shot and streaming round trips, compression with two workers, a trained dictionary and a
corrupt frame, and `usePython` checks `compression.zstd`, on both headless architecture suites.

Upstream's [license](../../external/zstd/LICENSE) is installed as `/Desktop/Licenses/zstd`; zstd
is also available under the GPLv2, which this system does not take.
