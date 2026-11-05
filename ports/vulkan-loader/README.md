# Vulkan loader port

The Khronos Vulkan loader is pinned to `92f42301839b406b7d47d92b279db8f8744d8dcf`
(upstream `v1.4.354`), the release of the Vulkan headers in the pinned
[Mesa](../mesa/README.md), which it is compiled against: a later loader's generated code names
types those headers do not have, so it moves when Mesa's `include/vulkan` does. Its Apache 2.0
license is in [external/vulkan-loader/LICENSE.txt](../../external/vulkan-loader/LICENSE.txt).

DesktopOS builds the loader's common Unix implementation against its pthread,
filesystem and dynamic loading APIs. Linux device ordering and unknown extension
assembly trampolines are omitted. Core Vulkan entry points and the generated
extension entry points remain available. Driver manifests are discovered under
`/Desktop/Libraries/vulkan/icd.d`; an application can also set
`VK_DRIVER_FILES` to an explicit manifest.

The loader is installed as `libvulkan.so`, without the version Linux gives its soname, like
the system's other libraries; code written for Linux that opens `libvulkan.so.1` opens this
name in its port. Drawing code opens it dynamically, so its absence cannot prevent raster
applications or the compositor from starting.

[vulkan-loader-port.py](../../tools/vulkan-loader-port.py) writes the loader's `loader.c` and
`wsi.c` into the build directory with `VK_DESKTOP_window_surface` added, DesktopOS's window
surface (see [the Mesa port](../mesa/README.md#windows)); the submodule stays unmodified. The
loader refuses instance extensions missing from a list generated from the registry, creates a
surface itself for each platform it knows, and treats any other instance-level function as one
taking a physical device, so it must know the platform. The patch adds the extension to that
list, `vkCreateWindowSurfaceDESKTOP` and its terminator, and the driver surface each driver
makes when first asked about one, looked up by name since the dispatch tables are generated.
Layers never see `vkCreateWindowSurfaceDESKTOP`: its trampoline calls the terminator directly.
