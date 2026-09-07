# The user space libraries

Everything under `library/` is something a program links. This says what each one is, what decides
which of them a thing belongs in, and the two traps that are easy to fall into when adding one.

## The objects

```
             libwindow.so      libfilesystem.so        libvirtio.so
                   \                  /                     |
                    \                /                  libpci.so
                     libbase-cpp.so                         |
                            |                               |
       libfont.so ----- libc++.so --------------------------+
              |             |                               |
              +-------- libbase.so <-------------------------
```

| | bytes | exports | undefined | NEEDED |
|---|---|---|---|---|
| `libbase.so` | 2073600 | 2454 | 13 | — |
| `libc++.so` | 729920 | 1337 | 135 | `libbase.so` |
| `libbase-cpp.so` | 832576 | 963 | 127 | `libc++.so`, `libbase.so` |
| `libfilesystem.so` | 186672 | 91 | 98 | `libbase-cpp.so`, `libc++.so`, `libbase.so` |
| `libwindow.so` | 51632 | 34 | 57 | `libbase-cpp.so`, `libc++.so`, `libbase.so` |
| `libfont.so` | 582224 | 162 | 49 | `libc++.so`, `libbase.so` |
| `libvirtio.so` | 13624 | 49 | 7 | `libpci.so`, `libc++.so`, `libbase.so` |
| `libpci.so` | 2840 | 4 | 1 | `libc++.so`, `libbase.so` |

`libbase.so`'s thirteen undefined symbols are not a library it forgot; they are the loader's
contract, and `library/loader.md` writes them down. It is the one object linked without
`--no-undefined`. Every other link here passes it, which is what makes this diagram a claim the
build checks rather than a picture.

`library/compiler-rt` is not in the diagram. It is the compiler's own builtins, linked into each
image without `--whole-archive` so a link takes the handful of members it refers to, and it is built
against the compiler's freestanding headers rather than against a C library at all.

`library/cxxabi` is not either: libc++abi and libunwind are inside `libbase.so` rather than beside
libc++, because mlibc is compiled `-fexceptions` and so refers to `__gxx_personality_v0`. Had those
come from a library above it, the C library would have depended on the C++ library, which depends on
the C library for `malloc`. See that file.

`library/base-rpc` and `library/capnp` are not either. They are archives inside `libbase-cpp.so`,
and are separate directories because the sources of one are ours and of the other upstream's, not
because the two are separable at run time. The archives survive for the Loader alone: it is what the
kernel starts and what relocates everything else, so it cannot reach a shared object without first
being able to load one.

## Which library a thing belongs in

**`library/base` — libbase.** The C library, the system calls as user mode makes them, and the
process entry point. It exports a C ABI, so a language that is not C++ can reach the system through
it. mlibc, mimalloc, libc++abi and libunwind are archived into it.

**`library/base-cpp` — libbase-cpp.** The C++ half of the same layer: the coroutine executor, the
wrappers whose interface is a C++ one rather than a call the kernel provides, the RPC layer and the
encoding under it -- and the clients that make the C library work. libbase declares a table for
files, one for logging and one for entropy and can fill none of them, because filling one means a
Cap'n Proto client on an executor and both are above the C library. So the descriptor table, the
namespace walk it is built on, the Logger client and the entropy client are here.

The statistics client is here for the same reason rather than in a library of its own: a program
asking what the machine is doing wants it synchronously, from ordinary straight-line code, and the C
library will want it too -- `statfs`, `sysinfo` and `sysconf(_SC_NPROCESSORS_ONLN)` all end here. A
shared object of its own would mean a soname, an entry in the system libraries, and a NEEDED in
every small utility, to carry a few hundred lines.

The two share the `<base/...>` header prefix and the `desktop::base` namespace, so which of them
carries a given function is a build question rather than something a caller spells differently.

**Everything else** is a domain: windows, file systems, PCI, virtio. One directory under `library/`,
one prefix directory of the same name under `user-include/`, one shared object.

The rule for a new one is what the existing ones answer to. Two programs wanting the same code is
not enough -- `services/loader/manifest.cpp` is compiled into three programs and stays a file,
because what it is is one program's parser that two others read the same JSON with. What makes a
library is a boundary somebody outside is written against: a header that says what you may do and a
body that is nobody else's business.

`libfont.so` is the shortest link here and reaches neither `libbase-cpp.so` nor an interface: a face
is FreeType over a table and a vector, so it wants libc++ for the containers and libbase for
`malloc`, `open` and `mmap`, and nothing else. Its 162 exports are its own two dozen and the API
FreeType annotates `FT_EXPORT`; the rest of upstream is compiled `-fvisibility=hidden`, which is the
one place a submodule is given that flag. See `library/font/meson.build` for why here and not in
mlibc, and `library/font/README.md` for what a face is and what is deliberately not in one.

What is deliberately not a library:

- **`common/boot_archive.cpp` and `common/device_table.cpp`.** The kernel and user mode have
  different C libraries and cannot share an object, so they compile the same source instead.
- **`services/console/{input,escape}.cpp`.** The console's own line discipline, compiled into the
  test suite as well so that what a key means and what a sequence means can be checked without a
  keyboard.
- **`user-include/filesystem/name.h`.** Header only, so it is a rule rather than a library: the
  Loader and the namespace reach it without linking anything.

## An interface is compiled once

Each schema in `capnp_schemas` becomes one `libschema-<name>.a`, and both sides of the interface
link that archive. It used to be compiled again into every program that named the interface: 125
objects for 16 schemas, `service_registry` twenty-five times.

A library may absorb the interfaces it speaks, taking the archive whole into its shared object and
registering what it took in `user_library_schemas`. A program that names one of those interfaces
then resolves it there instead of linking a second copy. `libbase-cpp.so` carries eight, being the
object every program loads; `libfilesystem.so` carries the two it is alone in speaking.

The schema archives are the one thing here compiled **without** `-fvisibility=hidden`, for the
reason `library/capnp` is: a program includes the generated header, so what it declares has to be
reachable.

This all rests on one ordering. `services/`, `drivers/` and `apps/` are read first and say what
interfaces exist; the schemas are generated; then `library/` is read. Before that, `library/` came
first and no library could name a generated header -- which is why five of these were lists of
source files spliced into every program that wanted them.

## Two traps

**Visibility.** First party code is compiled `-fvisibility=hidden`, so a symbol something outside
the library has to resolve says so with `Export` from `<desktop/export.h>`. A whole class can carry
it. Miss one and the link of a program against your object fails, which is the good case.

The bad case is `user_type_visibility_flags`, which every library and every schema archive carries.
It undoes hidden visibility for vtables and RTTI alone. A class an upstream header declares without
an export annotation -- `kj::Exception` is the one that matters -- has vague linkage, so hidden
visibility leaves one object holding a private copy of its `type_info` while `libbase-cpp.so` holds
another. A catch clause compares `type_info` by address, so `catch (const kj::Exception &)` then
matches nothing, silently. Leave that flag off a library that catches one and nothing fails to
build.

**Static constructors.** The file, log and entropy tables are filled by a static constructor in
`libbase-cpp.so`, which runs in every program that loads it. That is the right answer for all but
the Logger, which would be sending its lines to itself and says `logToDebugPort()` instead. It used
to be the answer for programs that named a source file, which made where a program's log lines went
a property of its link rather than a decision it had made. A new hook of this shape has the same
question to answer, and the answer should be a call rather than a build file.
