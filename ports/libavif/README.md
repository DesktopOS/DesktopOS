# libavif

DesktopOS builds the unmodified [libavif source](../../external/libavif), pinned to release 1.4.2
(`c5240fc79fe5c2407e10afd35f5505ef6333ea49`), into `/Desktop/Libraries/libavif.so` in test and
production system images. It reads AVIF images, still and animated, decoding their AV1 with
[dav1d](../dav1d/README.md), which `libavif.so` links. It uses mlibc in `libbase.so` and loads from
the system volume.

[The port build](meson.build) compiles the sources upstream's CMake build names, with dav1d as its
one codec: there is no AV1 encoder in the system, so libavif writes no AVIF images. Without a
system libyuv, it compiles the part of libyuv upstream carries for scaling and planar copies, as
upstream's build does, and converts between YUV and RGB with its own code. The library exports
only what upstream marks `AVIF_API`. The command-line tools are not built.

[The SDK](../../library/sdk.md) exports `avif/avif.h` and the `libavif` pkg-config package with
the upstream version, whose flags define `AVIF_DLL`, as upstream's package does.
[Skia](../skia/README.md) decodes AVIF images with it.

[The SDK fixture](../../apps/testsuite/sdk/image.cpp), which `useBundles` runs, checks that libavif
decodes with dav1d and encodes nothing, and decodes two of upstream's
[test images](../../external/libavif/tests/data/README.md), a white pixel and five animated frames,
with libavif and with Skia, on both headless architecture suites.

Upstream's [license](../../external/libavif/LICENSE), which covers the libyuv code it carries, is
installed as `/Desktop/Licenses/libavif`.
