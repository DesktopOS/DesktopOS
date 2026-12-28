# Kernel layout

An exploit against the kernel has to know where the kernel's code and data are before it can use
them. Boot chooses those places at random, once per boot, before the kernel runs any code that
stores an address: where the image runs, and where each of the regions the kernel maps for itself
starts. Every address space shares the kernel's half, so the layout is one per boot, not one per
process. [Address randomization](../library/address-randomization.md) describes the same for
programs and libraries.

The boot option `aslr=0` keeps the fixed layout below, which is also the one the kernel is linked
for ([commandline.md](../library/commandline.md)).

## Regions

Each region is placed in level 4 slots of its own (x86-64 PML4 entries, aarch64 TTBR1 level 0
entries) among slots 256 to 510, the kernel half less its last slot. Slot 511 holds where the image
is linked and what else boot reaches before the kernel's own address space exists, so nothing placed
at random overlaps it. Every slot is 512 GB.

| Region | Size | Placed at | Fixed place | Places |
|---|---|---|---|---|
| Image | its extent in 2 MB pages | any 2 MB from which it stays inside one gigabyte, in a slot of its own | where it is linked: `0xffffffff80100000` on the PC, `0xffffffffc0001000` on aarch64 | about 2^26 |
| Direct map | 512 GB | any gigabyte from which it ends at or below slot 510 | `0xffffff0000000000`, slot 510 | about 2^17 |
| Pool | 1 GB | any gigabyte in a slot of its own | `0xfffffe8000000000` | about 2^17 |
| Early devices | 1 GB | any gigabyte in a slot of its own | `0xfffffe0000000000` on the PC, `0xffffffff80000000` on aarch64 | about 2^17 |
| Self map, x86-64 only | one slot | any slot left | slot 256 | about 2^8 |

The counts are for the fixed images, which span three 2 MB pages on the PC and two on the virt
board, and the slots the earlier regions leave.

