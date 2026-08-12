#############################################################
#   Desktop Kernel
#
#   Ported from kernel/Makefile. The old build discovered sources with
#   $(shell find ...) and tracked headers by depending on *every* file under
#   kernel-include/, common-include/desktop/ and kernel/include/ -- so any header
#   edit rebuilt ~700 objects, while edits under the vendored libc and libc++
#   copies were not tracked at all. Sources are now listed explicitly and Ninja
#   tracks headers properly.
#############################################################

kernel_src = meson.current_source_dir()
kernel_build = meson.current_build_dir()

# Shared by every kernel translation unit (old Makefile: -I. -Iinclude). The
# machine directory is on the list so a board can carry its own headers --
# machine/pc/multiboot2.h is the firmware handoff format and means nothing to
# any other target. The path is built from the same `machine` option that
# selects the sources, further down.
kernel_local_include = [
  '-I' + kernel_src,
  '-I' + kernel_src / 'include',
  '-I' + kernel_src / 'machine' / get_option('machine'),
]

# The old build ran the compiler from inside kernel/, so __FILE__ expanded to
# e.g. "machine/pc/main.cpp". Meson compiles from the build directory and passes
# "../kernel/machine/pc/main.cpp", which would otherwise show up in every serial
# debug line (DbgPrintf uses __FILE__). Rewrite just the macro, not the debug
# info paths -- gdb and clangd still need the real ones.
# The submodule entries do the same job for the runtime libraries, keeping
# assert() and __libcpp_verbose_abort strings at "libcxx/locale.cpp" rather
# than "../external/llvm-project/libcxx/src/locale.cpp". These paths are long
# enough that leaving them raw measurably inflates .rodata.
kernel_file_prefix = [
  '-fmacro-prefix-map=../kernel/=',
  '-fmacro-prefix-map=../external/llvm-project/libcxx/src/=libcxx/',
  '-fmacro-prefix-map=../external/llvm-project/libcxxabi/src/=libcxxabi/',
  '-fmacro-prefix-map=../external/llvm-project/libunwind/src/=libunwind/',
]

#############################################################
# Generated offsets header
#
# asmoffsets.h is produced by compiling crt/asmoffsets.cpp to assembly and
# extracting "-> symbol $value" markers. Under the old build this was a plain
# pattern-rule prerequisite of the .S rule, which made it a genuine race under
# `make -j`: nothing else ordered it before the assembler ran. Expressing it as
# a custom_target gives Ninja a real ordering edge.
#
# It is written only into the *build* tree, as build/kernel/internal/asmoffsets.h
# (a generated copy used to be committed at kernel/include/internal/asmoffsets.h;
# that is now removed and gitignored). Since it is included as
# <internal/asmoffsets.h> and Meson custom_target outputs cannot contain a path
# separator, the target declares the "internal" *directory* as its output and
# tools/asmoffsets.py writes the header inside it.
#
# The depfile is what makes the offsets track the structures they describe.
# asmoffsets.cpp is one line per member and almost never changes; the headers it
# takes offsetof against change constantly, and without the depfile Ninja has no
# reason to rerun this when one of them does. A stale header does not fail to
# build -- it produces a kernel whose assembly reads Thread::state_ at the offset
# some earlier member layout put it at, which shows up as memory corruption a
# long way from the change that caused it.
#############################################################

asmoffsets = custom_target(
  'asmoffsets.h',
  output: 'internal',
  input: 'crt/asmoffsets.cpp',
  depfile: 'asmoffsets.d',
  command: [
    asmoffsets_tool,
    '--output-dir',
    '@OUTPUT@',
    '--',
    meson.get_compiler('cpp').cmd_array()[0],
    c_flags,
    cxx_flags,
    '-no-integrated-as',
    kernel_local_include,
    kernel_include,
    '-MD',
    '-MF',
    '@DEPFILE@',
    '-MT',
    '@OUTPUT@',
    '-S',
    '@INPUT@',
    '-o',
    '-',
  ],
)

#############################################################
# Source lists
#############################################################

