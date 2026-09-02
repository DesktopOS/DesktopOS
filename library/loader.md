# What the loader has to do

The three shared objects in this directory are what every program but the loader is built against,
and the loader loads them.

The loader process itself exists -- `services/loader` -- and both halves are now written.

**Static images.** It resolves logical application and service names within `/Desktop/Apps` and
`/Desktop/Services`, reads an `ET_EXEC` out of the boot archive, maps the read-only and
read-execute segments straight out of the archive's pageset, builds the writable ones as read-only
mappings that `vmarAlloc` turns copy-on-write, writes a System V entry stack into a pageset of its
own, and starts the first thread.

**Dynamic images.** It reads `PT_DYNAMIC`, resolves each `DT_NEEDED` soname within
`/Desktop/Libraries`,
places every object, and **applies every relocation from outside the process** -- patched into the
private pagesets it fills before they are handed over. There is no interpreter inside the process
and no `PT_INTERP`, because there is nothing left for one to do: by the time the first instruction
runs, every symbol is bound and every `PT_GNU_RELRO` range has become read-only.

That is possible because every relocation offset in these objects falls inside a writable segment
and nothing has `TEXTREL`, so the pages needing patching are exactly the ones already mapped in the
loader in order to be filled. Nothing is lost by it: relocations only touch writable pages, which
are per-process either way.

What remains inside the process is `library/base/mlibc/dynamic.cpp`, linked into each dynamic
program in place of mlibc's rtld. It is the part that cannot happen outside -- the thread control
block, the constructors, and `dl_iterate_phdr` -- and the twelve calls below.

`Hello`, `Test` and `TestService` are all linked this way and all run; the Loader is the only program
that is not, and cannot be. Test is the one that matters: it reaches `libbase-cpp.so` through
`libc++.so` to `libbase.so`, and it passes the two things nothing could check until it did. An
exception thrown through mlibc's `qsort` frames in `libbase.so` is caught in Test, which is
section 5 working; and `typeid` compares equal across the boundary, which is what the copy
relocations in section 2a are for. Four threads and two hundred and fifty-six child processes also
run, which is section 7.

Test went from 1080 KB to 100 KB, TestService to 20 KB and Hello from 560 KB to 6.8 KB, none of them
carrying a C library or an encoding any more.

The kernel is not involved in any of it: `kernel/process/loader.cpp` starts the loader and nothing
else, knows nothing about `PT_DYNAMIC` or `PT_INTERP`, and is meant to stay that way.

What is left is `dlopen`, which would be the loader mapping and relocating an object on request over
the channel every process is created holding rather than anything new inside one.

## 2a. What an executable adds

The table in section 2 was measured on the shared objects. A non-PIE executable linked against them
carries one type they do not:

| | `Test` | `TestService` | `Hello` |
|---|---|---|---|
| `R_X86_64_JUMP_SLOT` | 128 | 43 | 9 |
| `R_X86_64_COPY` | 9 | 5 | — |
| `R_X86_64_GLOB_DAT` | 2 | 2 | 2 |

`COPY` is what a fixed-address executable does about a data object a library defines: the linker
gives it room in the executable's own `.bss` and every reference, the library's included, binds to
that room. They are `std::cout`, `std::ctype<char>::id`, the `type_info` objects for the standard
exception types, the cxxabi class-type-info vtables, and `capnp::FlatArrayMessageReader`'s vtable --
all things that have to be one instance, because RTTI compares types by the address of their
`type_info` and two would be two types.

The same requirement is why the top-level `meson.build` compiles with `-ftype-visibility=default`. A
class an upstream header declares without an export annotation -- `kj::Exception` -- has vague
linkage, so hidden visibility leaves the program holding a private copy of its `type_info` while
`libbase-cpp.so` holds another, and `catch (const kj::Exception &)` matches neither throw nor
anything else. It does not show up as a `COPY` relocation, because the executable's own definition
is the one that wins; what the flag buys is that the library can then bind to it.

Resolving one searches everything *except* the executable, since the definition being copied is
never the room being copied into.

## The objects

```
libbase-cpp.so ──► libc++.so ──► libbase.so
       └──────────────────────────────┘
```

