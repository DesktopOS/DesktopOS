# libva

DesktopOS builds the unmodified [libva source](../../external/libva), pinned to release 2.24.1
(`710eb465c6277ee2cac3e6948767b01eebe7e77a`), the VA-API core, into
`/Desktop/Libraries/libva.so` in test and production system images, and DesktopOS's display for it
into `/Desktop/Libraries/libva-desktop.so`. Both use mlibc in `libbase.so` and load from the system
volume. [drivers/video.md](../../drivers/video.md) is the plan they serve.

## The core

[The port build](meson.build) compiles `va.c`, `va_str.c` and `va_trace.c`, with
`<va/va_version.h>` generated from upstream's template for VA-API 1.24. It leaves out
`va_compat.c`, which gives programs linked against VA-API 0.32 their `vaCreateSurfaces` through a
versioned symbol; nothing on DesktopOS is versioned. The API keeps the default visibility, since
upstream marks only its internals, hidden.

libva looks for a driver named `<name>_drv_video.so` in `/Desktop/Libraries`, or in the
directories `LIBVA_DRIVERS_PATH` lists, and reads `/etc/libva.conf` if there is one. The drivers
are radeonsi's, which the [Mesa port](../mesa/README.md#radeonsi) builds for x86-64, and Intel's
media driver, which [its port](../media-driver/README.md) builds for x86-64. libva's
trace (`LIBVA_TRACE`) names threads by `pthread_self`, since upstream knows no system call for a
thread's number here.

## The display

Upstream's displays are a DRM device, an X11 or Wayland connection, or a Windows adapter, each in
a library of its own beside the core. DesktopOS's, [va_desktop.c](va_desktop.c), declared in
[`<va/va_desktop.h>`](../../user-include/va/va_desktop.h), is `vaGetDisplayDesktop()`, with a
display type of its own, `VA_DISPLAY_DESKTOP`. It names the driver by the native-context protocol
of the GPU `libgpu.so` opens: radeonsi for amdgpu's and Intel's media driver (`iHD`) for xe's. The
driver then opens the GPU itself, as RADV and ANV do. Its DRM state holds no descriptor (`-1`),
which Intel's media driver takes to open its own and radeonsi does not read. On a machine with
neither GPU it names no driver, so `vaInitialize` fails without loading one that would find no
GPU.

## The SDK

[The SDK](../../library/sdk.md) exports upstream's public headers in `va/`, the generated version
header, and `<va/va_desktop.h>`, with the packages `libva` and `libva-desktop`, whose version is
the interface's, 1.24.0, as upstream's packages give it.

## Tests

[vainfo](../../apps/video/vainfo.cpp) reports the driver and its profiles, and creates and
destroys a decode context for each profile the driver decodes. The TestSuite's `useVaapi` runs
it: it must succeed where the AMD or Intel GPU driver serves a GPU, and elsewhere, as in QEMU,
report no driver. On x86-64 the test first loads both drivers, so one that cannot be loaded fails
everywhere.
On the laptop on 2026-11-07, in the production build of `ee297a8bd`, vainfo ran from a Terminal
and succeeded, radeonsi making its context on the GPU. Decoding through it is checked with
FFmpeg (see [drivers/video.md](../../drivers/video.md#phases)).

Upstream's [license](../../external/libva/COPYING) is installed as `/Desktop/Licenses/libva`.
