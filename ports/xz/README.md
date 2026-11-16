# xz (liblzma)

DesktopOS builds liblzma from the unmodified [XZ Utils source](../../external/xz), pinned to release
5.8.4 (`d3e650e63c110e830fd5391e7f8b45df0b91d3da`), into `/Desktop/Libraries/liblzma.so` in test and
production system images: the LZMA and LZMA2 compressors and the `.xz`, `.lzma` and `.lz` formats.
[libarchive](../libarchive/README.md) reads `.tar.xz` and 7-Zip's LZMA with it. It uses mlibc in
`libbase.so` and loads from the system volume. The `xz` command and the other tools are not built.

[The port build](meson.build) compiles the sources upstream's CMake build names for liblzma, with
every filter, check and match finder it builds by default, passing the definitions upstream's build
would. Its CRCs are the table-driven ones, without the processor's CRC or carry-less multiply
instructions, which upstream's build picks by probing. Threads are POSIX threads, and the number of
processors and the memory size come from `sysconf`. With `HAVE_VISIBILITY` the library exports its
API and hides the rest. It is not in [the SDK](../../library/sdk.md).

liblzma is under the BSD Zero Clause License, which asks nothing of a binary copy; its
[text](../../external/xz/COPYING.0BSD) is installed as `/Desktop/Licenses/xz` all the same. The
GPL and LGPL texts in the repository cover tools and scripts that are not built.