| | exports | undefined | NEEDED |
|---|---|---|---|
| `libbase.so` | 2454 | 13 | — |
| `libc++.so` | 1337 | 135 | `libbase.so` |
| `libbase-cpp.so` | 963 | 127 | `libc++.so`, `libbase.so` |

These three are what every program is bound against. `library/README.md` has the four above them
and the rule for which library a thing goes in.

`libbase-cpp.so` is the executor, the RPC layer, Cap'n Proto, the clients that make the C library
work, and the seven interfaces those speak, linked as one. Most of what it exports is capnp's and
kj's and the generated schemas': all three are compiled without `-fvisibility=hidden`, because a
program includes upstream's headers and the generated ones, so what those declare has to be
reachable. See `library/base-cpp/meson.build`.

The graph is a line and not a loop, which took arranging: libc++abi and libunwind are inside
`libbase.so` rather than beside libc++, because mlibc is compiled `-fexceptions` and so refers to
`__gxx_personality_v0` and `_Unwind_Resume`. Had those come from a library above it, the C library
would have depended on the C++ library, which depends on the C library for `malloc`. See
`library/cxxabi/meson.build`.

`libbase.so` carries no `NEEDED` at all. What it leaves undefined is not a library it forgot but the
loader itself.

compiler-rt's builtins are in `library/compiler-rt`, linked into each image without
`--whole-archive` so a link takes the handful of members it refers to. They are the lowest thing in
user space and are built against the compiler's own freestanding headers rather than mlibc's -- see
that file for why putting a C library on their include path breaks sixteen of them.

## 1. The `__dlapi_` contract

This is the substantial piece. mlibc expects a dynamic linker to provide these, and they are the
whole reason `libbase.so` does not link with `--no-undefined`:

```
__dlapi_open        __dlapi_close       __dlapi_resolve     __dlapi_reverse
__dlapi_error       __dlapi_exit        __dlapi_get_config  __dlapi_get_tls
__dlapi_iterate_phdr                    __dlapi_entrystack
__rtld_allocateTcb                      mlibc::tcb_available_flag
```

Those twelve are the whole of what `libbase.so` cannot resolve by itself.

`__dlapi_open`/`_close`/`_resolve`/`_reverse` are what `dlopen`, `dlclose`, `dlsym` and `dladdr` are
written on top of. `__rtld_allocateTcb` and `__dlapi_get_tls` are the thread control block and the
TLS blocks in it; `__dlapi_entrystack` is the auxiliary vector and argument stack; `__dlapi_iterate_phdr`
is what `dl_iterate_phdr` becomes, which matters for section 5.

Upstream mlibc's own rtld implements all of these. This build compiles that rtld
(`mlibc_rtld_library`) but links it only into the static program, where `MLIBC_STATIC_BUILD` makes
`__dlapi_enter` the start-up path rather than an interpreter. It is a reference for what each call
has to mean, not something to link against.

## 2. Relocations

Measured with `readelf -r`. Nothing has `TEXTREL`, so no writable text is needed anywhere.

| | `libbase.so` | `libc++.so` | `libbase-cpp.so` |
|---|---|---|---|
| `R_X86_64_RELATIVE` | 1541 | 364 | 78 |
| `R_X86_64_64` | 774 | 1095 | 377 |
| `R_X86_64_JUMP_SLOT` | 230 | 238 | 197 |
| `R_X86_64_GLOB_DAT` | 80 | 119 | 55 |
| `R_X86_64_DTPMOD64` | 3 | 1 | 2 |
| `R_X86_64_DTPOFF64` | 2 | 1 | 1 |

Six types, and only six. `DT_RELACOUNT` is set (1541, 364 and 78), so the leading run of
`R_X86_64_RELATIVE` can be applied without consulting the symbol table at all — worth doing, since it
is the majority of the work in the two libraries where it is the majority.

`JUMP_SLOT` may be bound eagerly. There is no lazy-binding requirement here and no reason to invent
one before something needs it.

## 3. Thread-local storage

`DTPMOD64`/`DTPOFF64` are the general dynamic model, and they are unavoidable: `-fPIC` is what makes
a shared object, and it is what makes TLS accesses general dynamic.

- `libbase.so` has a `PT_TLS` segment of 576 bytes and general dynamic relocations for
  `__mlibc_errno` and `__mlibc_h_errno`.
