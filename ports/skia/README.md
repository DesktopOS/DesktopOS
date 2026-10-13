# Skia port

The source submodule is pinned to `9bb16a741cdbcbde46a0d4caf8ac73f4d07a89e2`
(upstream `chrome/m149`). Its BSD license is in
[external/skia/LICENSE](../../external/skia/LICENSE). No upstream files are patched.
Initialize it with `git submodule update --init external/skia`.

[meson.build](meson.build) reads the pinned checkout's exported GN source lists
through [skia-sources.py](../../tools/skia-sources.py). The parser accepts literal
lists and verifies their files; this is an explicit Meson port, not a general GN
interpreter. Review the selections against upstream `BUILD.gn` when updating the
submodule. SkSL's checked-in generated module data is used without regeneration.

The build includes CPU raster surfaces, Graphite's Vulkan backend, SPIR-V generation,
paths, image filters, gradients, SkSL runtime effects, path operations, BMP/WBMP
decoding and the bundled skcms color management implementation. Ganesh, native font discovery, Skia's
FreeType adapter, shaping, PDF/SVG, encoders, other codecs and Perfetto are not enabled.

`libskia.so` also decodes PNG and ICO through [libpng](../libpng/README.md) and JPEG through
[libjpeg-turbo](../libjpeg-turbo/README.md), without JPEG gain maps: upstream's
`png_decode_libpng` and `jpeg_decode` targets, whose files [meson.build](meson.build) names,
since `BUILD.gn` lists them inline rather than in a `.gni`. They are compiled only into the
target library, so `SkCodec::MakeFromData` finds them there, and the host build used by tests
decodes BMP alone. The [wallpaper](../../services/windows.md#the-desktop) is their first user,
and the suite's `useWallpaper` checks them. The one
GPU dependency is AMD's Vulkan Memory Allocator (VMA), the allocator behind Skia's own
`VulkanMemoryAllocator`, pinned in `external/vulkanmemoryallocator` at the revision
Skia's `DEPS` names; its license is in that directory. Effect deserialization is disabled. The [drawing library](../../library/drawing/README.md) integrates existing
DesktopOS FreeType glyph coverage with Skia.

Skia is compiled with Clang at `-O3`, `SK_RELEASE`, little-endian BGRA channel
order and baseline SIMD. The x86 target also builds Skia's AVX2 dispatch object;
Skia selects it only when CPU feature detection permits it. skcms uses its
baseline implementation; its separate AVX2/AVX512 objects are disabled. These
choices are part of the measured configuration, not a claim of optimal tuning.
`SK_GRAPHITE` and `SK_VULKAN` are compiled into the same library as raster. Vulkan
entry points are supplied through `VulkanBackendContext`; the library does not require
a Vulkan loader merely to load or create a raster surface.

[vulkan.cpp](vulkan.cpp), compiled into `libskia.so`, exports the functions declared in
[skia/vulkan.h](../../user-include/skia/vulkan.h). Skia's VMA allocator factory is private,
and `ContextFactory::MakeVulkan` and `BackendSemaphores::MakeVulkan`, although declared
`SK_API`, are defined in files that never include those declarations, so hidden visibility
keeps them out of the export table. The
[drawing library's Vulkan context](../../library/drawing/README.md#vulkan) uses them.
Host tests use the same CPU sources, with the host allocator and C++ runtime.
On macOS only the allocator source uses the upstream macOS capacity query.

[libskia.so](../../library/skia/meson.build) links against DesktopOS libc++ and
libbase. It is installed on the system volume and is not needed in the boot
archive. It exports Skia's annotated API; service protocols carry no Skia types.
Skia is the selected general drawing dependency for the DesktopOS-owned native
UI framework. The demo, Terminal and compositor use it. Applications built in this tree
use the pinned headers and library together; the exported C++ API is not a stable
system graphics ABI or a requirement for a later Chromium port.

See the [drawing demo](../../apps/ui-demo/README.md) for tests, measurements,
and limits. The [native UI document](../../library/ui.md#rendering-and-text)
describes the GPU direction and remaining framework work.
