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
The base C++ library has constructors that install its file, log and entropy clients.
Object-local `__dso_handle` values associate registered destructors with their object.

`__dlapi_iterate_phdr` exposes loaded program headers to libunwind, allowing it to
find `PT_GNU_EH_FRAME` across shared objects. Tests exercise exceptions through
mlibc and Cap'n Proto and compare type information across object boundaries.

## Loading objects after start-up

`dlopen`, `dlsym`, `dladdr`, `dlclose` and `dlerror` work. The split between the
process and the Loader follows what needs another process's authority.

[library/base-cpp/objects.cpp](base-cpp/objects.cpp) holds the process's own record of
the objects it is made of, seeded from the module table and grown by each open. Symbol
lookup, `dladdr` and `dl_iterate_phdr` read that record and the objects' own dynamic
sections, so they send no message. The `__dlapi_` hooks in
[library/base/mlibc/dynamic.cpp](base/mlibc/dynamic.cpp) are forwarders to it.

`Loader.openObject` places and binds a named object and whatever its `DT_NEEDED`
entries reach, in the address space of the process the connection was opened from. A
Loader connection belongs to one session, so a caller cannot name another process. The
Loader keeps each process's object graph and the mapping of the library directory it
came from for the lifetime of that process; without both there would be no symbol
tables to bind a later object against. Library directories are mapped once and shared
between processes, `/Desktop` being read-only and sealed -- which also removes the
directory walk from every launch after the first out of an install. On 2026-09-09,
`tools/run.py test aarch64 --headless` reported a median launch of 87.1 ms before that
sharing and 76.9 ms after, over the suite's ten-run benchmark under QEMU's interpreter.

The Loader cannot call into the process it placed an object in, so `openObject`'s reply
names each new object's `DT_INIT_ARRAY` and the process runs them, dependencies first,
before `dlopen` returns.

A name with a slash in it is a path rather than a soname. The Loader walks the
namespace to it and maps that one file instead of answering out of the library
directory, keeping the mapping for the life of the process as it keeps the program's
own. Everything the object needs is still a soname and still comes from the library
directory. This is what lets a program that finds its own objects -- CPython's
importer, for one -- open what it found.

A name is an identity here: the graph is keyed by the name each object was asked for,
and nothing compares files. The same file opened once by soname and once by path is
therefore two objects, placed twice, with separate data. Naming one file consistently
one way is what avoids that.

`RTLD_GLOBAL` and `RTLD_LOCAL` are honoured on both sides: an object opened locally
answers lookups through its own handle and through the objects loaded with it, and not
`RTLD_DEFAULT`. Opening the same object again with `RTLD_GLOBAL` promotes it.
`RTLD_NOLOAD` answers only for an object already loaded. `RTLD_LAZY` and `RTLD_NOW` are
both accepted and neither has an effect, binding being eager. `dlvsym` answers nothing:
nothing here builds a versioned object.

### What runtime loading does not do

An object with a `PT_TLS` is refused, with `kNoCall`. Every thread-local offset the
Loader assigns is into a block each thread allocated when it was created, and there is
no way to reach the threads of a running process to give them another one. Supporting
it means dynamic thread vectors, a lazily allocated block per thread, and a `TLSDESC`
resolver that is not the static one.

`dlclose` gives back a reference and unloads nothing. The object stays mapped and its
handle stays usable for the life of the process. Unloading would have to run the object's
`DT_FINI_ARRAY`, run the `__cxa_atexit` registrations made against its `__dso_handle`,
and establish that nothing outside it still holds a pointer into it -- including frame
descriptions an unwinder has cached. Closing a handle more often than it was opened
fails.

Placing executable pages in a process that is already running does no instruction-cache
maintenance, on either architecture. The same is true of the pages placed before a
process starts, so this is not new, but a running process is where a stale line would
first be observable. It has not been seen under QEMU or HVF.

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
