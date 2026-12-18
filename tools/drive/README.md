# Golden images

[goldens.json](goldens.json) drives the production desktop through a few fundamentals and compares
the screen with the images in [golden/](golden) at each step:

| Image | What it shows |
| --- | --- |
| `desktop` | the bar and the wallpaper after boot, once the display has been resized to 1280×800 |
| `terminal` | a Terminal window opened from the bar's icon, with zsh's prompt |
| `launcher` | the launcher, opened with Super+Space, with a search typed into it, above the Terminal after `echo Hello, World! $((6*7))` ran in it; and again after the session was locked and unlocked |
| `locked` | the [lock screen](../../services/lock.md) with no password set, over the wallpaper, after Super+L |
| `unlock` | the lock screen at boot, listing the one user volume, which is encrypted, from [encrypted.json](encrypted.json), after which `desktop` is checked again |
| `linux` | the window of a program in Linux ([bridge.md](../../services/vms/bridge.md)) beside the Terminal that started it, after keys typed in it and a press that opened its popup, from [linux.json](linux.json) |

Together they exercise booting to the shell, a resize through QEMU's VNC server, a click, typing
with and without Shift, Enter, a key chord, locking and unlocking the session, and drawing the bar,
wallpaper, window frames, terminal text, the launcher and the lock screen. `linux` does the same for
the windows of Linux's programs where both Linux and the compositor draw on the processor: their
size, position, colors and opacity, and their input. [tools/drive.py](../drive.py) runs them; its
`--help` describes the steps.

```bash
tools/drive.py run <arch> --fresh tools/drive/goldens.json
tools/drive.py run <arch> --fresh --encrypt "correct horse" tools/drive/encrypted.json
tools/drive.py run <arch> --fresh --add /Apps/Linux ../DesktopOS-Ports/out/<arch>/Linux \
    --add /Home/windowtest build/<arch>/windowtest tools/drive/linux.json
```

The last needs a build machine where virtual machines run in QEMU
([guests.md](../../kernel/guests.md#testing)), and the Linux port built, with `./ports.py build linux
--arch <arch>` in `../DesktopOS-Ports`. The program is the test suite's
[windowtest.c](../../apps/testsuite/linux/windowtest.c), which `ninja -C build/<arch> windowtest`
builds.

`--fresh` matters: a setting earlier runs left in `Data.img`, such as another wallpaper, changes the
screen. A step that fails leaves the screen it saw, and the same with every differing pixel magenta,
in `out/<arch>/production/golden`.

## Keeping them few

The images are of the whole screen at one size, 1280×800, so any change to how the desktop looks
changes them. That is the point for the fundamentals and the wrong trade for anything else: a
behavior the test suite can check belongs in [apps/testsuite](../../apps/testsuite/README.md), and
look and feel is reported by the person using the system. Add an image only for a fundamental none of
these show.

The clock and the volume icon beside it, whose position follows the clock's width, are ignored in
every image. The Terminal step sleeps before its image because zsh takes seconds to draw its first
prompt on a fresh data volume (about 3.5 s on aarch64 under HVF), and `--update` takes an image
when its step runs; comparing also retries until the screen matches or the step's timeout passes.

## Updating them

When a change is meant to alter what they show, write them again from the build machine's
architecture and look at each before committing:

```bash
tools/drive.py run <arch> --fresh --update tools/drive/goldens.json
```

The same images serve both architectures: a channel may differ by one level, which is how far the two
architectures' builds round the bar's gradient apart (measured 2026-10-30), and nothing else
differed.
