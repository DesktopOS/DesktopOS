# User-space libraries

The build separates the C ABI, C++ runtime and service clients from domain libraries.
See [loader.md](loader.md) for dynamic linking and process startup, and
[sdk.md](sdk.md) for the SDK that exports them to builds outside the tree.

| Library | Contents | Shared dependencies |
|---|---|---|
| `libbase.so` | System calls, mlibc, mimalloc, libc++abi, libunwind and compiler-rt's atomic operations for objects too large to be lock-free | Loader runtime symbols supplied by each executable |
| `libc++.so` | C++ standard library | `libbase.so` |
| `libbase-cpp.so` | Executor, RPC, Cap'n Proto, file, log, statistics and runtime-loading clients | `libc++.so`, `libbase.so` |
| `libfilesystem.so` | Filesystem servers, pager and block reader | Base C++ libraries |
| `libwindow.so` | Window client | Base C++ libraries |
| `libdescription.so` | [Descriptions](description/README.md) of controls and tables, as plain values and in messages | Base C++ libraries |
| `libautomation.so` | [Automation](automation/README.md): reaching windows' controls from outside them | `libwindow.so`, `libdescription.so`, base C++ libraries |
| `libpci.so` | PCI configuration and interrupt helpers | `libc++.so`, `libbase.so` |
| `libvirtio.so` | Virtio transports and queues | `libpci.so`, `libc++.so`, `libbase.so` |
| `libsettings.so` | Schema-driven settings values and their JSON persistence | `libc++.so`, `libbase.so` |
| `libapplications.so` | The application catalog: installed programs' launcher entries | Base C++ libraries |
| `liblocale.so` | [Regional conventions](locale.md): times, dates, numbers and collation by the region settings | `libicui18n.so`, `libicuuc.so`, `libsettings.so`, base C++ libraries |
| `libopen.so` | [Intents](../services/open.md#intents) and the Open service's interface | Base C++ libraries |
| `libgpu.so` | [Native GPU client](gpu/README.md) | Base C++ libraries |
| `libdrawing.so` | [Skia drawing support](drawing/README.md): text, icons, raster and Vulkan surfaces | `libskia.so`, `libc++.so`, `libbase.so` |
| `libui.so` | [Declarative controls](ui/README.md), window host, launchers and file dialogs | `libwindow.so`, `libdescription.so`, `libautomation.so`, `libopen.so`, `libsettings.so`, `liblocale.so`, `libdrawing.so`, `libskia.so`, base C++ libraries |

The [SMB client](smb.md) is compiled into the few programs that speak SMB rather than shared, and the
[setup library](setup/README.md) is linked statically into the disk utilities.

Ported libraries (zlib, zstd, brotli, libpng, libjpeg-turbo, libwebp, dav1d, libavif, opus,
libva, OpenSSL, curl, SQLite, HarfBuzz, ICU, Skia, the Vulkan loader, and Mesa's Vulkan drivers and
VA-API driver) are built
from `external` by their directories here; each port's README is under [ports](../ports).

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
members, and are compiled freestanding, as upstream builds them, against the compiler's own
headers.

## The C library

`libbase` is mlibc with DesktopOS system dependencies
([sysdeps.cpp](base/mlibc/sysdeps.cpp)) and a few of mlibc's files replaced or
rewritten where this system has no POSIX equivalent underneath
([mlibc-overlay.py](../tools/mlibc-overlay.py)):

- **Name lookups** go to the network service's resolver
  ([lookup.cpp](base/mlibc/lookup.cpp); see [Name resolution](../services/network.md#name-resolution)).
- **Starting programs.** There is no `fork` or `exec`. `posix_spawn` and
  `posix_spawnp` start a child through the Loader with three streams
  ([spawn.cpp](base/mlibc/spawn.cpp), over `desktop::base::spawn` in
  [base/spawn.h](../user-include/base/spawn.h)), and `waitpid` collects it, by its ID
  or with -1 whichever ends first; there are no process groups. A child a signal
  ended, by `kill`, a default action, a crash or `abort()`, is reported with
  `WIFSIGNALED` (`signalledExitCode` in
  [process.h](../common-include/base/system/process.h)). A
  `dup2` action onto descriptor 0, 1 or 2 chooses that stream: a pipe or pseudoterminal
  end, or a descriptor that
  [passes over a local socket](../services/local-sockets.md#what-can-be-passed), such as a
  file or `/dev/null`, is given to the child itself, and anything else, such as a network
  socket or a here-document's bytes, is served to it from this process
  ([base-cpp/spawn.cpp](base-cpp/spawn.cpp)), blocking as a stream does even when the
  descriptor here is non-blocking. The thread serving it holds a duplicate numbered past the
  descriptor limit (`duplicateHidden` in [base/files.h](../user-include/base/files.h)), so the
  caller may close, reuse or `dup2` over its own numbers meanwhile. Onto a higher number
  it gives the child that descriptor, if it is one that passes over a local socket;
  anything else fails the spawn with `EOPNOTSUPP`. A file given either way shares its
  position with the caller's
  ([libc descriptors](../services/files.md#libc-descriptors-and-concurrency)). Those
  that pass over a local socket travel together as one
  [startup handle](loader.md#handles-at-launch), which the child's descriptor table
  places at their numbers when it is first used. A `close` action takes back a higher
  descriptor an earlier `dup2` placed and otherwise does nothing, since no descriptor
  reaches a child unless an action places it; `open` and `fchdir` actions, process
  groups and scheduling attributes fail with `ENOTSUP`. The child
  starts in the caller's working directory, or the one `chdir` actions name, passed
  as its `PWD`, which replaces any `PWD` the environment holds; a directory that does
  not resolve fails the spawn. Both functions resolve a name as the Loader does,
  without searching `PATH`, and a relative path with a slash from the child's
  working directory.
  `sysconf(_SC_ARG_MAX)` is 32 KB, since a child's arguments and environment
  travel to the Loader in one message, which the kernel caps at 64 KB.
- **Time.** The clocks, the calendar and local time are
  [time.cpp](base/mlibc/time.cpp), with time zones read from the installed
  database by [zone.cpp](base/mlibc/zone.cpp) (see [time zones](../services/time.md)).
- **Threads.** `pthread_getattr_np` reports a thread's stack: for a created
  thread, the usable stack above its guard page, both rounded up to whole pages,
  with the guard size apart; for
  the first thread, the stack the Loader built
  ([the initial stack](loader.md#the-initial-stack)). `pthread_setname_np` names a
  thread in the kernel (`threadSetName` in
  [thread.h](../common-include/base/system/thread.h)), so `ps`, the Stats service
  and the Loader's crash reports show the name. A name is up to 63 bytes; a
  longer one fails with `ERANGE` and leaves the old one, and control characters
  are kept as `?`. A created thread's stack, guard included, is released once the
  thread has ended and the kernel reports it stopped: `pthread_create` and each
  ending thread release every such stack, whether the thread was joined,
  detached or neither, so only threads that ended since then hold one. A stack
  supplied with `pthread_attr_setstack` stays the program's to free. A thread's
  control block, with its thread-local storage, is freed once the thread has
  both stopped and been released, by `pthread_join` or `pthread_detach` or by
  being created detached; a joinable thread never joined keeps its block. The
  static Loader's blocks are mlibc's and are never freed. See
  [thread.cpp](base/mlibc/thread.cpp). At thread exit each key's value is cleared before its
  destructor is called, as POSIX has it, so a value the destructor sets is seen by the keys after
  it and handed to it again on the next pass.
- **System log.** `syslog` and `vsyslog` write to the Logger, as `logTagged` in
  [log.h](../user-include/base/log.h) does, rather than to a daemon on `/dev/log`
  ([syslog.cpp](base/mlibc/syslog.cpp)). `LOG_ERR` and the three above it are written as
  errors, `LOG_WARNING` as a warning, `LOG_NOTICE` and `LOG_INFO` as information and `LOG_DEBUG`
  for debugging, so the Logger's level filters them as it does any other line. The identity
  `openlog` names is the line's tag, and the Logger still records which program wrote it.
  `setlogmask` drops priorities before that, and `LOG_PERROR` also writes the message to standard
  error; the facility and the other options change nothing.
- **Temporary names.** `mkstemp`, `mkostemps`, `tmpfile` and `mkdtemp` replace a template's six
  X's with random letters and digits from `getentropy`, trying up to 100 names before failing with
  `EEXIST` ([temporary.cpp](base/mlibc/temporary.cpp)).
- **Case.** `tolower_l` and `toupper_l` map a byte through the locale's tables, as `tolower` and
  `toupper` do, so a byte that is not a whole character, as any above 0x7f is in UTF-8, is its own
  case, and `strcasecmp`, `strncasecmp` and `strcasecmp_l` order it by its value.
- **Allocation.** `malloc` and its relatives are mimalloc, with a
  [sample of allocations](guarded-allocation.md) taken from guarded memory instead. Freed memory
  goes back to the system as mimalloc frees it to its arenas, through `vmarLazyFree`
  ([mimalloc_prim.c](base/mlibc/mimalloc_prim.c)): its purge delay is zero and it purges by a
  reset, which [lazily frees](../kernel/memory/memory.md#lazily-freed-memory) the range. The pages
  leave the process's private and owned figures at once, and keep their contents until memory runs
  short, when the system takes them before anything else; a page written before then
  is the process's again, at the cost of a fault, rather than a fresh zeroed page. A freed page
  goes back once it holds no allocation, but mimalloc keeps up to three emptied pages of each size
  class for reuse, and a large block's range goes back when it is freed. The C library's startup
  starts mimalloc ([dynamic.cpp](base/mlibc/dynamic.cpp)), without which it treats the process as
  still loading and returns nothing. The suite's `useHeapRelease` checks that large and small
  blocks go back as they are freed, and are counted as lazily freed. `measure=heap` times rounds
  of allocating, writing and freeing 16 MB under each purge; on aarch64 under HVF on an M4 Mac
  mini (`tools/run.py test aarch64 --headless --tests measureHeapChurn --command-line
  measure=heap`, one run, 2026-12-04):

  | Round of 16 MB | Purged lazily at once | Decommitted at once | Delayed a second |
  | --- | --- | --- | --- |
  | 256-byte blocks, allocating / freeing | 1543 / 951 µs | 1980 / 1210 µs | 585 / 573 µs |
  | 1 MB blocks, allocating / freeing | 613 / 44 µs | 1097 / 318 µs | 36 / 1 µs |

  The delayed purge's rounds reuse pages it has not yet given back, so they show what reuse costs
  when nothing is given back at all.
- **Memory and string functions.** `memcpy`, `memmove`, `memset`, `memcmp`, `memchr` and `strlen`
  are llvm-libc's, the kernel's too, which choose for the architecture with vector registers and
  overlapping loads and stores, in place of mlibc's portable ones, which go a byte or a word at a
  time ([base/meson.build](base/meson.build), `user_libc_string_sources` in
  [external/meson.build](../external/meson.build)). `strlen` and `memchr` search a vector at a
  time, reading only aligned vectors, so never past the page a string ends in. llvm-libc's vector
  search can answer `memchr` with the byte just past the range it was given, so
  [memchr.cpp](base/mlibc/memchr.cpp) takes that answer as none. The suite's `useMemoryFunctions`
  checks each against a byte at a time, and [memspeed](../apps/memspeed/memspeed.cpp) measures
  them: on the aarch64 production build under HVF on an Apple M4 (`tools/drive.py`, 2026-11-21), in
  MB a second, against mlibc's:

  | | 8 bytes | 64 bytes | 4 KB | 16 MB |
  |---|---:|---:|---:|---:|
  | `memcpy` | 6,000 (5,100) | 31,000 (42,000) | 113,000 (109,000) | 47,000 (46,000) |
  | `memset` | 7,800 (3,300) | 34,000 (23,000) | 122,000 (122,000) | 104,000 (79,000) |
  | `memcmp` | 5,200 (2,600) | 22,000 (2,500) | 43,000 (2,000) | 35,000 (2,000) |
  | `strlen` | 10,000 (3,200) | 25,000 (3,900) | 51,000 (4,200) | 55,000 (4,300) |

  `memcpy` of 64 to 256 bytes is slower there, copying a 64-byte head and tail that overlap,
  where mlibc copies the same words once. The Loader, linked statically with mlibc's dynamic
  linker, keeps that group's `memcpy`, `memmove`, `memset` and `strlen`.

  On x86-64, `memcpy` of 64 KB or more ([memcpy.cpp](base/arch/x86_64/memcpy.cpp)) copies a cache
  line of the destination at a time, and from half of the last-level cache, but never below 256 KB,
  it stores past the cache, with non-temporal stores. A store through the cache first reads the line
  it is to fill, so a copy too large to stay cached moves its destination over the memory bus twice.
  Stored past the cache it moves once, but a program that then reads the copy fetches it from memory.
  Half is where a copy's source and destination no longer fit in the cache together. The size of the
  cache is asked of the processor, at the first copy of 256 KB or more. `memmove` and `memset` store
  through the cache at every size, and smaller copies are llvm-libc's. `read()` copies with a
  [routine of its own](../kernel/exceptions.md#recovering-from-a-failed-page), which goes past the
  cache from the same size.

  `memspeed latency` times a read whose address the read before gives, in buffers of 16 KB to 512 MB.

  `memspeed copies` compares the ways to make a large copy, between the same buffers each time and
  between ones no longer cached, with and without reading each copy. In GB/s, one run on each laptop
  on 2026-12-16, with build `2a1f3490321b`, through the cache by the line and then past it:

  | | XPS 13, 6 MB cache | EliteBook 745 G6, 4 MB cache |
  | --- | --- | --- |
  | 1 MB, the same buffers | 60.5, 57.4 | 41.9, 14.6 |
  | 1 MB, the same buffers, reading each copy | 42.2, 20.0 | 26.6, 7.7 |
  | 2 MB, the same buffers | 25.3, 57.5 | 18.5, 14.5 |
  | 2 MB, the same buffers, reading each copy | 26.3, 23.8 | 16.3, 7.8 |
  | 4 MB, the same buffers | 21.9, 43.2 | 5.0, 12.8 |
  | 4 MB, the same buffers, reading each copy | 15.1, 20.3 | 4.0, 5.1 |
  | 64 MB, not cached | 13.2, 20.7 | 5.0, 7.4 |
  | 64 MB, not cached, reading each copy | 9.2, 12.2 | 3.8, 5.0 |

  The EliteBook loses at 2 MB where the buffers stay cached. Between the same buffers, llvm-libc's
  loop ran at 36 GB/s from 256 KB to 1 MB on the XPS 13, where a line at a time ran at 61. On the
  EliteBook the two were within 10% from 128 to 512 KB. At 64 KB a line at a time was a third faster
  on both. Storing a line of each of four pages in turn, for buffers that are not cached, was 8%
  faster than one page at a time on the XPS 13, but 1 to 14% slower on the EliteBook and less than
  half as fast at 16 MB, so it is not used. Nor is `rep movsb`: the fastest way for cached copies up
  to 1 MB on the XPS 13, it was less than half as fast as a line at a time from 512 KB to 1.5 MB on
  the EliteBook. QEMU emulates the processor and no cache, so its figures say nothing here.
- **Memory.** Anonymous `mmap` places memory in the C library's one reservation, the heap, and
  `mprotect`, `madvise` and `munmap` act on it there; `mprotect` also reaches the program's own
  image ([protecting the image](loader.md#protecting-the-image)). A program that makes a
  reservation of its own can lend it to the library with `lendReservation`
  ([memory.h](../user-include/base/memory.h)), giving it a handle and the range it covers. Those
  calls, and `mmap` with `MAP_FIXED`, then act on memory in that range as on the heap, through that
  handle alone, so its rights bound them: V8 lends its sandbox through a handle without `kExecute`,
  which is how PartitionAlloc commits and frees the ArrayBuffer memory it keeps there. `munmap` in
  a lent range frees the pages and leaves the reservation, which only its owner releases, after
  taking the range back with `returnReservation`. The heap is asked first, so lending costs the
  calls on it nothing, and an address in a lent range costs a scan of a short table before the
  same system call the owner would make.
- **Memory files.** `memfd_create` makes a descriptor the descriptor table serves from a
  pageset, and `fcntl`'s `F_ADD_SEALS` and `F_GET_SEALS` seal it
  ([memory files](../services/files.md#memory-files)). mlibc has both in its Linux option, which
  is not built, so `memfd_create` is defined in [sysdeps.cpp](base/mlibc/sysdeps.cpp) and
  declared in [vm-flags.h](base/mlibc/include/abi-bits/vm-flags.h), as `madvise` is.
- **Copying between files.** `copy_file_range` has the file system copy
  ([copying within a file system](../services/files.md#copying-within-a-file-system)). It is in the
  same option, and is defined in [sysdeps.cpp](base/mlibc/sysdeps.cpp) and declared in
  [access.h](base/mlibc/include/abi-bits/access.h), which `<unistd.h>` includes.
- **Modes and owners.** Every file belongs to the one user, so `stat` reports its user and
  group, and `chown` and its `f`, `l` and `at` forms succeed once the file is found for
  that user and group or -1, and fail with `EPERM` for any other, as for a user who is not
  root. `stat` reports the mode the file system stores, whatever the mount or view allows,
  and `chmod`, `fchmod` and `fchmodat` set it, keeping what the file system can
  ([permissions](../services/files.md#permissions)); `lchmod` is `EOPNOTSUPP`, and `fchmod`
  of a pipe or socket `EINVAL`. `open(O_CREAT)`, `mkdir` and their forms give what they ask
  for less the umask, which is 022 until `umask` changes it; a child starts with 022, as it
  starts with the default resource limits. `access` answers from the owner's bits, execute
  meaning search for a directory, and `W_OK` with `EROFS` where the mount or view refuses
  rather than the mode. `open` of a file its owner may not read, `opendir` of a directory
  it may not read, and anything naming a name in a directory it may not search, `chdir`
  included, fail with `EACCES`; `stat` of a file its owner may not read succeeds. What no file system describes has the mode Linux gives it: a terminal 0620, a
  pipe 0600 and a socket's descriptor 0777. `utimensat` and `futimens` set the modification time, to the second, and writes
  move it as [files.md](../services/files.md#modification-times) describes; the access
  time is not stored ([sysdeps.cpp](base/mlibc/sysdeps.cpp)).
- **Resource limits.** `getrlimit` answers every resource, and only
  `RLIMIT_NOFILE` is enforced: the descriptor table hands out numbers below its
  soft limit, which starts at the table's ceiling of 4096 and is also
  `sysconf(_SC_OPEN_MAX)`. Above the limit, `dup2` fails with `EBADF`,
  `fcntl(F_DUPFD)` with `EINVAL`, and anything else that would make a descriptor
  with `EMFILE`; descriptors already open stay open. The rest report what holds
  without a limit: `RLIMIT_CORE` is zero, since nothing writes core files,
  `RLIMIT_NICE` and `RLIMIT_RTPRIO` are zero, since no program may raise its
  own priority ([niceness](../kernel/scheduling.md#niceness)), `RLIMIT_STACK` is the first thread's fixed stack, and the others are
  `RLIM_INFINITY`. `setrlimit` accepts any request that leaves one of those
  unchanged and refuses to lower it with `EINVAL`, since nothing would enforce
  the lower value; raising a hard limit is `EPERM` for every resource. Limits
  belong to the process, and a child starts with the defaults rather than its
  parent's. See [sysdeps.cpp](base/mlibc/sysdeps.cpp).
- **Users and groups.** `getpwuid`, `getpwnam`, `getgrgid` and the rest read a
  database made in the library ([users.cpp](base/mlibc/users.cpp)) rather than
  walking to `/etc` for each lookup. It holds one user, named for the
  [user volume](../services/storage.md#the-user-name), with user and group ID 1000
  (every process's), home directory `/Home` and shell zsh, and one group of the same
  name, in the lines PosixFs makes `/etc/passwd` and `/etc/group` from
  ([settings files](../services/files.md#settings-files)), so the two agree. `getlogin`
  gives the same name.
- **Backtraces.** `<execinfo.h>`'s `backtrace` walks the caller's stack with the unwinder
  the base library carries, by unwind tables rather than frame pointers, and
  `backtrace_symbols` and `backtrace_symbols_fd` name each frame by its object and, through
  `dladdr`, the exported symbol before it ([execinfo.cpp](base/mlibc/execinfo.cpp)).
- **Option parsing.** `getopt`, `getopt_long` and `getopt_long_only` share mlibc's
  parser, which [mlibc-overlay.py](../tools/mlibc-overlay.py) corrects to read each word
  of short options from its first letter: upstream's starts the word after a group such
  as `-av`, or an argument in the same word, at the letter where the last one ended, so
  `-av -e ssh` misread `-e`.
- **Headers from mlibc's options this system does not build**, in
  [base/mlibc/include](base/mlibc/include): `<getopt.h>`, with `getopt_long` and
  `getopt_long_only` compiled alone from mlibc's glibc option, and resetting as glibc
  does, with `optind` set to zero; `<sysexits.h>`; `<paths.h>`, with only the paths this
  system has; and `<nl_types.h>`, whose catalogs
  never open.

libc++ has wide characters: `std::wstring`, the wide streams and the `wchar_t` locale
facets, over mlibc's wide classes and conversions ([text](text.md#utf-8-in-the-c-library)).
`std::random_device` reads `/dev/urandom` ([devices](../services/files.md)). The
configuration is [libcxx-user/meson.build](../external/libcxx-user/meson.build).

## Adding or changing a library

Use a domain library for a public API shared by independent callers. Code shared
only to test a program's internals can remain in that program's directory. Code
used by both the kernel and user space, such as `common/boot_archive.cpp`, is
compiled separately for their different runtimes.

A domain library normally has one directory here, one matching header directory
under `user-include`, and one shared object. Static archives remain available for
the Loader, which must start before it can load shared objects.

Its `meson.build` compiles and links it inside a `foreach` over `library_builds`, once for
production and once with the [undefined behavior checks](../building.md#undefined-behavior-checks)
for the test media, each linking the same build of the first-party libraries below it. It registers
the test build in `test_user_libraries`, and the top-level `test_library_builds` puts it on the
media.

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
