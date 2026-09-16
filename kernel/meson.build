#############################################################
#   Desktop Kernel
#
#   Ported from kernel/Makefile. The old build discovered sources with
#   $(shell find ...) and tracked headers by depending on *every* file under
#   kernel-include/, common-include/desktop/ and kernel/include/ -- so any header
#   edit rebuilt ~700 objects, while edits under the vendored libc and libc++
#   copies were not tracked at all. Sources are now listed explicitly and Ninja
#   tracks headers properly. (kernel-include/ is gone; its contents are the
#   <kernel/...> half of kernel/include/.)
#############################################################

kernel_src = meson.current_source_dir()
kernel_build = meson.current_build_dir()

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
# Machine and architecture selection
#
# Exactly one machine directory and one arch directory are compiled. Both names
# are resolved in the top-level meson.build, which needs them before this file
# is entered because the flag groups are keyed on the architecture too; `arch`
# is the cross file's cpu_family and `machine` is the board. The subdir() calls
# that pull in the sources are further down, once the source lists exist; the
# names are used up here because they are also the include roots below.
#############################################################

# Kernel include roots: portable <kernel/...>, architecture <arch/...>, and board
# <machine/...>. Keep the source root off this path to avoid shadowing headers.
# Subsystem-private headers live beside their sources and use quoted includes.
kernel_local_include = [
  '-I' + kernel_src / 'include',
  '-I' + kernel_src / 'arch' / arch / 'include',
  '-I' + kernel_src / 'machine' / machine / 'include',
]

#############################################################
# Source lists
#############################################################

# Portable subsystems. Anything that is specific to the instruction set belongs
# under arch/, and anything specific to the board or its firmware belongs under
# machine/; both are appended by the subdir() calls below.
kernel_cpp_sources = boot_archive_source + device_table_source + lz4_source + files(
  'kernel/commandline.cpp',
  'kernel/console.cpp',
  'kernel/console_font.cpp',
  'kernel/debug.cpp',
  'kernel/dpc.cpp',
  'kernel/interop.cpp',
  'kernel/interrupt.cpp',
  'kernel/interrupt_protection.cpp',
  'kernel/interrupt_test.cpp',
  'kernel/panic.cpp',
  'kernel/random.cpp',
  'kernel/timer.cpp',
  'kernel/trace.cpp',
  'memory/address_space.cpp',
  'memory/compress.cpp',
  'memory/compress_test.cpp',
  'memory/init.cpp',
  'memory/interop.cpp',
  'memory/pageset.cpp',
  'memory/pager.cpp',
  'memory/pager_test.cpp',
  'memory/pageset_test.cpp',
  'memory/physical.cpp',
  'memory/physical_test.cpp',
  'memory/reclaim.cpp',
  'memory/reserve.cpp',
  'memory/pool.cpp',
  'memory/pool_test.cpp',
  'memory/vmar.cpp',
  'object/channel.cpp',
  'object/handle_table.cpp',
  'object/object.cpp',
  'object/observer.cpp',
  'object/port.cpp',
  'object/pressure.cpp',
  'object/system.cpp',
  'process/init.cpp',
  'process/loader.cpp',
  'process/process.cpp',
  'process/reaper.cpp',
  'process/thread.cpp',
  'process/wait_test.cpp',
  'runtime/boot_archive.cpp',
  'runtime/device_table.cpp',
  'runtime/elf_executable.cpp',
  'runtime/exception.cpp',
  'runtime/heap_test.cpp',
  'runtime/interop.cpp',
  'runtime/libc.cpp',
  'runtime/pthread.cpp',
  'runtime/syscall_shim.cpp',
  # The system call handlers, one source per interface header in
  # common-include/base/system. They are here rather than with the subsystem
  # each one reaches into because what they have in common -- a user mode
  # caller, pointers that have to be checked before they are touched, a negated
  # errno for a result -- matters more than what they call.
  'syscall/channel.cpp',
  'syscall/debug.cpp',
  'syscall/error.cpp',
  'syscall/futex.cpp',
  'syscall/handle.cpp',
  'syscall/interrupt.cpp',
  'syscall/ioport.cpp',
  'syscall/object.cpp',
  'syscall/pager.cpp',
  'syscall/pageset.cpp',
  'syscall/port.cpp',
  'syscall/process.cpp',
  'syscall/random.cpp',
  'syscall/resolve.cpp',
  'syscall/system.cpp',
  'syscall/thread.cpp',
  'syscall/timer.cpp',
  'syscall/trace.cpp',
  'syscall/time.cpp',
  'syscall/vmar.cpp',
  'sync/futex.cpp',
  'sync/semaphore.cpp',
  'sync/spinlock.cpp',
)

kernel_c_sources = files(
  'runtime/crt.c',
)

kernel_asm_sources = []

# The same three lists for upstream code that builds with the kernel's own
# flags, which is ACPICA and libunwind. They are separate only so that
# first_party_warning_flags can apply to the first-party archives and not to
# these: the flags each object is compiled with are otherwise identical, and the
# machine directory that wants ACPICA appends to these the way it appends to the
# others.
kernel_upstream_c_sources = []
kernel_upstream_cpp_sources = []
kernel_upstream_asm_sources = []

#############################################################
# Machine and architecture sources
#
# Adding a target means adding directories and one entry in the selection
# above rather than editing the source lists here -- which is the whole point
# of the split.
#
# Each subdir appends to the four source lists. Meson runs a subdir() in the
# same variable scope, so `kernel_cpp_sources += files(...)` there does the
# right thing and the paths stay relative to the file that lists them.
#############################################################

