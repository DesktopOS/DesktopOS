# Proposal: randomized placement with shared relocated images

Status: proposed. Only phase 1, `-z now`, is built. A process's addresses are the same at every
launch and on every boot.

Give each program and library file a random base when the Loader first places it, and keep that
base in every process that loads the file, as Windows does with its images. Since the base is the
same everywhere, the Loader can relocate a file's writable segments once and map that copy into
every process copy-on-write, as Android shares Chromium's relocated RELRO between its processes.
Only the pages a process binds differently are its own. The kernel randomizes everything else a
process reserves, such as its stacks, heap and `mmap`, separately for each process.

The aim is the lowest cost that buys what randomization is mostly for: an exploit has to learn an
address before it can use one. The design costs less memory and launch time than today's
placement, which randomizes nothing (see [Costs](#costs)). It keeps Windows' weakness: an address
learned in one process holds in every process that loads the same file, until the Loader places
that file again.

## Today

- **Placement is deterministic.** `vmarReserve` without an address takes the lowest hole that fits
  (`RangeAllocator::allocate` in [range_allocator.h](../kernel/include/kernel/range_allocator.h)).
  `loadGraph` in [dynamic.cpp](../services/loader/dynamic.cpp) reserves a program and then its
  libraries that way, so a program's objects, stack and heap land at the same addresses at every
  launch. The Loader is an `ET_EXEC` at its link address
  ([loader.md](loader.md#image-placement-and-relocation)).
- **Read-only segments are shared, and writable ones are copied for each process.** Each object's
  writable segments are a new pageset charged to the process. `placeObject` fills it with the
  file's bytes and `relocateObject` applies every relocation, before the first thread starts. Every
  page holding file content is written, so it is committed at launch. The pages past the file
  content (`.bss`) are produced on first touch.
- **RELRO is whole for the tree and the SDK.** They link every image with `-z now`, so `.got.plt`
  is inside `PT_GNU_RELRO`. Ports with toolchain definitions of their own, such as Chromium's GN
  build, do not, and lld puts their `.got.plt` in the writable segment after it.

### What each process copies

The writable file content is what a process commits for its objects at launch. RELRO is the part
of it no process writes after start-up. These figures were read with `llvm-readelf` from the
aarch64 build at aa38d8be on 2026-10-28, following each program's `DT_NEEDED` closure:

| Program | Objects | Writable file content | RELRO |
|---|---:|---:|---:|
| toybox | 5 | 118 KiB | 89 KiB |
| Vfs | 4 | 115 KiB | 88 KiB |
| curl | 11 | 694 KiB | 635 KiB |
| Terminal | 20 | 453 KiB | 403 KiB |
| Shell | 22 | 469 KiB | 422 KiB |
| TestSuite | 24 | 1065 KiB | 952 KiB |

libbase, libc++ and libbase-cpp, which nearly every program loads, hold 77 KiB of RELRO between
them. The ports' Chromium (`DesktopOS-Ports/out/aarch64/Chromium/Chromium`, built 2026-10-27) is
one object with 11.5 MiB of RELRO, 0.6 MiB of other writable content and 1,079,919 relative
relocations in a 25 MiB `.rela.dyn`. Each Chromium process copies those 12 MiB and applies every
relocation again.

### What placing costs at launch

Measured with `tools/run.py test aarch64 --headless --trace=loader` on the Mac mini (Apple M4,
HVF) at aa38d8be on 2026-10-28. Across the suite's 722 dynamically linked launches,
`relocateObjects` took 937 ms of its own time (1.3 ms a launch) and `placeObjects`, which copies
the writable segments, took 104 ms (0.14 ms). `buildProcess` took about 1.14 s once trace flushes
are taken out (1.6 ms). Durations include time the Loader's thread spent waiting, and the trace does not
separate symbol lookups from relative relocations.

## Design

### Placement in each process

The kernel's automatic placement starts each address space at a random page, its cursor, and takes
the first hole at or above the cursor that fits. If nothing above has room, it wraps to the bottom
of the arena. Everything a process reserves without naming an address then lands somewhere new at
each launch, for no extra time: the first thread's stack, the heap, thread stacks, the module
table, `mmap` and V8's reservations. Using one cursor rather than choosing a new place for each
reservation keeps a process's memory together, so its page tables stay the size they are today.

Automatic placement keeps to the lower half of the arena, below 64 TiB, and goes above it only when
the lower half is full. The upper half is left for reservations at a named address, and is where
images go, so that an object a running process opens later finds its addresses free. The cursor is
one of the pages in [`kUserArenaStart`, 32 TiB), about 33 bits.

### Image bases

When the Loader starts it picks an **image window**: 1 GiB at a random 1 GiB boundary in the upper
half, about 16 bits. The first time the Loader places a file, it gives the file a random
page-aligned offset in the window where the file's span and a guard page fit. That is about 18 bits
for a file of a few megabytes, chosen independently of every other file. A file that doesn't fit
gets a further window.

A file keeps its base in every process that loads it for as long as the Loader keeps the file's
**image entry** (see [Lifetime](#lifetime)). The entry is keyed by the pageset's `objectInfo` ID,
which no other object is ever given, and the file's offset in that pageset, since the boot archive
holds every file in one pageset. A file system hands every opener a duplicate of the same pageset,
its cache ([volume.cpp](filesystem/volume.cpp)). Programs get bases the same way, so every Chromium
process has Chromium at the same address.

- **A new process cannot collide.** The Loader places a program's objects before anything else
  exists in its address space.
- **An object opened later can collide**, if the program reserved those addresses itself. The
  object is then placed wherever there is room and relocated for that process alone, as every
  object is today.
- **One file can't be two objects.** Today an object opened once by soname and again by path
  becomes two objects ([loader.md](loader.md#loading-objects-after-start-up)), and here the second
  would find the first's addresses taken. With file identity, the Loader answers the second open
  with the first object instead.

Spreading files over a window costs page tables. A process's objects are no longer next to each
other, so each needs page-table pages of its own where today's packing shares them. Any scheme in
which a file keeps its address across processes pays this, Windows' included. Packing files into
the window in load order would save only the directory pages for the window's span, which is one
page for 1 GiB, and would let one leaked address reveal every other file. The pages mapping each
program's objects, simulated from the same builds:

| Program | Packed, as today | Spread over 1 GiB | Spread over 4 GiB |
|---|---:|---:|---:|
| toybox | 5 | 9.5 | 11.6 |
| Vfs | 5 | 8.5 | 10.3 |
| curl | 9 | 19.2 | 22.1 |
| Shell | 13 | 33.6 | 37.0 |
| TestSuite | 19 | 41.4 | 44.7 |

That is about one 4 KiB page per object, against the RELRO each process stops copying. The
cursor's separate cluster adds a directory page or two.

### Shared relocated copies

An image entry holds its file's writable segments relocated once, at its base. This **reference
copy** is an anonymous pageset, filled through a scratch mapping when the entry is made, with every
relocation applied as the first graph to place the file bound it. The Loader never maps it writable
again. It maps it into processes as an image mapping (`kVmarImage`), so the kernel refuses a
writable mapping of it while any process shows it ([memory.md](../kernel/memory/memory.md#images)).

A process maps each writable segment from the reference copy read-only and makes it copy-on-write
with `vmarAlloc`, as `placePrivateSegment` in [image.cpp](../services/loader/image.cpp) already
does for a static image's data. The pages past the file content stay demand-zero, and
`PT_GNU_RELRO` is protected read-only afterward, as today. The pages a process never writes stay
shared, and RELRO is all such pages. A page the process writes becomes its own, including a RELRO
page after `mprotect` makes it writable ([protecting the image](loader.md#protecting-the-image)).

Relative relocations depend only on the base, so they are applied once per entry. Other
relocations can differ from one graph to another:

- **Symbols** bind to the first definition in the process's scope. A program can define a name
  that a library also defines or leaves undefined, a bundle can carry its own copy of a system
  library, and an `RTLD_GLOBAL` open adds definitions. libbase leaves 12 names for the program to
  define (the `__dlapi_` hooks, `__rtld_allocateTcb` and `mlibc::tcb_available_flag`), so those
  bind into each program.
- **Thread-local offsets and module indices** depend on the size of the program's own TLS block
  and on the graph's order. The descriptors of an object opened later point at argument memory each
  process reserves.

So for each graph after the first, the Loader still resolves a file's symbol and TLS relocations,
and compares each value with the reference copy's. A page holding any value that differs is
private to the process: a copy of the reference page with the process's values, charged to the
process. Every other page is the reference copy's. Since references to other objects' symbols
mostly live in the global offset table, this is expected to be a few pages for each object, which
phase 4 measures.

### The graph cache

A program's graph decides its bindings. The same program file, with the same files for its
libraries at the same bases, binds the same way every time. So for each graph it has built, keyed by
the graph's image entries in order, the Loader keeps the pages that differ from each reference copy
and the TLS layout, for as long as those entries last. The pages are shared pagesets, mapped
copy-on-write like the reference copies.
A launch of a graph the Loader has seen resolves no symbol and copies nothing. It maps the objects,
builds the stack and the module table, and starts the thread. Every Chromium process after the
first launches this way, as does each run of a toybox command after the first.

Objects opened after start-up aren't cached. A process's differing pages for them are its own.

### Lifetime

- **Files that can change**, anywhere but `/Desktop` and the boot archive: the entry goes when the
  last process using the file is reaped, along with that process's mappings. While a process maps
  the file as an image, nothing can write the file ([code files](loader.md#code-files)), so the
  pageset ID names the same contents for exactly the entry's life. Keeping the entry longer would
  give a rewritten file a stale relocated copy under the same ID. The Loader holds nothing that
  keeps a file busy, so the file is writable again a moment after its last process ends, as today.
- **Sealed files**, in `/Desktop` and the boot archive: the entry stays after its last process
  ends, so a command run again and again skips relocation. The Loader drops unused entries when the
  kernel reports memory pressure, and their window ranges become free. A file placed again gets a
  new base.
- **Charges.** The reference copy and a graph's pages are charged with `pagesetCharge` to the first
  process that maps them, as writable segments are today. When that process ends, the kernel moves
  the charge to the oldest process still mapping them. A kept entry that nothing maps is
  unattributed until the next launch maps it
  ([pageset charges](../kernel/memory/memory.md#pageset-charges)). A process pays for its own
  private pages.

### What stays the same

Fault reports give offsets from each object's base ([locating a fault](loader.md#locating-a-fault)),
so `tools/faults.py` reads them as before. A process launched for a debugger still maps code
copy-on-write. An object still has one reservation, labeled and handed to the process on the image
channel.

### Kernel changes

- Automatic placement from a random cursor per address space, within the lower half.
- **Mapping ahead in copy-on-write spans.** A read fault in a pageset span maps up to 16 following
  pages (`Vmar::mapAhead` in [vmar.cpp](../kernel/memory/vmar.cpp)), but a copy-on-write span maps
  only the faulting page, since past the first write it mixes copies and pageset pages. It is safe
  to map ahead the following pages read-only where there is no entry at all, neither present nor
  compressed. Without this, each process would take a fault for each shared page it reads, where its
  private pageset now maps sixteen pages per fault.
- **A boot option to place deterministically**, for reproducing a failure that depends on the layout:
  `aslr=off` on the [boot command line](commandline.md) would fix the cursor and the window and
  take offsets in order.

### Build changes

- **`-z now` for every object**, done for the tree and the SDK in
  [link-and-split.py](../tools/link-and-split.py). `.got.plt` then lies inside `PT_GNU_RELRO`, so it
  is read-only once the program starts and shared with the rest of the reference copy. The Loader
  already binds eagerly, so nothing else changes. Ports that call clang themselves, such as
  Chromium's GN build, would get it from the desktopos driver defaulting to it, which waits for the
  next toolchain change, since editing a toolchain patch rebuilds most of LLVM.
- **`-z pack-relative-relocs`**, optionally, with `DT_RELR` support in the Loader. A relative
  relocation then takes about a bit rather than 24 bytes, so Chromium's 25 MiB of relocation entries
  would shrink to a small fraction. With reference copies, relative relocations are applied once per
  entry, so this would speed the first launch and shrink files rather than speed every launch.

## Costs

These are estimates against today, for a launch whose files already have entries.

- **Memory.** A process stops committing its objects' writable file content, apart from the pages
  it binds differently and the pages it writes. It pays about one page-table page per object. For
  toybox that is about 89 KiB of RELRO saved against 18 KiB of page tables. For the Shell it is
  422 KiB against 82 KiB, and for each Chromium process after the first, 11.5 MiB. How much of the
  rest of `.data` stays shared depends on what each program writes, and needs measuring.
- **Launch time.** The first launch of a graph resolves symbols as today, but copies nothing and
  applies no relative relocation for files that already have entries. A launch of a graph seen
  before does neither. The 1.4 ms of `relocateObjects` and `placeObjects` measured above is what a
  repeated launch saves at most. How much the first launch of a graph saves depends on how symbol
  lookups and relative relocations divide that time, which phase 3 should measure first.
- **Making an entry** costs one relocation of the file, as a launch does today. For a sealed file
  that happens once per boot, or again after memory pressure drops the entry.

## Security

- **Without a leak**, an exploit must guess the window (about 16 bits) and the file's offset in it
  (about 18 bits).
- **With one leaked address** from any process, an exploit knows that file's base in every process
  holding it, and the window. Every other file still has about 18 bits. Windows places DLLs close
  together in the order they are first loaded, from a bias chosen at boot, so one DLL's address
  there narrows down the others.
- **A process's own memory**, its stacks, heap and `mmap`, is placed independently in each process,
  with about 33 bits.
- **Restarting doesn't move shared files.** A service a failed guess crashes is started again with
  the same files at the same bases while anything else holds them, as on Windows. Only its own
  memory moves.
- **Not randomized**: the kernel, and the Loader, an `ET_EXEC` the kernel places at its link
  address. mlibc's static startup finds a position-independent image's bias only through
  `PT_PHDR`, which lld omits for a static PIE.
- **Entropy at boot.** The window and the boot archive's files are chosen before any driver runs,
  from what the kernel's generator was seeded with at boot ([random.md](../kernel/random.md)).
  Every target listed there has a boot source, though a source can fail. A Loader whose read finds
  the generator unseeded should log that the layout is predictable rather than carry on silently.

## Alternatives considered

- **A base per process, as Linux does.** The Loader already relocates every object for every
  process, so a random base per process would cost nothing beyond today, and a leak would stay
  within one process. But nothing relocated could ever be shared, which gives up every saving
  above. A launch could ask for this at that cost, for a process worth isolating. That isn't
  proposed until something needs it.
- **Relocating privately, then sharing the pages that match**, as Android's
  `ANDROID_DLEXT_USE_RELRO` does. Binding doesn't change, but every launch pays the full relocation
  the graph cache removes.
- **Relocating at page-in in the kernel**, as Windows does for images. Nothing is built up front,
  and relocated pages can be dropped and rebuilt. But the kernel would have to parse relocations
  and bind symbols, whereas a reference copy is anonymous memory the reclaim sweep can already
  compress.
- **One slide for every system library, prelinked at build time**, as macOS's shared cache does.
  Binding is done at build time and the page tables can be shared. But it is one secret per boot for
  every library, the build fixes interposition, and it needs a prelinker of our own. Since `/Desktop`
  is sealed, it stays possible later.

## Later

- **Shared page tables for images.** Every process maps a file's code at the same address, so the
  last-level tables could be shared between address spaces, as macOS nests its shared region's.
  That would remove both the page-table cost per object and the first-touch faults on code.
- **libbase's hooks** could be reached through the module table rather than bound from the program.
  libbase's relocated pages would then be the same in every program.
- **Library TLS offsets independent of the program**, by reserving room for the program's own block
  ahead of the libraries'.
- **A randomized Loader**, once its static startup can find its own bias.

## Phases

Each phase is testable with `tools/run.py test aarch64 --headless`, and phase 2 on x86_64 as well.

1. **`-z now`.** Check that `.got.plt` falls inside `PT_GNU_RELRO` in the system's objects, the
   SDK fixtures and a port, and that the suite passes.
2. **Placement in each process**: the kernel's cursor, mapping ahead in copy-on-write spans, and
   `aslr=off`. A test starts two children and checks that their stacks and heaps differ, and that
   none of their automatic reservations is in the upper half.
3. **Image entries and bases**, still relocated for each process. This phase delivers the
   randomization. Tests check that a library has the same base in two processes, and that an object
   whose addresses a program reserved first is placed elsewhere and works. Split the time
   `relocateObjects` takes between symbol lookups and relative relocations.
4. **Reference copies and private differing pages.** Tests: a fixture program defining a name that a
   fixture library binds to sees its own definition, while another program sees the library's. A
   RELRO page one process makes writable and writes is unchanged in another. The existing TLS
   fixtures run in programs with and without TLS of their own. Measure each process's private pages
   before and after.
5. **The graph cache.** Measure launches with `--trace=loader` against phase 4.
