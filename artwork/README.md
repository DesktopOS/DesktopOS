# Artwork

The system's mark and the boot splash, authored as SVG. Icons the running system draws live in
[icons/](../icons/README.md) instead; nothing here is read at run time.

| File | What it is |
|---|---|
| [mark.svg](mark.svg) | The mark alone: two slanted panes, blue in front of green, with a gap cut out of the green one so it works on any background |
| [logo.svg](logo.svg) | The mark beside the "Desktop / Operating System" wordmark in Noto Sans Bold and Regular, on a transparent background |
| [scene.svg](scene.svg) | The splash background: a sky with a sunrise over layered hills, 1600 × 900 units |
| [boot/](boot) | The QOI images the EFI loader embeds, rendered from `scene.svg` and `logo.svg` |

`mark.svg` and `logo.svg` share one definition of the mark; edit both together.

## The boot splash

On the PC the [EFI loader](../kernel/machine/pc/efi/splash.cpp) draws the splash as soon as it
has chosen the display mode, before reading the kernel. It scales the scene to cover the screen,
cropping whichever dimension overflows equally from both sides, and draws the logo over it at
(468, 300) in the scene's units, 672 × 212 units in size. Those numbers are in `splash.cpp`; move
them with the logo. Nothing else draws until the compositor's first frame unless the
`keepconsole=1` boot option asks the kernel to show its output; see
[the kernel console](../services/output.md#the-kernel-console). The other machines have no
framebuffer before their display drivers, so they show no splash.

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

## Rendering

[tools/render-artwork.py](../tools/render-artwork.py) renders `scene.svg` and `logo.svg` with
headless Chrome, which draws the gradients, blur and text they use, and writes `boot/*.qoi`. The
build uses the committed images and needs no SVG renderer, so run it by hand after changing either
SVG, and commit the results:

```bash
tools/render-artwork.py --png /tmp/splash
```

`--png` also writes the renders as PNGs to look at. `--chrome` names the browser if it is not in
the usual place.