# Portable subsystems. Anything that is specific to the instruction set belongs
# under arch/, and anything specific to the board or its firmware belongs under
# machine/; both are appended by the subdir() calls below.
kernel_cpp_sources = files(
  'io/driver.cpp',
  'io/driver_database.cpp',
  'io/init.cpp',
  'io/interop.cpp',
  'kernel/dpc.cpp',
  'kernel/interop.cpp',
  'kernel/interrupt_protection.cpp',
  'kernel/panic.cpp',
  'kernel/timer.cpp',
  'memory/address_space.cpp',
  'memory/init.cpp',
  'memory/interop.cpp',
  'memory/page_database_entry.cpp',
  'memory/pageset.cpp',
  'memory/physical.cpp',
  'memory/pool.cpp',
  'memory/vmar.cpp',
  'object/channel.cpp',
  'object/handle_table.cpp',
  'object/init.cpp',
  'object/object.cpp',
  'object/port.cpp',
  'process/init.cpp',
  'process/loader.cpp',
  'process/process.cpp',
  'process/reaper.cpp',
  'process/thread.cpp',
  'runtime/boot_archive.cpp',
  'runtime/elf_executable.cpp',
  'runtime/exception.cpp',
  'runtime/libc.cpp',
  'runtime/pthread.cpp',
  'runtime/syscall_shim.cpp',
  # The system call handlers, one source per interface header in
  # common-include/base/system. They are here rather than with the subsystem
  # each one reaches into because what they have in common -- a user mode
  # caller, pointers that have to be checked before they are touched, a negated
  # errno for a result -- matters more than what they call.
  'syscall/address_space.cpp',
  'syscall/channel.cpp',
  'syscall/console.cpp',
  'syscall/error.cpp',
  'syscall/handle.cpp',
  'syscall/pageset.cpp',
  'syscall/port.cpp',
  'syscall/process.cpp',
  'syscall/thread.cpp',
  'syscall/time.cpp',
  'syscall/vmar.cpp',
  'sync/lock.cpp',
  'sync/semaphore.cpp',
  'sync/spinlock.cpp',
)

kernel_c_sources = files(
  'runtime/aligned_alloc.c',
) + libunwind_c_sources

kernel_asm_sources = []

#############################################################
# Machine and architecture selection
#
# Exactly one machine directory is compiled, chosen by the `machine` option,
# and it names the architecture that goes with it. Adding a target means adding
# directories and one entry here rather than editing the source lists above --
# which is the whole point of the split.
#
# Each subdir appends to the four source lists. Meson runs a subdir() in the
# same variable scope, so `kernel_cpp_sources += files(...)` there does the
# right thing and the paths stay relative to the file that lists them.
#############################################################

machine = get_option('machine')

if machine == 'pc'
  arch = 'x86_64'
else
  error('Unknown machine: ' + machine)
endif

subdir('arch' / arch)
subdir('machine' / machine)

# libunwind builds with the kernel's own flags -- it is C and C++, and its .S
# files want the same assembler treatment -- so it joins these groups rather
# than getting an archive of its own. libc++ and libc++abi do need -std=gnu++23,
# so they are separate below.
kernel_cpp_sources += libunwind_cpp_sources
kernel_asm_sources += libunwind_asm_sources

#############################################################
# Object groups
#
# One static_library per distinct flag set, mirroring the old pattern rules.
# These archives are never linked by Meson -- they exist only so `ar` collects
# the objects for the real ld invocation below.
#############################################################

# dlmalloc defines malloc, free, calloc and realloc, and the drivers resolve
# them out of the kernel's dynamic symbol table at load time. Under
# -fvisibility=hidden they need to be told to stay visible.
#
# This was invisible until llvm-libc arrived, and not because anything about
# dlmalloc changed. musl's headers wrapped their declarations in
#     #pragma GCC visibility push(default)
# so every libc symbol picked up default visibility from the *declaration*, and
# the definitions here inherited it. llvm-libc's generated headers have no such
# pragma -- reasonably, since it is a workaround for exactly the situation this
# build is in. So the visibility now has to be asked for explicitly, and
# DLMALLOC_EXPORT is the knob dlmalloc documents for it ("DLMALLOC_EXPORT
# default: extern"), which keeps runtime/malloc.c a verbatim copy.
malloc_export = ['-DDLMALLOC_EXPORT=extern __attribute__((visibility("default")))']

# Makefile: $(CPP)/$(CC) $(kernel_flags) -I. -Iinclude $(kernel_include) -c
kernel_main = static_library(
  'kernel_main',
  # The generated dispatch table joins the portable sources; it is the kernel
  # side of common-include/base/system, and belongs with the handlers in
  # syscall/. The only architecture specific piece of the path is
  # arch/<arch>/syscall.cpp, which the subdir above contributes.
  kernel_cpp_sources + kernel_c_sources + [system_call_dispatch],
  # Ordering edge only: the generated llvm-libc headers are <string.h> and
  # friends for every translation unit here, and without this Ninja is free to
  # start compiling before hdrgen has run. Same hazard the asmoffsets.h comment
  # above describes, and the same fix.
  # acpica_acenv is the same kind of edge: kernel/include/private/kernel.h
  # includes acpi.h, and the -include in acpica_include has to exist first.
  # The generated system call headers are a third: <base/system/numbers.h> and
  # <base/system/kernel.h> are what every handler includes.
  sources: [libc_generated_headers, acpica_acenv, system_call_generated_headers],
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + acpica_include + malloc_export,
  cpp_args: c_flags + cxx_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + acpica_include,
)

