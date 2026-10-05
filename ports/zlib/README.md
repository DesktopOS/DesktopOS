# zlib

DesktopOS builds the pinned, unmodified [zlib source](../../external/zlib) into
`/Desktop/Libraries/libz.so` in test and production system images. It depends on
mlibc in `libbase.so` and is loaded from the system volume. The public API includes
DEFLATE/inflate, checksums, memory compression and POSIX `gz*` file I/O.

[meson.build](meson.build) configures upstream `zconf.h.in` to use `unistd.h` and
`stdarg.h`, selects that generated header through upstream's `ZLIB_BUILD` hook,
and enables the internal hidden-visibility and `vsnprintf` paths. File offsets
are mlibc's native 64-bit `off_t` on both supported architectures. The build uses
upstream's C sources without additional architecture assembly or source patches.

The [SDK](../../library/sdk.md) exports `zlib.h`, the configured `zconf.h` and the
`zlib` pkg-config package with its upstream version. Consumers use
`dependency('zlib')` in Meson. [libpng](../libpng/README.md) links this system
library. Python's zlib extension remains disabled; see its
[configuration](../python/README.md#configuration-and-standard-library).

[The SDK fixture](../../apps/testsuite/sdk/png.c) checks memory compression and
corrupt-stream rejection, plus gzip writing and reading through `gzdopen`, against
the installed library on both headless architecture suites.

Upstream's [license](../../external/zlib/LICENSE) remains with the source.
