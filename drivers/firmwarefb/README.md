# Firmware framebuffer display

`FirmwareFb` presents CPU-rendered frames through the linear framebuffer initialized
by UEFI Graphics Output Protocol (GOP), or by the boot loader of an ARM machine. It is the
display path for a machine with no native display driver. It requires a working, directly
addressable framebuffer. On the Ryzen 5 PRO 3500U laptop the [AMD GPU driver](../amdgpu/README.md)
binds before this fallback would, keeps firmware's mode and scanout, and adds what this
driver cannot: flips at vertical sync, GPU acceleration, turning the pipe off when
blanked, the panel's backlight, and suspending to RAM. FirmwareFb shows the laptop's
screen only when that driver declines the device.

The driver programs no display hardware and runs no GPU command streams. Firmware
initializes the display engine, panel and link before the OS takes control. The
[GOP specification](https://uefi.org/specs/UEFI/2.10/12_Protocols_Console_Support.html#graphics-output-protocol)
defines the framebuffer handoff.

## Boot and ownership

The [EFI loader](../../kernel/machine/efi/loader.cpp) queries modes on the first
GOP instance returned by firmware and selects the supported direct-framebuffer mode
with the largest pixel area. Ties retain the
current mode when possible. If setting the selected mode fails, it reads the current
mode again. Selection happens before `ExitBootServices`; the driver never calls
firmware. The selected mode's aperture, dimensions, row stride, pixel size and color
masks cross the versioned `BootInfo` handoff. On an ARM machine the screen is instead the
one its devicetree's `simple-framebuffer` node describes.

The loader excludes the page-rounded aperture from usable RAM, including firmware
maps that classify scanout storage as reusable RAM. This keeps the allocator and
write-back direct map away from the display's memory. Invalid extents, overlapping
or noncontiguous color masks, short rows and GOP blit-only modes are rejected.

On an ARM machine the devicetree describes the screen instead, in a `simple-framebuffer`
node, as m1n1 does for a Mac's panel: its memory, width, height, stride and format, of
which the kernel reads `x2r10g10b10`, `x8r8g8b8`, `a8r8g8b8` and `r5g6b5`
([devicetree.cpp](../../kernel/machine/arm64/devicetree.cpp)). One whose pixels are in RAM
the tree gives the kernel is left alone, since the kernel maps RAM write-back.

The kernel publishes a `firmware:framebuffer` node with one aperture and a
[framebuffer layout](../../common-include/desktop/framebuffer.h), which follows the
node's common fields; readers return an absent layout for a table whose nodes are too
short to hold one. Device Manager sends the layout alongside a handle covering
the aperture, including its offset within the first page. The driver holds no System
right; like every driver it also receives its device handle, which it does not use.

Device Manager delays this fallback until the full binding pass has processed
native drivers and all enumerating buses have finished. It binds the firmware
display only when no native display is active. Once the firmware display is bound,
later native display binds are suppressed, since ownership cannot be handed over at
run time. This policy covers the display class as a whole, rather
than associating individual firmware scanouts with PCI functions.

## Presentation

The driver implements [Display](../display.capnp). Clients map a separate, packed XRGB8888 RAM pageset with ordinary write-back caching.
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
backlight, so `brightness` and `setBrightness` answer `kNoCall`, as do `setCursor`,
`moveCursor` and `setColor`, which leaves the cursor and any color conversion to the
compositor.

The driver refuses a suspend to RAM, since waking leaves the display engine unprogrammed
(see [Suspend and resume](../README.md#suspend-and-resume)). A suspend to idle keeps the
display engine powered, so the driver has nothing to do for one.

The firmware aperture is never exposed to clients, so scene drawing does not depend
on CPU access to scanout memory.

## Testing

Run `tools/run.py test x86_64 --headless --hardware`. This uses OVMF with QEMU's
standard VGA adapter instead of virtio-gpu, alongside SATA and NVMe storage and PS/2
input (see [the hardware device set](../README.md#the-hardware-device-set)). Only the
firmware uses the VGA programming interface; DesktopOS uses the same GOP handoff and
framebuffer driver as on a physical PC. Normal x86 QEMU runs use virtio-gpu, and so do
both of the virt board's device sets. `tools/run.py test aarch64 --headless --mac
--hardware` runs it on the [Mac model](../../tools/macmodel/README.md), whose panel is
3456×2234 with 10 bits a channel.

The tests verify the selected display backend, one bound display, shared frame
handles, flush and watch behavior, compositor presentation, and agreement between
the firmware handoff and the reported display mode. Pixel tests cover channel
conversion, row padding, unaligned destinations, clipped and empty rectangles,
overflowing coordinates, and invalid layouts.

QEMU does not emulate the laptop's Radeon display engine. Its
[ATI device](https://github.com/qemu/qemu/blob/master/hw/display/ati.c) models older
Rage 128/Radeon RV100 hardware, so testing that register interface would not validate
a driver for this APU. GOP emulation validates the generic handoff and presentation
path. A physical PC boots as [boot.md](../../kernel/boot.md) describes; UEFI must boot
the unsigned `EFI/BOOT/BOOTX64.EFI`, since this project supplies no Secure Boot
signing.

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
when a firmware framebuffer was also available.
