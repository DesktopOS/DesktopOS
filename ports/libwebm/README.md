# libwebm

DesktopOS builds the Matroska parser of the unmodified [libwebm source](../../external/libwebm),
the WebM project's library, pinned to release 1.0.0.32 (`f2a982d748b80586ae53b89a2e6ebbc305848b8c`),
into `/Desktop/Libraries/libwebm.so` in test and production system images. The
[media engine](../../library/media/README.md#containers) reads Matroska and WebM files with it.

[The port build](meson.build) compiles `mkvparser/mkvparser.cc` alone. The engine reads files
through a reader of its own, so `mkvreader.cc`, which reads with stdio, is not built, nor are the
muxer, the WebVTT and WebM parsers or the tools. The library exports mkvparser's classes, as
upstream's own builds do.

The SDK does not export it.

Upstream's [license](../../external/libwebm/LICENSE.TXT), the three-clause BSD license, and its
[patent grant](../../external/libwebm/PATENTS.TXT) are installed as
`/Desktop/Licenses/libwebm/LICENSE` and `/Desktop/Licenses/libwebm/PATENTS`.
