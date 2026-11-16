# opusfile

DesktopOS builds the unmodified [opusfile source](../../external/opusfile), pinned to release 0.12
(`a55c164e9891a9326188b7d4d216ec9a88373739`), into `/Desktop/Libraries/libopusfile.so` in test and
production system images: Opus read from Ogg files, decoded by [opus](../opus/README.md) over
[libogg](../libogg/README.md), which it links. It uses mlibc in `libbase.so` and loads from the
system volume.

[The port build](meson.build) compiles the sources upstream's build names for `libopusfile`, with
its floating-point API and mlibc's `lrintf`. `libopusurl`, which streams Opus over HTTP with
OpenSSL, is not built. Upstream's header gives its API default visibility, and the rest is hidden.
It is not in [the SDK](../../library/sdk.md).

[Previewer](../../library/ui/files.md#recordings) plays Ogg Opus with it.

Upstream's [license](../../external/opusfile/COPYING) is installed as
`/Desktop/Licenses/opusfile`.
