# User-space libraries

The build separates the C ABI, C++ runtime and service clients from domain libraries.
See [loader.md](loader.md) for dynamic linking and process startup, and
[sdk.md](sdk.md) for the SDK that exports them to builds outside the tree.

| Library | Contents | Shared dependencies |
|---|---|---|
| `libbase.so` | System calls, mlibc, mimalloc, libc++abi and libunwind | Loader runtime symbols supplied by each executable |
| `libc++.so` | C++ standard library | `libbase.so` |
| `libbase-cpp.so` | Executor, RPC, Cap'n Proto, file, log, statistics and runtime-loading clients | `libc++.so`, `libbase.so` |
| `libfilesystem.so` | Filesystem servers, pager and block reader | Base C++ libraries |
| `libwindow.so` | Window client | Base C++ libraries |
| `libfont.so` | Font mapping and FreeType rasterization | `libc++.so`, `libbase.so` |
| `libpci.so` | PCI configuration and interrupt helpers | `libc++.so`, `libbase.so` |
| `libvirtio.so` | Virtio transports and queues | `libpci.so`, `libc++.so`, `libbase.so` |
| `libsettings.so` | Schema-driven settings values, TOML persistence and JSON adapters | `libc++.so`, `libbase.so` |

`libbase` and `libbase-cpp` share the `<base/...>` headers and `desktop::base`
namespace. The C library uses operations tables for facilities that require RPC;
`libbase-cpp` installs the implementations through static constructors. This keeps
`libbase` independent of the executor and Cap'n Proto. The Logger uses
`logToDebugPort()` to avoid sending its own diagnostics back to itself.

The C++ Logger client serializes calls from multiple threads, including its
initial connection, level lookup, and `logSync()` round trips. A successful Logger
sync reply fences preceding writes accepted on the process's logging channel. Logging configuration and
the process tag are set before worker threads start; changing the installed
backend or fallback settings concurrently with logging is unsupported.

libc++abi and libunwind are included in `libbase` because mlibc needs exception
support. Placing them above libc++ would create a dependency cycle. Compiler-rt
builtins are linked separately into each image, taking only referenced archive
members, and are compiled against freestanding compiler headers.

## Adding or changing a library

Use a domain library for a public API shared by independent callers. Code shared
only to test a program's internals can remain in that program's directory. Code
used by both the kernel and user space, such as `common/boot_archive.cpp`, is
compiled separately for their different runtimes.

A domain library normally has one directory here, one matching header directory
under `user-include`, and one shared object. Static archives remain available for
the Loader, which must start before it can load shared objects.

First-party symbols are hidden by default. Mark public functions or classes with
`Export` from `<desktop/export.h>`. Preserve `user_type_visibility_flags` on
libraries and schema archives: vtables and RTTI must remain visible across shared
objects, including upstream classes without export annotations. Private copies
of type information can break exception matching without a link error.

## Generated schemas

Each entry in `capnp_schemas` is compiled once into `libschema-<name>.a`. Libraries
can absorb these archives and register them in `user_library_schemas`; programs
then resolve those schemas from the shared library instead of linking another copy.
Generated schema symbols remain visible because clients use their headers directly.

Build ordering matters: services, drivers and apps declare their interfaces;
schemas are generated; then libraries are built against them. See the top-level
[meson.build](../meson.build) and each library's build file for the dependency lists.
