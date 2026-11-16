# libvorbis

DesktopOS builds the unmodified [libvorbis source](../../external/libvorbis), pinned to release
1.3.7 (`0657aee69dec8508a0011f47f3b69d7538e9d262`), into the three libraries upstream's build
makes, in `/Desktop/Libraries` in test and production system images: `libvorbis.so`, the codec,
`libvorbisfile.so`, which reads Vorbis from Ogg files, and `libvorbisenc.so`, the encoder's
modes, each linking what it uses over [libogg](../libogg/README.md). They use mlibc in `libbase.so`
and load from the system volume.

[The port build](meson.build) compiles the sources upstream's CMake build names for each. Upstream
marks nothing for export, and its own builds export every external name, as these do. They are
not in [the SDK](../../library/sdk.md).

[Previewer](../../library/ui/files.md#recordings) plays Ogg Vorbis with `libvorbisfile.so`, and
the suite's `usePreviews` encodes the recording it plays with `libvorbisenc.so`.

Upstream's [license](../../external/libvorbis/COPYING) is installed as
`/Desktop/Licenses/libvorbis`.
