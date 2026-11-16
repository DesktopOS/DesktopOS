# bzip2

DesktopOS builds libbz2 from the unmodified [bzip2 source](../../external/bzip2), pinned to release
1.0.8 (`6a8690fc8d26c815e798c588f796eabe9d684cf0`), into `/Desktop/Libraries/libbz2.so` in test and
production system images. [libarchive](../libarchive/README.md) reads `.tar.bz2` with it. It uses
mlibc in `libbase.so` and loads from the system volume. The `bzip2` command is not built.

[The port build](meson.build) compiles the seven sources upstream's Makefile builds the library
from. Upstream marks nothing for export, and its own builds export every external name, as this one
does. It is not in [the SDK](../../library/sdk.md).

Upstream's [license](../../external/bzip2/LICENSE) is installed as `/Desktop/Licenses/bzip2`.
