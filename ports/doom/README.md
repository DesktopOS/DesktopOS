# Doom

DesktopOS builds [DoomGeneric](../../external/doomgeneric) as `/Desktop/Apps/Doom` on
aarch64 and x86_64. It uses native windows, keyboard and mouse events, monotonic timing and
libc file operations. The engine renders in software at 320×200; Skia scales its
image to a centered 4:3 rectangle with nearest-neighbor sampling and black bars.

## Game data and launch

Supply a Doom IWAD separately. No game data is bundled or downloaded by the build.
Put a conventionally named WAD, such as `doom1.wad`, `doom.wad` or `doom2.wad`, in
`/Home/Doom`, then launch `Doom` from the desktop bar. Names are case-insensitive
when identifying the game, but filesystem lookup uses the actual filename.

From Console, an explicit path also works:

```sh
Doom -iwad /Home/Doom/doom1.wad
Doom -iwad /Home/Doom/doom2.wad -warp 1
```

Automatic discovery searches the current directory, `DOOMWADDIR` if set, then
`$HOME/Doom`. An absent or empty `HOME` uses `/Home`. `DOOMWADPATH` is not parsed.
The engine's IWAD preference determines which game starts when several are found;
use `-iwad` to select one. See [the upstream search implementation](../../external/doomgeneric/doomgeneric/d_iwad.c)
and [the local overlay](../../tools/doom-port.py).

Configuration is stored in `$HOME/Doom/`, and save slots in
`$HOME/Doom/savegames/<base-game IWAD name>/`. These directories are created as
needed. The base-game name comes from the engine, so renamed WAD files do not each
get their own saves. `-config` and `-extraconfig` retain upstream's explicit-file
behavior. Configuration is written on normal quit, including the window's close
button. Closing a window does not automatically save the current level.

## Controls and limits

| Key | Default action |
|---|---|
| Arrow keys | Move forward/backward and turn |
| Ctrl | Fire |
| Space | Use/open |
| Shift | Run |
| Alt + arrows | Strafe |
| Comma / period | Strafe left / right |
| Escape | Menu, including save/load and quit |
| Enter | Confirm a menu selection |
| Tab | Automap |
| Number keys | Select a weapon |

Letters and punctuation are forwarded for cheats and save names. Key bindings
remain the engine's configuration values. Native repeats are ignored because the
engine tracks held keys and handles menu repetition. Focus changes and input
overflow release held keys; losing focus does not automatically pause the game.

Mouse capture follows Doom's gameplay callback: active levels capture; menus, pause
and demos release. Move to turn (vertical motion moves forward/backward); left fires,
right strafes and middle moves forward by default. Bindings and the menu's mouse
sensitivity use the engine's configuration values. `-nomouse` or `use_mouse 0` disables
capture. Mouse samples retain button transitions and sum adjacent movement; the adapter
consumes one sample per input poll and bounds each axis to ±32767 counts. Its bounded
sample backlog clears buttons on overflow. Capture/focus changes clear pending samples.
**Super+Escape** releases the pointer; click in the game to capture again. Losing focus
does not pause Doom. The [OS capture contract](../../services/windows.md#relative-pointer-capture)
describes revocation and device limitations.

For unbounded turning in QEMU, launch with:

```sh
tools/run.py production aarch64 --relative-pointer
```

Capture the host pointer in the viewer too. The default absolute tablet supplies no
captured movement. The [SPICE viewer](../../tools/utm/README.md) captures on click and
releases with Control+Option+G; Super+Escape releases the guest capture independently.

Sound effects, music and multiplayer are unavailable. The OS has a
[low-level PCM playback driver](../../drivers/audio.md); Doom has no audio adapter yet. The current
keyboard protocol does not supply function keys or Pause, so their original Doom
shortcuts cannot be used. Save/load remain available through the menu. The caption
is always `Doom`; the window API has no title-update operation. `-gfxmode` accepts
only `rgba8888`, the engine's default 32-bit format used by the native window.
Vanilla engine limits and WAD compatibility still apply; this is not a modern
limit-removing source port.

## Integration and smoke checks

[The adapter](../../apps/doom/main.cpp) runs Doom outside a single-threaded executor.
Its drawing and sleep hooks run the executor until their own operation completes,
servicing input and configuration watches at the same time. Engine entry points
are never called from those watches. Every acquired frame is fully initialized,
and borrowed Skia resources are destroyed before committing its lease. Resizing
retries presentation with a new frame under the [window contract](../../services/windows.md#client-frames).

[doom-port.py](../../tools/doom-port.py) selects the C sources from upstream's
Makefile and generates local overlays for normal exit, console/Logger errors,
writable configuration/save paths, IWAD discovery and native mouse polling/capture. The pinned submodule is
unmodified. Sound and multiplayer backends are not enabled. Upstream carries its
[GNU GPL license](../../external/doomgeneric/LICENSE); game data is separate.

Build without running the OS test suite:

```sh
ninja -C build-aarch64-production Doom
ninja -C build-x86_64-production Doom
```

A bounded interactive smoke run presents the requested number of frames, then
quits normally and writes configuration:

```sh
Doom -iwad /Home/Doom/doom1.wad -warp 1 1 --frames=120
```

`--frames` accepts 1 through 1,000,000 and counts accepted presentations, including
startup/wipe frames. `--help` prints native usage without opening a window or
requiring a WAD. Doom is not integrated into the OS test suite.

On 2026-10-02, both production architecture builds linked successfully. A brief
aarch64 QEMU smoke check used the shareware WAD in a temporary home volume,
discovered it automatically, entered a level, saved through keyboard menu input,
then reopened that save in a second launch. Both launches exited with status 0;
configuration and the save file were present afterwards. This does not establish
hardware behavior or compatibility with other WADs. A separate aarch64 production
smoke with a virtio relative mouse, CPU drawing at 2560×1920 and the same WAD checked
turning, firing, menu release, Super+Escape, click recapture and tab focus changes,
then quit through the menu with status 0. It used QMP input on a temporary home
volume, equivalent to the relative device selected by `--relative-pointer`.
The macOS SPICE viewer compiled; its host capture interaction remains for manual use.
