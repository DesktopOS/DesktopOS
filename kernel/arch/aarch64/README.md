# aarch64 port — imported, not building

This tree and `kernel/machine/{raspi4b,qemuarm64}` are the aarch64 kernel from
`~/Developer/DesktopRPI`, imported so that project can be retired. **None of it
is compiled.** `kernel/meson.build` enters exactly one `arch/` and one
`machine/` directory, chosen by the `machine` option, and `pc` is still the only
choice. Nothing here can affect the x86-64 build.

Provenance: DesktopRPI at `50c7f77` (2025-07-27, 53 commits from 2025-06-16),
plus the uncommitted working-tree changes that were still sitting on top of it.

The C++ has been run through `tools/format.py`, so it is LLVM style like the
rest of the tree rather than the Google style it was written in; that is
whitespace and comment alignment only, and every file compares equal to its
DesktopRPI original with whitespace stripped. `start.S` and the linker scripts
are byte-identical. Nothing else was changed — no renaming, no banner comments,
no restructuring — because none of this can be compiled here yet, and edits a
compiler cannot check would only destroy information.

## What is here

    arch/aarch64/
      start.S            EL3→EL2→EL1 descent, MAIR/TCR, .bss zeroing at the
                         physical address, TTBR install, MMU enable, jump to
                         the high half, and the full 16-entry vector table
                         with kernel_entry/kernel_exit
      boot.cpp           main(), and an ESR_EL1 decoder that prints the
                         exception class and data-abort fault status
      pte.cpp            the ARM64 Pte class, getPte/mapPage/reservePte, and
                         the compile-time initial_selfmap / physicalMapPte
                         tables
      mm/                the memory manager this kernel was built around:
                         byte-per-page database at the top of RAM, a bitmap
                         buddy allocator, and a VA pool with mapIoSpace
      include/           its headers, left on their original include paths
                         (<mm/types.h>, <common/ptr.h>, …) so the sources
                         still resolve against each other

    machine/raspi4b/     BCM2711: PL011 UART (TX only), GPIO with the Pi 4
                         pull-up/pull-down registers, the VideoCore property
                         mailbox, an MMIO window, platform_init.cpp, linker.ld
    machine/qemuarm64/   a 13-line "Hello world!" to the virt board's UART

## What was deliberately left behind

`process/` and `sched/` were scaffolding, not code — `Process::Create()` has no
return statement — and DesktopOS already has a working process, thread and
scheduler. The CMake files pointed at a locally built LLVM tree in an untracked
`external/` that no longer exists. `config/__config_site` is superseded: this
build generates its own from upstream's `.in` (see `external/meson.build`).

## Known defects, carried over as-is

- `start.S:186` — the `ventry` macro emits `9: b 9b` *before* the branch to the
  handler, so every exception spins there forever. It was a debugging aid.
- `boot.cpp:109` — `exc_handler` still ends in `while (1);`, despite a commit
  named "Remove while(1) loop from exception handler".
- `mm/page_db.cpp:104` — `ramEnd = lowest < ramEnd ? lowest : ramEnd;` is
  tracking the *lowest* address into the variable named `ramEnd`. It was
  meant to be `ramStart`, which is initialised to `-1` and never assigned, so
  `PageDb::getRegion()` returns garbage at both ends.
- `machine/qemuarm64/start.S` defines `_start`, and so does `arch/aarch64/start.S`.
  Building the two together is a duplicate symbol. This target was never really
  built; DesktopRPI ran the raspi4b image under `qemu-system-aarch64 -M raspi4b`.
- `mbox.cpp` does no cache maintenance before handing the buffer to the
  VideoCore. It worked because it runs while the identity map is still live.

## What building this would take

1. **A toolchain.** `cross/aarch64-elf.ini`, modelled on `cross/x86_64-elf.ini`.
   The same constraint applies: clang on macOS cannot *link* for a bare-metal
   target, so linking has to go through `aarch64-elf-ld` in a `custom_target`.
2. **Meson wiring.** Add `raspi4b` to the `machine` option's `choices` in
   `meson.options`, map it to `arm64` in `kernel/meson.build`, and add
   `meson.build` files to these three directories. The structure is already
   shaped for it — that was the point of the arch/machine split.
3. **Reconciling two memory managers.** `arch/aarch64/mm/` and `kernel/memory/`
   are the same design solved twice. DesktopOS keeps a per-CPU `HyperspaceMapping`
   window; this tree uses a permanent physical direct map at
   `0xffffff8000000000` and `physicalAddressToVirtual()`, which is simpler and
   is the direction `kernel/memory/` should probably move anyway. Do that before
   wiring a second architecture, not after.
4. **Namespaces.** The naming conventions already match — that migration took
   DesktopOS *to* these conventions. What differs is depth: this tree uses
   `desktop::kernel::mm`, `::machine::raspi4b` and `::arch::arm64`, where
   DesktopOS is flat `desktop::kernel` with a `::boot` sub-namespace. Pick one.
5. **libc.** These sources call `puts`/`printf` and get them from llvm-libc via
   the three `__llvm_libc_stdio_*` hooks, exactly as `kernel/io/interop.cpp` does
   here. `pl011_uart.cpp` has its own copy of that hookup; it should use the
   existing one.
