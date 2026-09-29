# Loading programs and shared libraries

The kernel starts the statically linked Loader from the boot archive. The Loader
then constructs other processes, resolves their libraries and starts their first
thread. The kernel bootstrap loader does not perform user-space dynamic linking.

The boot archive supplies services needed to mount the system volume. After the
installed catalog is available, applications and services are resolved through the
namespace under `/Desktop/Apps` and `/Desktop/Services`, with shared libraries in
`/Desktop/Libraries`. Archive and namespace sources both provide pagesets and file
windows to the same image-placement code.

## Image placement and relocation

[image.cpp](../services/loader/image.cpp) validates ELF images and places loadable
segments. Read-only segments share source pages; writable segments use private
backing or copy-on-write mappings. The Loader builds a System V entry stack with
arguments, environment and auxiliary entries, including bootstrap handles.

[dynamic.cpp](../services/loader/dynamic.cpp) reads `PT_DYNAMIC`, resolves the
`DT_NEEDED` graph and applies relocations before the process starts. Relocations
are patched through writable staging mappings in the Loader. Binding is eager;
there is no `PT_INTERP` interpreter in the child. `PT_GNU_RELRO` ranges are protected
read-only after relocation and before the first thread starts.

Architecture-specific relocation constants and TLS layout are in
`services/loader/arch/<arch>/machine.h`. Supported classes include relative,
absolute, global-data, jump-slot, copy, TLS module/offset, thread-pointer offset
and TLS descriptor relocations. Do not infer the supported set from a particular
binary's relocation counts.

A copy relocation reserves executable storage for data defined by a library.
References throughout the graph bind to that storage; the initializer is found
outside the executable. This matters for shared globals, vtables and RTTI.
Preserve default type visibility across objects so exception matching can use the
same type information. See [README.md](README.md) for library visibility rules.

## Runtime support inside the process

[library/base/mlibc/dynamic.cpp](base/mlibc/dynamic.cpp) supplies the mlibc loader
hooks needed after entry: the entry stack, TLS, program-header iteration and runtime
initialization. It is linked into dynamic executables rather than `libbase.so`.
The static Loader instead uses mlibc's static startup path.

`libbase.so` intentionally leaves these hooks unresolved. Other shared-library links
use `--no-undefined`, except Python's extension modules, which bind to the interpreter
that opens them -- see [ports/python/README.md](../ports/python/README.md). Consult the
runtime source for the exact exported symbols; counts and symbol sizes depend on the
build and upstream libraries.

Constructors run in dependency order before the executable's entry function.
Dependencies must be declared if one object's initialization needs another's state.
The base C++ library has constructors that install its file and log clients.
Object-local `__dso_handle` values associate registered destructors with their object.

`__dlapi_iterate_phdr` exposes loaded program headers to libunwind, allowing it to
find `PT_GNU_EH_FRAME` across shared objects. Tests exercise exceptions through
mlibc and Cap'n Proto and compare type information across object boundaries.

## Loading objects after start-up

`dlopen`, `dlsym`, `dladdr`, `dlclose` and `dlerror` are supported. Work that needs
authority over another process is done by the Loader; everything else stays in the
process.

[library/base-cpp/objects.cpp](base-cpp/objects.cpp) keeps the process's record of its
loaded objects, seeded from the module table and extended by each open. Symbol lookup,
`dladdr` and `dl_iterate_phdr` read that record and the objects' dynamic sections, so
they send no messages. The `__dlapi_` hooks in
[library/base/mlibc/dynamic.cpp](base/mlibc/dynamic.cpp) forward to it.

`Loader.openObject` places and binds a named object and its `DT_NEEDED` closure in the
address space of the process that opened the connection. A Loader connection belongs to
one session, so a caller cannot name another process. The Loader keeps each process's
object graph and its library directory mapping for the life of the process, since later
objects are bound against those symbol tables. Library directories are mapped once and
shared between processes, since `/Desktop` is read-only and sealed; this also skips the
directory walk on later launches from the same install. On 2026-09-09,
`tools/run.py test aarch64 --headless` reported a median launch of 87.1 ms without this
sharing and 76.9 ms with it, over the suite's ten-run benchmark under QEMU TCG.

The Loader cannot call into the target process, so `openObject`'s reply lists each new
object's `DT_INIT_ARRAY`, and the process runs them, dependencies first, before `dlopen`
returns.

A name containing a slash is a path rather than a soname. The Loader walks the
namespace to it and maps that file instead of looking in the library directory, keeping
the mapping for the life of the process. The object's dependencies are still sonames
resolved from the library directory. This lets programs that locate their own objects,
such as CPython's importer, open them.

