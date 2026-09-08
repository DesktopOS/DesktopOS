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
use `--no-undefined`. Consult the runtime source for the exact exported symbols;
counts and symbol sizes depend on the build and upstream libraries.

Constructors run in dependency order before the executable's entry function.
Dependencies must be declared if one object's initialization needs another's state.
The base C++ library has constructors that install its file, log and entropy clients.
Object-local `__dso_handle` values associate registered destructors with their object.

`__dlapi_iterate_phdr` exposes loaded program headers to libunwind, allowing it to
find `PT_GNU_EH_FRAME` across shared objects. Tests exercise exceptions through
mlibc and Cap'n Proto and compare type information across object boundaries.

## Thread-local storage

The Loader assigns each TLS module an offset and supplies its initialization image.
The executable's local-exec block is placed first. x86-64 uses TLS variant II,
below the thread pointer; aarch64 uses variant I, above it. The architecture's TCB
header defines the relationship between the thread pointer and mlibc's control block.

`__rtld_allocateTcb` runs for every new thread, not just startup. Each thread needs
its own initialized TLS blocks and dynamic thread vector. Allocation must avoid
using thread-local state before that thread's control block is installed.

AArch64 commonly uses `TLSDESC`. Since all objects are known at startup, descriptors
bind to the architecture's static resolver. Its special register-preservation
convention is implemented in assembly under `library/base/arch/`.

## Limits

Runtime loading and lookup through `dlopen`, `dlsym`, `dladdr` and `dlclose` are not
implemented by these hooks. Adding runtime loading would require coordination
between the Loader and each process's TLS, initialization and loaded-object state.
It is not just another startup relocation pass.
