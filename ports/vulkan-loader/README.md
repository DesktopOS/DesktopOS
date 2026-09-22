# Vulkan loader port

The Khronos Vulkan loader is pinned to `92f42301839b406b7d47d92b279db8f8744d8dcf`
(upstream `v1.4.354`). Its Apache 2.0 license is in
[external/vulkan-loader/LICENSE.txt](../../external/vulkan-loader/LICENSE.txt).

DesktopOS builds the loader's common Unix implementation against its pthread,
filesystem and dynamic loading APIs. Linux device ordering and unknown extension
assembly trampolines are omitted. Core Vulkan entry points and the generated
extension entry points remain available. Driver manifests are discovered under
`/Desktop/Libraries/vulkan/icd.d`; an application can also set
`VK_DRIVER_FILES` to an explicit manifest.

The loader is installed as `libvulkan.so.1`. Drawing code opens it dynamically,
so its absence cannot prevent raster applications or the compositor from starting.
