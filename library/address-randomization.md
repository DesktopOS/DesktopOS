# Address randomization

An exploit has to learn an address before it can use one. Two kinds of placement make that hard:

- **Each program and library file** has a random base, chosen the first time the Loader places it
  and kept in every process that loads the file, as Windows does with its images. Because the base
  is the same everywhere, the Loader relocates a file's writable segments once and every process
  maps that copy copy-on-write, as Android shares Chromium's relocated RELRO between its processes.
  A process has pages of its own only where it binds a value differently.
- **Everything else a process reserves**, such as its stacks, heap and `mmap`, the kernel places
  from a random point chosen separately for each process.

The aim is the lowest cost that gives most of what randomization is for. Sharing makes launching
cheaper in memory and time than relocating for each process (see [Costs](#costs)). It keeps
Windows' weakness: an address learned in one process holds in every process that loads the same
file, until the Loader places that file again.

The boot option `aslr=0` places everything the same way at every launch and on every boot, for
reproducing a failure that depends on the layout ([commandline.md](commandline.md)).

## Placement in each process

The kernel's automatic placement, for every `vmarReserve` that names no address, starts each address
space at a random page, its cursor, and takes the first hole at or above the cursor that fits; then
the lowest hole below it; then anything ([vmar.h](../common-include/base/system/vmar.h)). The cursor
is a page in the lower half of the arena below `kUserImageStart` (64 TiB), so at least half of that
part lies above it: one of about 2^33 pages. One cursor rather than a random choice per reservation
keeps a process's memory together, so it needs no more page tables than packed placement would.

Automatic placement keeps below `kUserImageStart` while there is room there. The half above is left
to reservations made at a named address, where the Loader places programs and libraries, so an
object a running process opens later finds its file's addresses free.

The Loader itself is an `ET_EXEC` the kernel places at its link address, and is not randomized:
mlibc's static startup finds a position-independent image's bias only through `PT_PHDR`, which lld
omits for a static PIE. Nor is the kernel.

## Image bases

`ImageRegistry` in [images.h](../services/loader/images.h) gives each file a base:

- **Windows.** The first window is a gigabyte at a random gigabyte boundary in the image half, one of
  about 2^16. A file that fits in no window gets a further one, at least its own size.
- **Offsets.** Each file gets a random page in a window where its span fits with a guard page on
  either side, chosen independently of every other file: about 2^18 places for a file of a few
  megabytes. Packing files in load order, as Windows does, would let one address give away the
  rest.
- **Identity.** A file is its pageset's `objectInfo` ID, which no other object is ever given, and
  its offset in that pageset, since the boot archive holds every file in one pageset. A file system
  hands every opener a duplicate of the same pageset, its cache ([volume.cpp](filesystem/volume.cpp)).
- **Randomness** comes from the kernel's generator without waiting. Every target
  [random.md](../kernel/random.md) lists seeds it at boot, though a source can fail; a Loader that
  finds it unseeded logs that the layout is predictable and uses the clock.

A file keeps its base for as long as the Loader keeps its image:

- **Files that can change**, anywhere but `/Desktop` and the boot archive: the image goes when the
  last process using the file is reaped, with that process's mappings. While a process shows the
  file as an image nothing can write it ([code files](loader.md#code-files)), so the pageset ID names
  the same contents for exactly the image's life, and the Loader holds nothing that keeps a file
  busy after its last process.
- **Sealed files**, in `/Desktop` and the boot archive: the image stays after its last process
  ends. The Loader lets go of the unused ones when the kernel reports memory pressure; a file placed
  again gets a new base.

A new process's objects are placed before anything else in its address space, so only an object
opened later can find its file's addresses taken: by a reservation the program made itself, or by the
same file opened as a second object, as one opened once by soname and once by path is. That object
is placed wherever the kernel finds room and relocated for that process alone.

Fault reports give offsets from each object's base ([locating a fault](loader.md#locating-a-fault)),
so `tools/faults.py` reads them whatever the layout.

## Shared relocated copies

An image holds its file's writable segments relocated once, at its base: its **reference copy**
(`Image::segments`), built by the first process to place the file there. Only the pages holding file
content are in it; the rest of each segment is zero-filled memory each process has to itself. The
Loader never writes the copy again, keeps a read-only view of it, and maps it into processes as an
image (`kVmarImage`), so the kernel refuses a writable mapping of it while any process shows it
([memory.md](../kernel/memory/memory.md#images)).

A process maps each writable segment's file pages read-only from the reference copy, makes the
whole segment copy-on-write with `vmarAlloc`, and protects `PT_GNU_RELRO` read-only. Pages it never
writes, RELRO above all, stay shared. One it writes becomes its own, including a RELRO page after
`mprotect` makes it writable ([protecting the image](loader.md#protecting-the-image)). A read fault in
a copy-on-write span maps the following pages that have no entry yet, read-only, as one in a
pageset span does ([compression.md](../kernel/memory/compression.md)).

Relative relocations depend only on the base, so a later process skips them. The rest can differ
between graphs, and it resolves them as the first did, comparing each value with the reference
copy's (`Placement::store` in [dynamic.cpp](../services/loader/dynamic.cpp)). A page holding any
value it binds differently is its own from the start: a copy of the reference page with its values,
charged to it. What makes a value differ:

- **A symbol bound elsewhere.** A name binds to the first definition in the process's scope, so a
  program can define one a library also defines or leaves undefined, a bundle can carry its own copy
  of a system library, and an `RTLD_GLOBAL` open adds definitions. libbase leaves 12 names for the
  program to define (the `__dlapi_` hooks, `__rtld_allocateTcb` and `mlibc::tcb_available_flag`), so
  every program after the first that places libbase has libbase's pages holding those to itself.
- **Thread-local offsets and module indices**, which depend on the program's own TLS block and on
  the graph's order. The descriptors of an object opened later point at argument memory each
  process reserves.

The reference copy is charged to the first process that maps it, and moves as any pageset's charge
does when that process ends ([pageset charges](../kernel/memory/memory.md#pageset-charges)). A
placement that fails before completing a reference copy leaves it to the next.

## The graph cache

A program's graph decides its bindings: the same files at the same bases, in the same order, bind
the same way every time. So the Loader keeps, for each startup graph it has built, keyed by its
images in order, the pages that differ from each reference copy (`Graph` in
[images.h](../services/loader/images.h)). A launch of a graph the Loader has seen resolves no symbol
and copies nothing: it maps the reference copies and those pages, both copy-on-write, builds the
stack and the module table, and starts the thread. A graph is kept while a process holds it, and
after for one made of sealed files only, until memory pressure.

Objects opened after start-up are not cached. Their differing pages are their process's own.

## Costs

Measured with the suite's own figures on the Mac mini (Apple M4, HVF), aarch64 test builds, on
2026-10-28.

**Memory.** At the placement test of `tools/run.py test aarch64 --headless --tests placement`, a
temporary sum over `processList` found the 23 processes then running owning 16,434 pages when each
relocated its own copies and 15,285 sharing reference copies, about 4.5 MiB less, with 1,104 more pages
free. Each process saves its objects' RELRO and the data it does not write, less the pages it binds
differently. A larger program saves more: the ports' Chromium has 11.5 MiB of RELRO, 0.6 MiB of
other writable content and 1,079,919 relative relocations, each of which every Chromium process
after the first no longer copies or applies.

**Launch time.** The launch benchmark in `tools/run.py test aarch64 --headless`, ten launches of
Hello after one discarded, reported a median of 1,128 to 1,147 µs in the runs before the graph cache
and 843 µs with it, about a quarter less. Over the whole suite with
`--trace=loader`, the Loader's work in `loadGraph`, less trace flushes, was 862 ms across 723
launches before any of this, 888 ms across 719 with reference copies but no graph cache, and 355 ms
across 713 with it, when only 125 graphs were relocated at all. Reference copies alone cost about
what they save in time: skipping relative relocations and copies is offset by mapping each segment
in runs. The time spans include waiting, and the trace does not split symbol lookups from the rest.

**Page tables.** A process's objects are no longer next to each other, so each needs page-table
pages of its own where packed placement shares them. Any scheme in which a file keeps its address
across processes pays this. Simulated from the aarch64 build's objects, counting only the pages
mapping each program's objects:

| Program | Packed | Spread over 1 GiB | Spread over 4 GiB |
|---|---:|---:|---:|
| toybox | 5 | 9.5 | 11.6 |
| Vfs | 5 | 8.5 | 10.3 |
| curl | 9 | 19.2 | 22.1 |
| Shell | 13 | 33.6 | 37.0 |
| TestSuite | 19 | 41.4 | 44.7 |

That is about one 4 KiB page per object, against RELRO of 89 KiB for toybox and 422 KiB for the
Shell. The memory figures above already include it.

## Security

- **Without a leak**, an exploit must guess the window (about 16 bits) and the file's offset in it
  (about 18 bits).
- **With one leaked address** from any process, it knows that file's base in every process holding
  it, and the window. Every other file still has about 18 bits.
- **A process's own memory** is placed independently in each process.
- **Restarting does not move shared files.** A service a failed guess crashes is started again with
  the same files at the same bases while anything else holds them, as on Windows. Only its own
  memory moves.
- **Full RELRO.** The tree and the SDK link every image with `-z now`
  ([link-and-split.py](../tools/link-and-split.py)), so `.got.plt` is in `PT_GNU_RELRO` and read-only
  once the program starts.

## Testing

`usePlacement` in [placement.cpp](../apps/testsuite/placement.cpp) checks that two children's
stacks differ (or match, with `aslr=0`) and stay below the image half; that the program and its
libraries are at the same addresses in both and in the suite, in the image half; that an object whose
addresses a child holds is placed elsewhere and works; that a program defining a name the test
plugin refers to (TestSuite, through `program_exports` in [meson.build](../meson.build)) shares the
plugin's relocated copy while AccessProbe, which defines none, gets the page holding the reference to
itself; and that a child writing its RELRO leaves the suite's alone. Every launch of a program
after the first exercises the differing pages, through libbase's hooks, and every repeated launch the
graph cache. `rangeAllocatorSelfTest` in [range_test.cpp](../kernel/memory/range_test.cpp) checks the
kernel's bounded search against a walk of the holes.

## Limitations

- **Ports with toolchain definitions of their own**, such as Chromium's GN build, call clang directly
  and are not linked with `-z now`. The desktopos driver could default to it, which waits for the
  next toolchain change, since editing a toolchain patch rebuilds most of LLVM.
- **The first launch of a graph** still resolves every symbol, as each launch used to.
- **The Loader and the kernel** are not randomized.

## Later

- **Shared page tables for images.** Every process maps a file's code at the same address, so the
  last-level tables could be shared between address spaces, as macOS nests its shared region's,
  removing the page-table cost per object and the first-touch faults on code.
- **libbase's hooks** could be reached through the module table rather than bound from the program,
  making libbase's relocated pages the same in every program.
- **Library TLS offsets independent of the program**, by reserving room for the program's own block
  ahead of the libraries'.
- **`-z pack-relative-relocs`**, with `DT_RELR` support in the Loader. Chromium's 25 MiB of relocation
  entries would shrink to a small fraction; relative relocations now run once per image, so this
  would speed the first launch and shrink files.

## Alternatives not taken

- **A base per process, as Linux does**, keeps a leak within one process at the cost of relocating
  every object for every process and sharing nothing relocated. A launch could ask for it, for a
  process worth isolating, if something needs it.
- **Relocating privately and then sharing the pages that match**, as Android's
  `ANDROID_DLEXT_USE_RELRO` does, pays the full relocation at every launch.
- **Relocating at page-in in the kernel**, as Windows does, needs the kernel to parse relocations and
  bind symbols; a reference copy is anonymous memory the reclaim sweep can already compress.
- **One slide for every system library, prelinked at build time**, as macOS's shared cache, is one
  secret per boot for every library and needs a prelinker. Since `/Desktop` is sealed, it stays
  possible.
