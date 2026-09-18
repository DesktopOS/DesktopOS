# Historical CPU renderer measurements — 2026-09-09

These measurements describe the comparison delivered in commit `72c7f5a0`.
Reproduce them from that revision using its `apps/ui-demo/README.md` commands.
The current tree uses Skia throughout the desktop and has no renderer switch or
paired comparison executable. The measurements below predate that migration.
The specialized native renderer takes less CPU time on this opaque-rectangle and
FreeType workload. Skia is the selected general drawing engine because the native
UI needs broader drawing capabilities; see the
[architecture decision](../../library/ui.md#rendering-and-text).
The measurements do not predict GPU performance or the cost of a complete toolkit.

## Configuration and scope

The host is an Apple M1 Pro (10 CPU cores, 16 GiB RAM), macOS 26.6.2. Native tests
use Apple clang 21.0.0; DesktopOS uses Homebrew clang 23.1.0. Both renderer paths
and the host FreeType baseline use `-O3`. The target uses ThinLTO. Skia is pinned
to milestone 149, with its [CPU configuration](../../ports/skia/README.md).

QEMU 11.1.1 runs four vCPUs, 512 MiB RAM and a 2560×1920 display. The regular
matrix uses TCG with Cortex-A72 or Core 2 Duo. `--hardware` selects the alternate
emulated input devices, not GPU acceleration. Builds and QEMU runs initiated by
this task were serial during measurement; the host was not otherwise isolated.

The revision's README records commands, warmup, paired ordering, timing boundaries,
pixel format, mask caching and exclusions.
The benchmark covers the shared rectangle/text scene. Skia's own text renderer,
shaping, a full toolkit and GPU work are outside the measurements.

## Paired CPU results

Times below are microseconds for a 640×420 logical scene. Ranges span the per-run
upper medians: three host repetitions, five runs for each TCG architecture (the four
matrix configurations and the larger-window validation repeat), and one HVF run.
Each median comes from sixty paired samples. The [recorded data](measurements-2026-09-09.json)
contains every size/scale, means, medians, p95 values, checksums and exact commands.
The broad TCG ranges are a reason to avoid treating these as precise hardware ratios.
Scale is in 120ths, and these runs predate it becoming a setting; select one now with
`Settings set system.display.scale 1.5` and reboot.

| Environment | Scale | Native median (µs) | Skia median (µs) |
|---|---:|---:|---:|
| macOS host, M1 Pro | 180 | 100 | 241–242 |
| macOS host, M1 Pro | 240 | 179–182 | 329–331 |
| DesktopOS aarch64, TCG | 180 | 779–854 | 24,485–35,997 |
| DesktopOS aarch64, TCG | 240 | 1,218–1,577 | 35,435–52,587 |
| DesktopOS x86_64, TCG | 180 | 660–805 | 39,016–48,578 |
| DesktopOS x86_64, TCG | 240 | 1,098–1,148 | 56,633–70,682 |
| DesktopOS aarch64, HVF | 180 | 116 | 1,331 |
| DesktopOS aarch64, HVF | 240 | 217 | 2,001 |

HVF executes the guest CPU on the M1 Pro. It does not accelerate drawing with a
GPU, and display devices remain emulated. Reproduce that additional run with:

```sh
meson configure build-aarch64 -Dqemu_hardware_acceleration=true
tools/run.py test aarch64 --headless
meson configure build-aarch64 -Dqemu_hardware_acceleration=false
```

The host/guest and TCG/HVF gaps are observations, not an attribution to a particular
instruction, allocator or cache. Profiling is needed to separate those costs.
The current adapter issues an image draw per cached glyph. Evaluate Skia's own
cached text path before generalizing these results to its text performance.

## Window presentation and memory

These are single 120-frame runs at scale 240 with default input devices. The
window contains 2544×1868 pixels. Paint and commit are measured separately; neither
is a physical display-latency measurement. These runs are sequential rather than
paired, so the lower Skia commit means do not demonstrate a compositor advantage.

| Environment | Renderer | Mean paint (µs) | Mean commit (µs) | Resident pages | Private pages |
|---|---|---:|---:|---:|---:|
| aarch64 TCG | Native | 6,173 | 2,120 | 9,999 | 80 |
| aarch64 TCG | Skia | 130,269 | 1,549 | 10,330 | 88 |
| x86_64 TCG | Native | 6,019 | 1,419 | 10,050 | 80 |
| x86_64 TCG | Skia | 135,428 | 1,833 | 10,409 | 88 |
| aarch64 HVF | Native | 3,144 | 3,502 | 9,999 | 80 |
| aarch64 HVF | Skia | 7,789 | 2,225 | 10,332 | 88 |

Pages are 4096 bytes. The two presentation images account for 38,017,536 pixel
bytes at scale 240 and 38,185,688 at scale 180, excluding allocation rounding and
resize transients. Final resident-page snapshots include those buffers, code,
fonts and runtime; they are not heap peaks. Both modes load libskia, although the
native path touches fewer of its pages. Additional Skia private memory in the
listed runs is eight pages (32 KiB); that difference is not its total memory cost.

The paired offscreen benchmark uses one image: 2,436,840 bytes at 640×420/180 and
4,324,320 at 640×420/240, including seven pixels of row padding. Neither renderer
allocates a second full-size scratch image in the adapter.

Stripped ELF file sizes from the test builds, measured with `stat` on 2026-09-09:

| Architecture | libskia.so | Existing libfont.so | ui-demo (both adapters) |
|---|---:|---:|---:|
| aarch64 | 3,624,856 B | 536,680 B | 38,432 B |
| x86_64 | 4,437,152 B | 582,224 B | 42,576 B |

These sizes exclude separate debug files and compressed system-volume packaging.
They are file sizes, not resident memory.

## Validation and follow-up

All nineteen host suites passed with
`meson test -C build-aarch64 --no-rebuild --print-errorlogs` after rebuilding.
All eight headless TCG combinations passed: aarch64/x86_64, default/`--hardware`
input devices, and display scales 240/180. The larger synthetic window, which
exposes the capability scene's curves, additionally passed on both architectures
at scale 240. The aarch64 HVF run passed the full suite as well. The recorded data
retains each run's exit status. Both test configurations are restored to scale 240
with CPU virtualization disabled.

Host raster previews were inspected, and host tests verify clipping, padding,
partial damage and RGB tolerance. Interactive QEMU resizing, pause/resume, close
and Console feel remain manual checks.

Skia performance work should
profile the image-mask adapter and compare Skia's own text caching with the
required shaping and font policy. Keep the
[GPU resource and synchronization direction](../../library/ui.md#rendering-and-text)
independent of this CPU result. No GPU, input-latency or physical-vblank guarantee
follows from these measurements.