- **The image** is the kernel's code and data.
- **The direct map** maps all physical memory, which is how the kernel reaches the page database,
  page tables and every program's pages. It starts at the gigabyte holding the machine's lowest
  memory, which is zero on a PC and 1 GB on the virt board, and what it does not reach is left
  unused ([memory.md](memory/memory.md#physical-memory-layout)). It takes two slots unless it starts
  on a slot's boundary, so `DirectMap3` is two level 3 tables, and the direct map starts
  `Layout.directMap / 1 GB % 512` entries into the first.
- **The pool** is the kernel's virtual address allocator, which holds the heap's slabs, kernel
  stacks and device mappings ([pool.cpp](memory/pool.cpp)).
- **The early devices** are what boot maps before the pool exists: the firmware framebuffer on the
  PC, and on aarch64 the first gigabyte of physical address space as Device memory, where the virt
  board's interrupt controller and UART are (`deviceAddress`).
- **The self map** is the level 4 entry naming the level 4 table itself, through which x86-64 edits
  the loaded address space's tables (`getPte`). aarch64 reaches tables through the direct map and
  has none.

`Layout` in [layout.h](include/kernel/layout.h) holds where each one is. It starts with the fixed
layout, and `placeKernel` writes the chosen one before the first processor runs anything else. Only
what `physicalAddressToVirtual` adds, `directMapOffset`, comes later, once `initializePageDatabase`
knows where memory starts.

## Choosing

Each machine's `placeKernel` gathers what the layout is drawn from, and
[layout.cpp](kernel/layout.cpp) mixes it into a ChaCha20 key and draws every choice from the
keystream:

| Source | PC | virt board |
|---|---|---|
| Firmware | the loader's `EFI_RNG_PROTOCOL` seed, from `BootInfo` | `/chosen/kaslr-seed`, cleared once read, and `/chosen/rng-seed` |
| Processor | RDSEED, else RDRAND | RNDR |
| Counter | the time stamp counter | `CNTPCT_EL0` |

QEMU writes both devicetree seeds. The [random generator](random.md) takes the same firmware seed
later, keyed differently, so the layout reveals nothing about its key. A layout drawn from the counter alone can be guessed, and boot says
so on the console in every build.

Each region is chosen independently, in a slot no other region has, so learning where one is tells
an attacker nothing about the others beyond the slots they are not in.

## Moving the image

The kernel is a static position-independent executable, linked with `-pie` where it runs with
`aslr=0` ([kernel/meson.build](meson.build)). Code reaches the image relative to itself, so only
the pointers the image stores to itself need changing: about 2,300 words in each architecture's
test build, almost all of them in `.data.rel.ro`, packed as `DT_RELR`. The link writes each one's
linked value in place (`--apply-dynamic-relocs`), so the image is already correct where it was
linked, and [link-and-split.py](../tools/link-and-split.py) refuses an image holding any relocation
but a relative one, which boot would not apply.

Where the image is in physical memory is the boot loader's choice on aarch64, any multiple of 2 MB
([boot.md](boot.md#the-arm-board)), and fixed on the PC. It has no bearing on where the image runs.

Boot moves it in five steps, the same on both architectures:

1. The entry code ([boot.S](arch/x86_64/boot.S), [start.S](arch/aarch64/start.S)) builds page
   tables mapping the image where it is linked, and reaches everything relative to itself, so it
   runs at the physical address and the linked one alike. The PC's tables map the first gigabyte of
   physical memory there, which holds the image. aarch64's map the image alone, in 2 MB blocks, from
   wherever the entry code finds itself running.
2. At the linked address, with a stack and before the static constructors, it calls
   `placeKernel` with the image's physical address. That gathers the entropy, reads the command line
   for `aslr=0`, and calls `layoutKernel`, which chooses the layout.
3. `archMapKernelLayout` adds the regions' boot entries and maps the image a second time where it
   was placed, with 2 MB pages.
4. `layoutKernel` adds the slide to every word the relocations name, writing through the linked
   mapping. A relocation need only be at an even address, and the x86-64 TSS, a packed structure,
   holds a pointer at a multiple of four, so each word is read and written unaligned.
5. The entry code jumps by the slide and starts again where the image now runs: the stack, the
   exception vectors, the descriptor tables, then the static constructors and `startup`.

Everything `placeKernel` calls runs before relocation, so it must be plain code: no output, no
allocation, no exceptions, and no store of a pointer into the image, which the relocation would not
see. `initializeMemory` maps each program header at its address plus the slide, and the boot tables,
with both of the image's boot mappings, go when it switches to the kernel's own.

`virtualAddressToPhysical` gives the physical address of an address in the image through either
mapping: `Layout.imagePhysical` plus how far it is from `__executable_start`, which moves with the
image. The firmware structures boot reads before the direct map exists have mappings of their own in
the boot tables: the PC's `BootInfo` through `kLinkMappingBase`, and the devicetree through
`mapBootMemory`. Secondary processors find the image through startup data: the PC's trampoline reads its
stack there, being copied below 1 MB, and an aarch64 secondary reads the offset from its physical
address to where the image runs (`ApStartupData::virtualOffset`).

## Debugging

What the kernel prints or records for symbolizing on another machine names code by its link address,
as `Kernel.dbg` does, whatever the slide (`kernelLinkAddress`):

- a panic's instruction pointer, link register, stack trace and return addresses
  ([output.md](../services/output.md#logs)), and the other processors' frames;
- the kernel stacks of a [thread report](watchdog.md#a-stopped-user-space), less their high half;
- the lockup watchdog's warning;
- a trace's kernel frames and wake sources ([trace.md](../library/trace.md#sampling)).

So `llvm-symbolizer --obj=build/<arch>/kernel/<mode>-Kernel.dbg` and `tools/trace-report.py` read
them as they always have. `tools/panic.py --arch <arch> <log>` writes a panic's report, as a console
or `logview -p` gave it, with each of these addresses' functions and lines under it; `--kernel`
names the `Kernel.dbg` of a build other than the last one. A panic also prints `Kernel slide:`, for any other pointer into the image
a register or the stack held: less the slide, it is the linked address. Test builds log the whole
layout early in boot.

A debugger attached to QEMU's stub reads the running image. `tools/run.py --debug` boots with
`aslr=0`, so `Kernel.dbg` matches it as loaded, unless `--command-line` names `aslr` itself. To debug
a randomized boot, give lldb the slide from the console's `Kernel image at` line:

```sh
lldb -o "target create build/aarch64/kernel/test-Kernel.dbg" \
  -o "target modules load --file test-Kernel.dbg --slide 0xfffff3f7e0c00000" -o "gdb-remote 1234"
```

Run that way against a test build booted with `--debug --command-line aslr=1`, lldb named each
processor's frame in the idle loop, with its source line (2026-11-28, Xcode's lldb).

A fault before `startup` installs exception handling has nothing to report it and resets the
machine. Under QEMU, `-d int,cpu_reset` names the faulting instruction: until `placeKernel` returns
it is a linked address, and after it, booting the same build with `aslr=0` puts the image where
`Kernel.dbg` says.

The unwinder is given the program headers with the slide already added and a load bias of zero:
libunwind skips an object whose bias is above the address it is looking for, which a slide that
moves the image down is as an unsigned number ([interop.cpp](runtime/interop.cpp)).

## Costs

Measured on the Mac mini (Apple M4) on 2026-11-28, comparing the commit this one follows with it.

**Code.** x86-64 compiled the kernel in the large code model, which reaches every symbol through a
64-bit immediate; it now uses the default small code model, position independent, as aarch64
already did. aarch64's code stays in the model it was in and grows by about 1%: the code this adds,
and loads of the direct map's base and the Device gigabyte's from `Layout` where there were
constants, not measured apart. Sizes in bytes:

| Build | `.text` before | after | `.eh_frame` before | after |
|---|---:|---:|---:|---:|
| x86_64 test | 1,140,560 | 1,032,154 | 107,732 | 89,896 |
| x86_64 production | 977,712 | 881,801 | 99,144 | 82,464 |
| aarch64 test | 869,540 | 882,432 | 60,068 | 60,128 |
| aarch64 production | 748,076 | 756,160 | 56,256 | 56,424 |

**Boot.** Applying the relocations is a loop over about 2,300 words, once.

**Running.** The suite's benchmarks, from `tools/run.py test <arch> --headless`, one run before and
the runs after:

| | Before | After |
|---|---:|---:|
| aarch64 (HVF): RPC echo, 64 bytes, executor client, median | 8,660 ns | 8,580 and 9,300 ns |
| aarch64 (HVF): launching Hello, median | 744 µs | 752 and 734 µs |
| x86_64 (TCG): RPC echo, 64 bytes, executor client, median | 131,700 ns | 129,720 ns |
| x86_64 (TCG): launching Hello, median | 6,907 µs | 6,261 µs |

The aarch64 differences are within what separate runs show. TCG emulates the processor, so its
times follow the instructions run rather than any real processor's; fewer of them is what the
smaller x86_64 code shows there.

**Memory.** The boot tables gain three pages of `.bss` on the PC and four on aarch64, the direct
map's second level 3 table among them. With each region in a slot of its own, the kernel's own
address space needs a level 3 table for each, a page or two more than packing them did.

## Security

- **Without a leak**, an exploit must guess. A wrong guess at a kernel address faults in the kernel,
  which panics, and the machine starts again with a new layout.
- **A leaked address** gives away its own region, and the image's slide if it is a code address.
- **Physical placement is not random**: the image is loaded at 1 MB on the PC, and QEMU loads it 2 MB
  into the virt board's RAM. The direct map reaches it there, writable for its data, so learning the
  direct map's base gives away the image's data.
- **Timing.** The kernel's half stays mapped while programs run, so a program can find where the
  kernel's pages are by how long touching or prefetching an address takes, as published attacks on
  Windows and Linux do (Hund, Willems and Holz, IEEE S&P 2013; Gruss et al., CCS 2016). Unmapping the
  kernel while programs run, as Linux's page table isolation does, removes most of this, though
  EntryBleed (CVE-2022-4543) still found Linux's slide through what that leaves mapped.
- **Addresses given out.** `systemPoolInfo` does not say where the pool is. The console carries the
  layout in test builds and the slide in a panic; reading it takes `logger:read`
  ([output.md](../services/output.md)).

## Testing

Every suite run boots a randomized layout on each architecture, and the layout line in the console
shows a different one each time. In test builds `layoutSelfTest`, in
[layout.cpp](kernel/layout.cpp), checks during boot that a pointer the image holds to itself was
relocated, that the slide matches where the image runs, and that no two regions share a slot; with
`aslr=0`, that nothing moved. A layout that went wrong mostly fails before any of that can run, with
nothing on the console, since boot has no exception handling until `startup`.

## Elsewhere

| | Image | Other regions | Seed | Relocation |
|---|---|---|---|---|
| This system | about 2^26 places, 2 MB apart; physical fixed | direct map, pool, early devices about 2^17 each, 1 GB apart; self map one of about 256 slots | firmware, processor, counter | static PIE, `DT_RELR`, applied by the kernel at its link address |
| Linux x86-64 | 2 MB apart within 1 GB, 9 bits; physical randomized separately | direct map, vmalloc and vmemmap, 1 GB apart, about 30,000 places each by its Kconfig | RDRAND and RDTSC | `-mcmodel=kernel` with the link's relocations, which a host tool extracts and the decompressor applies |
| Linux arm64 | 2 MB apart over half the vmalloc area, about 2^25 places with 48-bit addresses | linear map not randomized since 2025 | `/chosen/kaslr-seed`, else RNDR | linked position independent, RELA and RELR applied early in boot |
| Windows x64 | no published figure | self map one of 256 slots since Windows 10 1607; pools, system cache and PFN database too | | |
| macOS | 256 places 2 MB apart on x86-64 | physmap slid on arm64 | the boot loader chooses the slide | |

Linux prints `Kernel Offset:` and macOS `Kernel slide:` in a panic, and both take a boot option to
turn it off, as `aslr=0` does here. Sources: Linux's
[arch/x86/Kconfig](https://github.com/torvalds/linux/blob/master/arch/x86/Kconfig),
[arch/x86/mm/kaslr.c](https://github.com/torvalds/linux/blob/master/arch/x86/mm/kaslr.c) and
[arch/arm64/kernel/pi](https://github.com/torvalds/linux/tree/master/arch/arm64/kernel/pi);
Microsoft's [Windows 10 mitigation improvements](https://www.blackhat.com/docs/us-16/materials/us-16-Weston-Windows-10-Mitigation-Improvements.pdf)
(Black Hat 2016); XNU's [pmap.c](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/x86_64/pmap.c).

## Later

- **Physical placement.** The PC loader could load the image at a random 2 MB-aligned address below
  1 GB, which the boot tables' alias of the first gigabyte already reaches, as Linux does.
- **Isolating the kernel's half** from programs while they run would close the timing attacks above
  at the cost of a page table switch on every entry to the kernel.