subdir('arch' / arch)
subdir('machine' / machine)

# libunwind builds with the kernel's own flags -- it is C and C++, and its .S
# files want the same assembler treatment -- so it joins the upstream groups
# rather than needing flags of its own. libc++ and libc++abi do need
# -std=gnu++23, so they are separate below.
kernel_upstream_cpp_sources += libunwind_cpp_sources
kernel_upstream_c_sources += libunwind_c_sources
kernel_upstream_asm_sources += libunwind_asm_sources

#############################################################
# Object groups
#
# One static_library per distinct flag set, mirroring the old pattern rules.
# These archives are never linked by Meson -- they exist only so `ar` collects
# the objects for the real ld invocation below.
#############################################################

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
  # acpica_acenv is the same kind of edge: kernel/include/kernel/acpi.h
  # includes acpi.h, and the -include in acpica_include has to exist first.
  # The generated system call headers are a third: <base/system/numbers.h> and
  # <base/system/kernel.h> are what every handler includes.
  sources: [libc_generated_headers, acpica_acenv, system_call_generated_headers],
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + acpica_include + first_party_warning_flags,
  cpp_args: c_flags + cxx_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + acpica_include + first_party_warning_flags,
)

# ACPICA and libunwind, compiled exactly as kernel_main is but without
# first_party_warning_flags. Both are warning clean under -Wall today and
# neither is code this tree can fix, so a warning from one is something to read
# rather than something that should stop the build.
kernel_upstream = static_library(
  'kernel_upstream',
  kernel_upstream_cpp_sources + kernel_upstream_c_sources,
  sources: [libc_generated_headers, acpica_acenv, system_call_generated_headers],
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + acpica_include,
  cpp_args: c_flags + cxx_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + acpica_include,
)

#############################################################
# Kernel heap
#############################################################
kernel_malloc = static_library(
  'kernel_malloc',
  files('runtime/slab_allocator.cpp'),
  sources: [libc_generated_headers, system_call_generated_headers],
  cpp_args: c_flags + cxx_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + first_party_warning_flags,
)

# Kernel libc++/libc++abi archives use upstream's C++23 dialect and runtime build
# macros. Keep upstream warnings separate from first-party warning policy.

kernel_runtime_flags = [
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
]

# runtime/cxa_exception_storage.cpp is ours, but it belongs with this archive
# rather than with kernel_main: it includes libc++abi's private headers and
# needs exactly these flags. See the file for why it displaces the upstream one.
#
# An archive of its own so that it is compiled with first_party_warning_flags
# instead of the -w below, which is there to silence upstream's warnings rather
# than ours. library/cxxabi does the same with thread_atexit.cpp.
kernel_runtime_port = static_library(
  'kernel_runtime_port',
  files('runtime/cxa_exception_storage.cpp'),
  sources: libc_generated_headers,
  cpp_args: c_flags + cxx_flags + kernel_flags + kernel_file_prefix + kernel_include + kernel_runtime_flags + first_party_warning_flags,
)

kernel_runtime = static_library(
  'kernel_runtime',
  libcxx_sources + libcxxabi_sources,
  sources: libc_generated_headers,
  cpp_args: c_flags + kernel_flags + kernel_file_prefix + kernel_include + [
    '-std=gnu++23',
    '-w',
  ] + kernel_runtime_flags,
)

# llvm-libc uses upstream's C++23 dialect. Its source list is in external/meson.build.
# Suppress warnings from external sources built with our target flags.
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
  '-I' + libunwind_src,
  '-I' + kernel_src / 'include',
  '-I' + kernel_src / 'arch' / arch / 'include',
]

kernel_asm = static_library(
  'kernel_asm',
  kernel_asm_sources,
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_asm_include + first_party_warning_flags,
)

# libunwind's, for the reason kernel_upstream exists.
kernel_upstream_asm = static_library(
  'kernel_upstream_asm',
  kernel_upstream_asm_sources,
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_asm_include,
)

#############################################################
# Final link
#
#   ld -z max-page-size=0x1000 -Tlink.ld --eh-frame-hdr <archives> -o Kernel
#
# The archives are wrapped in --whole-archive so every member is pulled in
# exactly as loose objects were.
#############################################################

# Per-architecture, because the script encodes where the kernel is mapped and
# loaded and which sections the code model produces: x86-64's -mcmodel=large
# gives it .ltext/.lrodata/.ldata/.lbss, which aarch64's small model does not
# emit at all.
link_script = kernel_src / 'arch' / arch / 'link.ld'

kernel_bin = custom_target(
  'Kernel',
  output: ['Kernel', 'Kernel.dbg'],
  input: [
    kernel_main,
    kernel_upstream,
    kernel_malloc,
    kernel_runtime_port,
    kernel_runtime,
    kernel_libc,
    kernel_asm,
    kernel_upstream_asm,
  ],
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
    '-z',
    'max-page-size=0x1000',
    '-T',
    link_script,
    '--eh-frame-hdr',
    '--gc-sections',
    # Nothing extends a kernel class after the link: the only ELF images the
    # kernel loads are processes, into address spaces of their own, and it has
    # carried no loadable drivers since they were removed.
    '--lto-whole-program-visibility',
    '--whole-archive',
    '@INPUT@',
    '--no-whole-archive',
  ],
)

# Index 0 is the stripped image, index 1 the separated debug info. Callers that
# want a single path must use these rather than kernel_bin, which expands to
# both outputs.
kernel_image = kernel_bin[0]
kernel_symbols = kernel_bin[1]
