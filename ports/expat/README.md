# Expat

DesktopOS builds the unmodified [Expat source](../../external/expat), pinned to release 2.10.0
(`a70841d9ffa64ddde29ab824ed6305035ebe4c47`), into `/Desktop/Libraries/libexpat.so` in test and
production system images. [Skia](../skia/README.md#svg) reads SVG documents with it, and
[Previewer](../../library/ui/files.md#documents-that-carry-a-picture) the package files of
documents kept as Zip archives. It uses mlibc
in `libbase.so` and loads from the system volume.

[The port build](meson.build) compiles the sources upstream's CMake build names for a system with
`getentropy`, which salts its hash tables from the kernel's random generator through mlibc. The
configuration upstream's build would generate is written down in
[expat_config.h](expat_config.h), with upstream's defaults: general and parameter entities,
namespaces, and 1,024 bytes of context. With `XML_ENABLE_VISIBILITY`, as upstream's build sets it,
the library exports its API and hides the rest. It is not in [the SDK](../../library/sdk.md).

Upstream's [license](../../external/expat/expat/COPYING) is installed as
`/Desktop/Licenses/expat`.