- `libc++.so` has **no** `PT_TLS` of its own but leaves `__tls_get_addr` undefined, because it
  reaches a thread-local that lives in `libbase.so`.
- `libbase-cpp.so` has a `PT_TLS` of 16 bytes, all of it `.tbss`: kj keeps the current exception and
  the thread's exception callback in two thread-locals of its own. It is the second module with one,
  which is what makes a dynamic thread vector a vector rather than a pointer -- a process now
  reports three slots and 592 bytes where it used to report two and 576.

So the loader must provide `__tls_get_addr` and a dynamic thread vector, and `__rtld_allocateTcb`
has to build a control block with a slot per module. This is the requirement that the `thread_local`
in libc++abi's exception storage implies, and it was accepted deliberately rather than designed
around: the alternative was forcing initial-exec, which works only for libraries present at start-up
and would have constrained the loader before it was written.

## 4. Initialisation

Per object, in dependency order — `libbase.so` first, then `libc++.so`, then `libbase-cpp.so`:

| | `INIT_ARRAY` | `FINI_ARRAY` |
|---|---|---|
| `libbase.so` | 7 entries | 1 entry |
| `libc++.so` | 2 entries | — |
| `libbase-cpp.so` | — | — |

Dependency order is the only ordering guarantee there is, so nothing may have a constructor that
reads a global in another object. `libc++.so`'s two entries include the one that builds `std::cout`
and its siblings, which is why a program gets working streams without doing anything.

`libbase-cpp.so` has neither entry even after Cap'n Proto moved into it: every static kj and capnp
defines is constant-initialised, so there is nothing to run before `main`.

Each object already carries exactly one hidden `__dso_handle` (`libbase-cpp.so` has none because it
registers no destructors). That is what `__cxa_atexit` records against, so unloading an object can
run only its own destructors. It is correct as built; it is listed here because it stops being
correct the moment anything tries to share one.

## 5. Unwinding across objects

Every object has `PT_GNU_EH_FRAME`. libunwind finds frame descriptions through `dl_iterate_phdr`,
which reaches mlibc's `__dlapi_iterate_phdr` — so **until the loader implements that call, an
exception thrown in one object and caught in another terminates**. It will not fail at load time and
it will not fail at link time; it fails at the first throw that crosses a boundary.

Two boundaries are crossed rather than one: the `SortAbandoned` Test throws through mlibc's `qsort`
frames, and the `kj::Exception` Cap'n Proto raises inside `libbase-cpp.so` when it is handed a
message that does not decode. Both are caught in Test.

`library/cxx` is built `-D_LIBUNWIND_USE_DLADDR=0`, so libunwind does not additionally want `dladdr`.
That only costs function names in `unw_get_proc_name`, which nothing on the path from throw to catch
calls.

## 6. RELRO

All three have a `GNU_RELRO` segment. Honouring it means re-protecting that range read-only after
relocations are applied and before control reaches the object's code. The loader does that after it
has handed every relocated pageset into the process and before it starts the first thread, using
`vmarProtect` on the page-aligned range each segment covers.

## 7. `__rtld_allocateTcb` is called per thread

It is one of the twelve above, and the one with a second caller. mlibc's `thread_create` calls it
for every thread it makes -- see `library/base/mlibc/thread.cpp` for the port underneath -- so it is
not a start-up-only entry point that a loader can answer once and forget.

Everything section 3 asks of a control block therefore has to hold for the fifth one as much as the
first: a slot per module in the dynamic thread vector, the initial images copied in, and `.tbss`
zeroed. A loader that builds the first block out of state it also mutates, or that hands every
caller the same block, passes a single-threaded program and fails the moment one spawns a thread.

The threads themselves need nothing else from the loader. Their stacks are anonymous memory the C
library places, and they set their own thread pointer from the trampoline, so a running thread
touches nothing the loader owns except the block it was given.

## What is deliberately not here

`base_startup_library` — `crt1.S` and `entry.cpp` — is linked into programs and is not in any shared
object, because `_start` is a program's entry point and `__mlibc_entry` calls `main`. A loader that
starts a dynamically linked program supplies the equivalent itself. The same goes for
`mlibc_rtld_library`, which is mlibc's static-build start-up path.