Objects are identified by the name they were requested under; files are not compared.
Opening the same soname, or the same path, again answers with the object already placed.
The same file opened once by soname and once by path becomes two objects, placed twice
with separate data. Refer to each file consistently to avoid this.

`RTLD_GLOBAL` and `RTLD_LOCAL` are honored: a locally opened object is visible through
its own handle and its dependencies, but not through `RTLD_DEFAULT`. An object binds
against the global scope and then its own dependencies, including any an earlier local
open already placed. Opening
it again with `RTLD_GLOBAL` promotes it. `RTLD_NOLOAD` succeeds only for an object that
is already loaded. `RTLD_LAZY` and `RTLD_NOW` are accepted and ignored, since binding is
eager. `dlvsym` always fails, since no object here is versioned.

### Limitations

An object with `PT_TLS` is refused with `kNoCall`. Every thread-local offset the Loader
assigns falls in a block each thread allocated at creation, and there is no way to give
a running process's threads another one. Supporting it would need dynamic thread
vectors, lazily allocated per-thread blocks, and a non-static `TLSDESC` resolver.

`dlclose` releases a reference but unloads nothing; the object stays mapped and its
handle stays usable for the life of the process. Unloading would require running the
object's `DT_FINI_ARRAY` and the `__cxa_atexit` registrations against its
`__dso_handle`, and ensuring nothing outside it still points into it, including frame
descriptions cached by the unwinder. Closing a handle more times than it was opened
fails.

No instruction-cache maintenance is done when placing executable pages, on either
architecture, whether before a process starts or while it runs. A stale line would be
most likely in a running process. None has been observed under QEMU or HVF.

## Locating a fault

The Loader labels each object's reservation, at start-up and on `dlopen` alike, with
the object's name (its soname, or the name it was requested by) and its load bias, through
`vmarLabel` in [vmar.h](../common-include/base/system/vmar.h). Memory that holds data is
labelled too, with its own start as the base:

- `stack`: the first thread's stack, which the Loader builds.
- `thread-stacks`: every later thread's stack, including its guard pages, allocated from a
  reservation of their own by [memory.cpp](base/memory.cpp) rather than from the heap.
- `heap`: the reservation the C library allocates from, `mmap` included.

When a process takes a page fault or another exception that ends it, the kernel looks up
the reservation holding the program counter and appends where it is to the report. A page
fault's report does the same for the fault address:

```
Page fault in process 12 (vkpresent) at (nullptr) outside any reservation (rip 0x100012e33d4 in libvulkan_radeon.so+0xcca3d4, not present read user)
Page fault in process 30 (Compositor) at 0x11000200ff8 in thread-stacks+0x200ff8 (rip 0x40a000 in Compositor+0x40a000, protection write user)
```

For an object, the offset is the program counter minus the load bias, so it is the
address to read the object's debug file at, for an executable at its link address as much
as for a library. A fault address in `stack` or `thread-stacks` that is a protection fault
is usually a stack overflow into a guard page; a program counter in any of the three is
executing data. A reservation nothing labelled is given as its range
(`in reservation <start>-<limit>`), and an address in no reservation as
`outside any reservation`: a null or wild pointer, or for a program counter, a jump to a
bad address. The Loader itself is placed by the kernel rather than into a reservation,
so its own faults say the latter.

[tools/faults.py](../tools/faults.py) reads a captured log and resolves each fault to a
function and source line, looking for `<object>.dbg` anywhere under the build directory
beside the log. It skips the faults the test suite causes on purpose unless given `--all`,
and `--self-test` checks its patterns against a sample of each report form:

```sh
tools/faults.py build-x86_64/run.log
```

The suite's `faults in labelled memory` test starts two children that fault: one calls a
function in the [test plugin](../apps/testsuite/plugin.cpp) that faults, and one overflows
a thread's stack into its guard page. Every headless run therefore leaves a report in an
opened object and one in `thread-stacks` for `faults.py --all` to show.

## Thread-local storage

The Loader assigns each TLS module an offset and supplies its initialization image.
The executable's local-exec block is placed first. x86-64 uses TLS variant II,
below the thread pointer; aarch64 uses variant I, above it. The architecture's TCB
header defines the relationship between the thread pointer and mlibc's control block.

`__rtld_allocateTcb` runs for every new thread, not just startup. Each thread needs
its own initialized TLS blocks and dynamic thread vector. Allocation must avoid
using thread-local state before that thread's control block is installed.

AArch64 commonly uses `TLSDESC`. Every object with thread-local storage is known at
startup, so descriptors bind to the architecture's static resolver, whose special
register-preservation convention is implemented in assembly under `library/base/arch/`.
That is also why an object opened later may not have a `PT_TLS`: there is no resolver
for a block that is not in the initial set.
