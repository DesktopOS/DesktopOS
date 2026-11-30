# Intel GPU driver

`IntelGpu` drives the Xe3 graphics of the Dell XPS 13 DX13260's Wildcat Lake processor
(`8086:fd80`). This is its first step, G1 in the [bring-up plan](../xps13-proposal.md#display-and-gpu):
it keeps the built-in eDP panel as firmware lit it and adds what
[FirmwareFb](../firmwarefb/README.md) cannot, the panel's backlight and blanking by it. It
programs no mode, link or panel power, and runs nothing on the GPU. Built 2026-11-30;
brightness and the keys work on the laptop, and blanking is untried there.

Register offsets and the order of operations follow Linux's i915 and xe display code (MIT),
checked against traces of xe on the laptop.

## Binding

1. It reads pipe A's transcoder and its first plane as firmware left them, and logs them. It
   takes the device only if the transcoder and plane are on and the plane scans out linear,
   uncompressed XRGB8888 from the start of its surface, which the processor can write; otherwise
   it declines, and FirmwareFb shows the screen. Under Linux, firmware left a 2560x1600 plane
   at GGTT address 0xff000000 with a 10240-byte stride.
2. It finds the surface's memory through the GGTT, eight megabytes into BAR 0. Each entry must
   be present and the entries one run. From graphics 12.70 an entry marked "device memory" holds
   an offset into BAR 2, whose first eight megabytes are the GGTT and the rest stolen memory, as
   xe's `detect_bar2_integrated` says; an entry without the mark holds a physical address. Linux
   found firmware's framebuffer 8 MB into BAR 2, at the start of stolen memory.
3. BAR 2 holds the firmware framebuffer, so PciBus publishes it empty rather than size it
   ([Enumeration and matching](../README.md#enumeration-and-matching)). The driver reads its
   address from configuration space and maps the surface through a physical pageset, which its
   manifest's `physical-memory` right allows, write-combining.
4. If firmware left the south display's first backlight PWM running, the driver takes it over.

## Presentation

As FirmwareFb does: callers draw into a pageset of packed XRGB8888, and `flush` copies the
rectangles into the surface with the processor. Nothing waits for a vertical blank, so a copy can
tear. The output is the panel, built in, at firmware's mode; its EDID and refresh rate are not
read yet, so it reports neither.

## The backlight

The PWM's period is the VBT's frequency in cycles of its clock (192000, 200 Hz, on the XPS 13),
and its duty cycle is the brightness. `setBrightness`'s level runs from a floor of 6/255 of the
period, the XPS 13's VBT minimum that Linux keeps, to the whole period; the VBT itself is not read
yet. The level found is what firmware left (the whole period under Linux's capture). The
brightness keys reach the compositor as ACPI video notifications, and it sets the level
([Brightness](../../services/windows.md#brightness)).

## Blanking

Blanking puts the plane out, so the pipe shows black and stops reading memory, then clears the
panel power sequencer's backlight enable and stops the PWM: Linux's order for the backlight, less
its 200 ms wait before panel power goes, since the panel stays powered. Unblanking copies the whole
frame, shows the plane, waits 20 ms for it to be scanned out, then starts the PWM as Linux's
`cnp_enable_backlight` does and sets the enable. The link and the panel stay on throughout; turning
the panel off is G2's, once the driver can light it again.

## Limitations

- Suspend is refused, as FirmwareFb refuses it: waking needs the display engine programmed again.
  The XPS 13 cannot suspend to RAM, so nothing asks.
- Only the panel. USB-C displays are G3.
- The cursor is the compositor's to draw, and nothing converts color.
