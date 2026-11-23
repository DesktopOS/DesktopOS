# alac

DesktopOS builds the decoder of Apple's [ALAC](../../external/alac), the Apple Lossless Audio Codec
reference, pinned to its last revision (`c38887c5c5e64a4b31108733bd79ca9b2496d987`), into
`/Desktop/Libraries/libalac.so` in test and production system images. The media engine decodes
Apple Lossless sound in MP4, QuickTime and Matroska files with it
([library/media/README.md](../../library/media/README.md#decoders)).

[The port build](meson.build) compiles the decoder's sources alone, not the encoder or the
conversion utility. Upstream takes a target as little-endian only where it is x86 and as big-endian
otherwise, so the build defines `TARGET_RT_LITTLE_ENDIAN` for both of the system's architectures,
which are little-endian; without it, aarch64 would read every big-endian field the wrong way round.
Upstream marks nothing for export, so the library exports everything, the `ALACDecoder` class and
the bit reader it decodes from among it. The SDK exports the library as the `alac` package, without
its headers, as it does the other codec libraries only the engine uses.

The `media decoders` host test builds the encoder too, on the build machine, encodes sound with it
and checks that the decoder gives it back exactly.

Upstream's [license](../../external/alac/LICENSE), the Apache License 2.0, which every source the
build compiles carries, is installed as `/Desktop/Licenses/alac`. The `APPLE_LICENSE.txt` beside the
sources is the Apple Public Source License, which none of them names.