#############################################################
# dlmalloc
#
# Its own archive so that the two flags below reach runtime/malloc.c and
# nothing else.
#
# USE_LOCKS=2 selects dlmalloc's user-defined lock, and the -include is what
# supplies it. The kernel runs allocations from several processors at once and
# preempts them, and dlmalloc with its default USE_LOCKS=0 is documented as not
# thread safe -- which showed up as the free lists being corrupted under load
# rather than as anything pointing at the heap.
#
# The header rather than a block of -D flags because a lock needs a type and a
# global as well as macros, and because runtime/malloc.c stays a verbatim copy
# of dlmalloc -- the same reason runtime/aligned_alloc.c is a separate file.
#############################################################
kernel_malloc = static_library(
  'kernel_malloc',
  files('runtime/malloc.c'),
  sources: libc_generated_headers,
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + malloc_export + [
    '-DUSE_LOCKS=2',
    '-include',
    kernel_src / 'include' / 'internal' / 'heap_lock.h',
  ],
)

#############################################################
# libc++ and libc++abi
#
# Their own archive, for two reasons.
#
# -std=gnu++23: upstream sets CXX_STANDARD 23 on both libraries, and their
# sources genuinely use it. The kernel proper stays on gnu++1z. This is the
# ordinary arrangement -- a distribution's libc++.a is built at C++23 and
# consumed by C++17 programs -- and not something the headers object to.
#
# The gnu rather than plain c++23 used to be load bearing: musl's features.h
# only enabled _BSD_SOURCE and _XOPEN_SOURCE when __STRICT_ANSI__ was absent, so
# a strict-ANSI dialect hid its entire POSIX surface and cost libc++ nanosleep,
# locale_t and uselocale. llvm-libc has no such gate, so this is now consistency
# with the rest of the build rather than a requirement.
#
# -D_LIBCXXABI_BUILDING_LIBRARY: new since the 2018 copy, which only knew
# _LIBCPP_BUILDING_LIBRARY and LIBCXX_BUILDING_LIBCXXABI. All three are needed;
# the first two switch the libraries into build-the-library mode, and the third
# is what libcxx/src/exception.cpp keys on to route std::exception through
# libc++abi rather than a fallback.
#
# -w: these are warning-clean against their own build flags, not against the
# kernel's -Wall on a freestanding target. Same treatment as kernel_libc.
#############################################################

# runtime/cxa_exception_storage.cpp is ours, but it belongs in this archive
# rather than kernel_main: it includes libc++abi's private headers and needs
# exactly the flags below. See the file for why it displaces the upstream one.
kernel_runtime = static_library(
  'kernel_runtime',
  libcxx_sources + libcxxabi_sources + files('runtime/cxa_exception_storage.cpp'),
  sources: libc_generated_headers,
  cpp_args: c_flags + kernel_flags + kernel_file_prefix + kernel_include + [
    '-std=gnu++23',
    '-w',
    '-D_LIBCXXABI_BUILDING_LIBRARY',
    # libc++'s sources include their own private headers by a path relative to
    # libcxx/src ("include/ryu/ryu.h", "include/refstring.h"), which upstream
    # supplies as target_include_directories(... PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}).
    '-I' + libcxx_src,
    '-I' + libcxxabi_src,
    # from_chars_floating_point.h includes <shared/fp_bits.h> from llvm-libc.
    # Upstream supplies it by linking the llvm-libc-common-utilities interface
    # target; here it is one -I.
    '-I' + llvm_libc_include,
  ],
)

#############################################################
# llvm-libc
#
# Replaces the kernel_musl archive that was built from kernel/stdc. The source
# list, the entry points and the flags all come from external/meson.build,
# which documents the choice of each.
#
# -std=gnu++23 for the same reason libc++ gets it: llvm-libc is C++ and upstream
# builds it at C++23. The gnu dialect is no longer load-bearing the way it was
# for musl -- there is no features.h gating POSIX behind __STRICT_ANSI__ any
# more -- but there is nothing to gain from diverging from upstream here.
#
# -w matches the treatment kernel_runtime already gets: this code
# is warning-clean against its own build flags, not against -Wall on a target
# its CMake does not know exists.
kernel_libc = static_library(
  'kernel_libc',
  libc_sources,
  sources: libc_generated_headers,
  cpp_args: c_flags + kernel_flags + kernel_file_prefix + kernel_include + libc_flags + [
    '-std=gnu++23',
    '-w',
  ],
)

