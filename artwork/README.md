# Artwork

The system's mark, the boot splash and the default wallpaper, authored as SVG. Icons the running
system draws live in [icons/](../icons/README.md) instead. Only the renders are installed; nothing
reads the SVGs at run time.

| File | What it is |
|---|---|
| [mark.svg](mark.svg) | The mark alone: two slanted panes, blue in front of green, with a gap cut out of the green one so it works on any background |
| [logo.svg](logo.svg) | The mark beside the "Desktop / Operating System" wordmark in Noto Sans Bold and Regular, on a transparent background |
| [scene.svg](scene.svg) | The splash background and default wallpaper: a sky with a sunrise over layered hills, 1600 × 900 units |
| [boot/](boot) | The QOI images the EFI loader embeds, rendered from `scene.svg` and `logo.svg` |
| [wallpapers/](wallpapers) | `Hills.jpg`, the default wallpaper, rendered from `scene.svg` |
| [screenshot.png](screenshot.png) | The picture at the top of the project's [README](../README.md): Terminal, Files and Activity tiled on one workspace, at 2560 × 1600 and a display scale of 2. It is of the x86_64 production build under QEMU, taken with [tools/drive.py](../tools/drive.py), and is not installed |
| [screenshot-linux.png](screenshot-linux.png) | The README's picture of [Linux programs](../README.md#linux-programs): Blender in Debian 13, with the mark modeled in it, beside Terminal and Files, taken the same way with the `linux` port installed. It is not installed |

`mark.svg` and `logo.svg` share one definition of the mark; edit both together.

## The boot splash

The [EFI loader](../kernel/machine/efi/splash.cpp) draws the splash as soon as it
has chosen the display mode, before reading the kernel. It scales the scene to cover the screen,
cropping whichever dimension overflows equally from both sides, and draws the logo over it at
(468, 300) in the scene's units, 672 × 212 units in size. Those numbers are in `splash.cpp`; move
them with the logo. Nothing else draws until the compositor's first frame unless the
`keepconsole=1` boot option asks the kernel to show its output; see
[the kernel console](../services/output.md#the-kernel-console). A machine another loader starts,
such as QEMU's `virt` board given its kernel directly, shows no splash, nor does one whose firmware
gives the loader no framebuffer.

The pictures are compiled into the loader with `#embed`, so a USB stick, an installed disk and a
network boot all show it without another file to carry. They cost the loader about 730 KB, which
the firmware's own TFTP client reads at about 1 MB/s on the Ryzen laptop (see
[network boot](../kernel/boot.md#network-boot)).

The background is rendered at 960 × 540 and enlarged, with linear interpolation and ordered
dithering against banding: it is all soft gradients, and a full-size render would add over a
megabyte. The logo is rendered for a 2160-line screen and area-averaged down to size, so its edges
stay sharp. All of it is integer arithmetic, since the loader may not touch floating-point state.

Decoding and scaling take about 10 MB of boot services memory on a 1080-line screen and 19 MB on
a 2160-line one, all freed before the loader reads the kernel. If the loader cannot allocate it,
it fills the screen with the default desktop color instead.

## The default wallpaper

The desktop shows the same scene, so the compositor's first frame takes over from the splash
without the hills moving: the logo goes and the windows and desktop bar arrive.
`wallpapers/Hills.jpg` is installed on the system volume at `/Desktop/Wallpapers/Hills.jpg`, which
`wallpaper.image` in [system.appearance](../library/ui/appearance.json) names by default with the
`fill` placement.

Fill scales a picture to cover the screen and crops the excess equally from both sides, as the
loader does ([wallpaper.cpp](../services/compositor/wallpaper.cpp)). The two round the offset
differently, the compositor to the nearest pixel and the loader toward zero, so on a screen that
is not 16:9 the scenes can sit up to a pixel apart. On a 16:9 screen neither crops. Compared at
3840 × 2160 under `tools/run.py production x86_64 --hardware --headless --screenshot` on
2026-10-15, with a QMP screendump of the splash, the two differ by about one level per channel
away from the logo and the bar, and match best unshifted.

It is rendered at 3840 × 2160, for a 2160-line screen, as a JPEG at quality 0.92, about 220 KB.
The compositor decodes a JPEG reduced to the screen it fills, so a smaller screen decodes fewer
pixels.

## Rendering

[tools/render-artwork.py](../tools/render-artwork.py) renders `scene.svg` and `logo.svg` with
headless Chrome, which draws the gradients, blur and text they use, and writes `boot/*.qoi` and
`wallpapers/Hills.jpg`. Chrome's canvas encodes the JPEG, so the tool needs no image library. The
build uses the committed images and needs no SVG renderer, so run it by hand after changing either
SVG, and commit the results:

```bash
tools/render-artwork.py --png /tmp/splash
```

`--png` also writes the renders as PNGs to look at. `--chrome` names the browser if it is not in
the usual place.
