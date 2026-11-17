# DCN 1.0 bandwidth calculation

The display mode calculation amdgpu's display core runs for DCN 1.0, as Linux v7.2 has it under
`drivers/gpu/drm/amd/display/`, kept byte for byte so it can be compared with and updated from
upstream. Each file carries AMD's MIT notice, which the system's license notices collect
(`amdgpu-notices` in the top-level `meson.build`).

| File | Upstream | What it is |
| --- | --- | --- |
| `dcn_calc_auto.c`, `.h` | `dc/dml/calcs/` | Mode support, the voltage level, clocks, watermarks and each plane's global sync |
| `dcn_calc_math.c` | `dc/dml/calcs/` | Its arithmetic helpers |
| `dcn_calc_math.h`, `dcn_calcs.h` | `dc/inc/` | Their declarations, and the calculation's state (`dcn_bw_internal_vars`) |
| `dml1_display_rq_dlg_calc.c`, `.h` | `dc/dml/` | Each pipe's request sizes, delivery deadlines and time-to-urgent settings |
| `display_mode_enums.h`, `display_mode_structs.h`, `dml_inline_defs.h` | `dc/dml/` | What those take and give |

[bandwidth.cpp](../bandwidth.cpp) is the glue that drives them, in place of amdgpu's
`dcn_validate_bandwidth` and `dcn_bw_calc_rq_dlg_ttu` (`dc/dml/calcs/dcn_calcs.c`); see Working out
a schedule in the [driver's README](../README.md#working-out-a-schedule).

## The shim

The files include kernel and display core headers. [shim](shim) stands in for the few parts they
use, and is this tree's: the kernel's types as standard C, the display core's swizzle modes and the
other types `dcn_calcs.h` names in declarations of functions that are not built here, a display
mode library holding only the IP and bounding box parameters the deadlines read, tracing that
prints nothing, and assertions that are not evaluated. The kernel's `ASSERT` is a warning, and
some of these fail in ordinary use: the chroma deadlines of a surface with no chroma plane divide by
zero, for one.

## Building

The driver compiles the C files as upstream sources (`program_upstream_sources` in
[drivers/meson.build](../../meson.build)), with this directory and the shim on the include path,
without this tree's warnings, and with `-ffp-contract=off`: the kernel's arithmetic fuses no
multiply-adds, and the results are compared with what it computed. The `AMD GPU display bandwidth`
host test builds them for the build machine.

## Updating

Copy the files from a newer tag to the same names, build the host test, and check it still matches
the laptop's captures. A change that needs more of the display core than the shim gives belongs in
the shim, not in these files.