# Makefile: $(AS) $(kernel_flags) -Iunwind -Iinclude
#
# The old build used `AS` here, which was built from preproc_flags rather than
# c_flags, so these six files were assembled WITHOUT -nostdlibinc -- leaving the
# host macOS /usr/include on the search path of a freestanding cross build. They
# now use c_flags like every other group. (-fvisibility=hidden comes along with
# it and is inert for assembly.)
kernel_asm_include = [
  '-I' + kernel_build,  # generated internal/asmoffsets.h lives here
  '-I' + libunwind_src,
  '-I' + kernel_src / 'include',
]

kernel_asm = static_library(
  'kernel_asm',
  kernel_asm_sources,
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_asm_include,
  # Forces asmoffsets.h to exist before any .S is assembled -- this is what
  # removes the old `make -j` race.
  sources: [asmoffsets],
)

#############################################################
# crt objects
#
# These must stay loose, unarchived, and in a fixed order around the archives:
# link.ld keys on *crtbegin.o(.ctors) and *crtend.o(.dtors).
#
# Makefile: crt/%.o: $(CC) $(kernel_flags) -c   -- note no -Iinclude/kernel_include.
#############################################################

clang_cmd = meson.get_compiler('c').cmd_array()[0]

crt_objects = []
foreach name : ['crti', 'crtbegin', 'crtend']
  crt_objects += custom_target(
    name + '.o',
    output: name + '.o',
    input: 'crt' / (name + '.c'),
    command: [clang_cmd, c_flags, kernel_flags, '-c', '@INPUT@', '-o', '@OUTPUT@'],
  )
endforeach

#############################################################
# kernel-lib: the stub shared object drivers link against
#
# Drivers are ELF shared objects that import kernel symbols; libKernel.so is an
# empty .so that satisfies the linker at driver-link time. The real kernel
# resolves them at load time, which is why the kernel itself is linked with -E.
#
# Makefile: ../kernel-lib/%S.o gets -fPIC and, notably, no $(kernel_flags).
#############################################################

crt_shared_objects = []
foreach name : ['crti', 'crtbegin', 'crtend']
  crt_shared_objects += custom_target(
    name + 'S.o',
    output: name + 'S.o',
    input: 'crt' / (name + '.c'),
    command: [clang_cmd, c_flags, '-fPIC', '-c', '@INPUT@', '-o', '@OUTPUT@'],
  )
endforeach

empty_object = custom_target(
  'empty.o',
  output: 'empty.o',
  input: 'crt/empty.c',
  command: [clang_cmd, c_flags, '-fPIC', '-c', '@INPUT@', '-o', '@OUTPUT@'],
)

libkernel_stub = custom_target(
  'libKernel.so',
  output: 'libKernel.so',
  input: empty_object,
  command: [cross_tools['ld'], '-shared', '@INPUT@', '-o', '@OUTPUT@'],
)

#############################################################
# Final link
#
# Makefile:
#   ld -L../kernel-lib -lKernel --hash-style=gnu -E -z max-page-size=0x1000 \
#      -Tlink.ld --eh-frame-hdr <crti crtbegin objects... crtend> -o Kernel
#
# The middle of that object list is now four archives, wrapped in
# --whole-archive so every member is pulled in exactly as loose objects were.
#############################################################

link_script = kernel_src / 'link.ld'

kernel_bin = custom_target(
  'Kernel',
  output: ['Kernel', 'Kernel.dbg'],
  input: [kernel_main, kernel_malloc, kernel_runtime, kernel_libc, kernel_asm],
  depends: [libkernel_stub] + crt_objects,
  depend_files: [link_script],
  build_by_default: true,
  command: [
    link_tool,
    '--ld',
    cross_tools['ld'],
    '--objcopy',
    cross_tools['objcopy'],
    '--output',
    '@OUTPUT0@',
    '--debug-output',
    '@OUTPUT1@',
    '--style',
    'kernel',
    '--',
    '-L',
    kernel_build,
    '-lKernel',
    '--hash-style=gnu',
    '-E',
    '-z',
    'max-page-size=0x1000',
    '-T',
    link_script,
    '--eh-frame-hdr',
    crt_objects[0],
    crt_objects[1],
    '--whole-archive',
    '@INPUT@',
    '--no-whole-archive',
    crt_objects[2],
  ],
)

# Index 0 is the stripped image, index 1 the separated debug info. Callers that
# want a single path must use these rather than kernel_bin, which expands to
# both outputs.
kernel_image = kernel_bin[0]
kernel_symbols = kernel_bin[1]
