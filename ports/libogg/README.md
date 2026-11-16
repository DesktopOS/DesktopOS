# libogg

DesktopOS builds the unmodified [libogg source](../../external/libogg), pinned to release 1.3.6
(`be05b13e98b048f0b5a0f5fa8ce514d56db5f822`), into `/Desktop/Libraries/libogg.so` in test and
production system images: the Ogg container that [libvorbis](../libvorbis/README.md) and
[opusfile](../opusfile/README.md) read Vorbis and Opus from. It uses mlibc in `libbase.so` and
loads from the system volume.

[The port build](meson.build) compiles the two sources upstream's CMake build names.
`ogg/config_types.h`, which upstream's build generates from a template, is written down in
[include/ogg/config_types.h](include/ogg/config_types.h), searched before upstream's headers: the
fixed-width types from `<stdint.h>`. Upstream marks nothing for export, and its own builds export
every external name, as this one does. It is not in [the SDK](../../library/sdk.md).

[Previewer](../../library/ui/files.md#recordings) reads Ogg files with it, and the suite's
`usePreviews` writes them with it, through the system's Vorbis and Opus encoders.

Upstream's [license](../../external/libogg/COPYING) is installed as `/Desktop/Licenses/libogg`.
