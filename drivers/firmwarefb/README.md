# Firmware framebuffer display

`FirmwareFb` presents CPU-rendered frames through the linear framebuffer initialized
by UEFI Graphics Output Protocol (GOP). It is the display path for a UEFI PC with no
native display driver. It requires firmware to expose a working, directly addressable
GOP framebuffer. On the Ryzen 5 PRO 3500U laptop the [AMD GPU driver](../amdgpu/README.md)
takes the display instead when it binds, showing the same surface.

The driver does not program AMD registers or run GPU command streams. Firmware
initializes the display engine, panel and link before the OS takes control. The
[GOP specification](https://uefi.org/specs/UEFI/2.10/12_Protocols_Console_Support.html#graphics-output-protocol)
defines the framebuffer handoff. This avoids depending on an incomplete native AMD
modesetting implementation for the first hardware boot.

## Boot and ownership

The [EFI loader](../../kernel/machine/pc/efi/loader.cpp) queries modes on the first
GOP instance returned by firmware and selects the supported direct-framebuffer mode
with the largest pixel area. Ties retain the
current mode when possible. If setting the selected mode fails, it reads the current
mode again. Selection happens before `ExitBootServices`; the driver never calls
firmware. The selected mode's aperture, dimensions, row stride, pixel size and color
masks cross the versioned `BootInfo` handoff.

The loader excludes the page-rounded aperture from usable RAM, including firmware
maps that classify scanout storage as reusable RAM. This keeps the allocator and
write-back direct map away from the display's memory. Invalid extents, overlapping
or noncontiguous color masks, short rows and GOP blit-only modes are rejected.

The kernel publishes a `firmware:framebuffer` node with one aperture and a
[framebuffer layout](../../common-include/desktop/framebuffer.h). The device-table
node extension preserves the existing prefix; readers return an absent layout for
older, shorter nodes. Device Manager sends the layout alongside a handle covering
the aperture, including its offset within the first page. No general physical-memory
or DMA-allocation authority is granted to the driver.

Device Manager delays this fallback until the full binding pass has processed
native drivers and all enumerating buses have finished. It binds the firmware
display only when no native display is active. Once the firmware display is bound,
later native display binds are suppressed: runtime ownership transfer is not yet
implemented. This policy currently covers the display class as a whole, rather
than associating individual firmware scanouts with PCI functions.

## Presentation

The driver implements [Display](../display.capnp) without changes to scene drawing.
Clients map a separate, packed XRGB8888 RAM pageset with ordinary write-back caching.
The driver privately maps scanout memory with write combining. It copies only the
clipped damage rectangles on `flush`, respecting firmware row padding and converting
RGBX, BGRX and supported contiguous bitmask formats of one to four bytes per pixel.
Reserved channel bits are written as zero. Padding and pixels outside the rectangles
are untouched. Until the first flush the scanout keeps what boot left on it, the
[boot splash](../../artwork/README.md), so the screen goes from the splash to the
compositor's first frame with nothing between.

One store-completion barrier runs after every rectangle of a flush is copied, before
the reply. Completion means the CPU copy is complete and the caller may reuse the source. It does not promise vblank,
atomic presentation or freedom from tearing. The mode and buffer allocation stay
fixed; `watch` answers an old generation immediately and otherwise remains pending.

`blank` writes black over every visible scanout pixel, leaving row padding untouched,
and later flushes copy nothing until `blank(false)` copies the whole frame back.
Firmware keeps the display engine scanning out and the panel's backlight on, so
blanking saves the copies but not the panel's power. The handoff describes no
backlight, so `brightness` and `setBrightness` answer `kNoCall`.

The compositor retains its existing renderer and presentation boundaries. A future
GPU renderer can use its own resource and completion interfaces; the firmware
aperture is not exposed as a requirement of scene drawing.

## QEMU and hardware bring-up

Run `tools/run.py test x86_64 --headless --hardware`. This uses OVMF with QEMU's
standard VGA adapter instead of virtio-gpu, alongside SATA storage and USB input.
Only the firmware uses the VGA programming interface; DesktopOS uses the same GOP
handoff and framebuffer driver intended for a physical PC. Normal x86 QEMU runs
retain virtio-gpu, and AArch64's two device sets retain their existing virtio display.

The tests verify the selected display backend, one bound display, shared frame
handles, flush and watch behavior, compositor presentation, and agreement between
the firmware handoff and the reported display mode. Pixel tests cover channel
conversion, row padding, unaligned destinations, clipped and empty rectangles,
overflowing coordinates, and invalid layouts.

QEMU does not emulate this Ryzen's Radeon display engine. Its
[ATI device](https://github.com/qemu/qemu/blob/master/hw/display/ati.c) models older
Rage 128/Radeon RV100 hardware. Testing that register interface would not validate
a driver for this APU. GOP emulation validates the generic handoff and presentation
path; the laptop still needs a physical boot test.

For that test, build the product with `tools/run.py production x86_64 --headless
--hardware`, then use `build-x86_64-production/Boot.disk` as the boot disk and
`Desktop.img` as the system volume. The boot disk alone does not contain the
compositor and display driver. See [boot layout](../../kernel/boot.md) and
[volume discovery](../../services/files.md). UEFI must boot the unsigned
`EFI/BOOT/BOOTX64.EFI`; Secure Boot signing is not supplied by this project.
Storage and USB support on the particular machine remain separate hardware checks.

## Native AMD work

On the laptop the [AMD GPU driver](../amdgpu/README.md) binds before this fallback
would, keeps firmware's mode and scanout, and adds what this driver cannot: flips at
vertical sync, GPU acceleration, blanking the pipe, and the panel's backlight. Mode
changes, connector discovery, EDID, hotplug and suspend/resume remain undone there too;
see its [limitations](../amdgpu/README.md#limitations). Handing the display from this
driver to a native one at run time is also undone, which is why the Device Manager
binds this driver only after native drivers have had their chance.

## Validation

On 2026-09-10, all system tests passed with each command below using the default
512 MB, four-CPU QEMU configurations:

```sh
tools/run.py test x86_64 --headless
tools/run.py test x86_64 --headless --hardware
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --hardware
```

The x86 hardware run used FirmwareFb at 3840×2160; the other runs used VirtioGpu.
A production x86 hardware boot also rendered the shell at 3840×2160, verified with
a QMP scanout capture. A second production boot with
`-device virtio-gpu-pci,xres=2560,yres=1920` added to the hardware configuration
selected VirtioGpu and did not start FirmwareFb, exercising native-driver precedence
when a firmware framebuffer was also available. These results establish emulated
behavior only; the Ryzen/Radeon machine remains untested.
