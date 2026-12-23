#############################################################
#   Desktop Kernel
#
#   Sources are listed explicitly; Ninja tracks header dependencies.
#############################################################

kernel_src = meson.current_source_dir()
kernel_build = meson.current_build_dir()

# __FILE__, in every DbgPrintf line, names a kernel source from the kernel's directory:
# "machine/pc/main.cpp" rather than the "kernel/machine/pc/main.cpp" the top-level map would leave
# (meson.build's file_prefix_flags; these more specific maps win over it). The submodule entries do
# the same for the runtime libraries, so assert() and __libcpp_verbose_abort strings say
# "libcxx/locale.cpp"; the long paths measurably inflate .rodata. A source is named relative to the
# build directory or, through an absolute include path, by its absolute path, so each map is given
# in both forms. Debug data keeps the paths the top-level flags give it.
kernel_file_prefix = []
foreach root : [build_to_source + '/', meson.project_source_root() + '/']
  kernel_file_prefix += [
    '-fmacro-prefix-map=' + root + 'kernel/=',
    '-fmacro-prefix-map=' + root + 'external/llvm-project/libcxx/src/=libcxx/',
    '-fmacro-prefix-map=' + root + 'external/llvm-project/libcxxabi/src/=libcxxabi/',
    '-fmacro-prefix-map=' + root + 'external/llvm-project/libunwind/src/=libunwind/',
  ]
endforeach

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
  'guest/guest.cpp',
  'iommu/translation.cpp',
  'kernel/commandline.cpp',
  'kernel/console.cpp',
  'kernel/console_font.cpp',
  'kernel/debug.cpp',
  'kernel/dpc.cpp',
  'kernel/interop.cpp',
  'kernel/interrupt.cpp',
  'kernel/interrupt_protection.cpp',
  'kernel/interrupt_test.cpp',
  'kernel/layout.cpp',
  'kernel/lockup.cpp',
  'kernel/panic.cpp',
  'kernel/random.cpp',
  'kernel/clockpage.cpp',
  'kernel/sampling.cpp',
  'kernel/timer.cpp',
  'kernel/trace.cpp',
  'memory/account.cpp',
  'memory/address_space.cpp',
  'memory/compress.cpp',
  'memory/compress_test.cpp',
  'memory/guest_blocks.cpp',
  'memory/init.cpp',
  'memory/interop.cpp',
  'memory/pageset.cpp',
  'memory/pager.cpp',
  'memory/pager_test.cpp',
  'memory/pageset_test.cpp',
  'memory/physical.cpp',
  'memory/physical_test.cpp',
  'memory/reclaim.cpp',
  'memory/reclaim_test.cpp',
  'memory/reserve.cpp',
  'memory/slot_table.cpp',
  'memory/slot_table_test.cpp',
  'memory/use_test.cpp',
  'memory/pool.cpp',
  'memory/pool_test.cpp',
  'memory/range_test.cpp',
  'memory/vmar.cpp',
  'object/attention.cpp',
  'object/channel.cpp',
  'object/device.cpp',
  'object/event.cpp',
  'object/handle_table.cpp',
  'object/object.cpp',
  'object/observer.cpp',
  'object/port.cpp',
  'object/pressure.cpp',
  'object/system.cpp',
  'process/exception.cpp',
  'process/fair_test.cpp',
  'process/init.cpp',
  'process/largest_test.cpp',
  'process/loader.cpp',
  'process/placement.cpp',
  'process/placement_test.cpp',
  'process/priority_test.cpp',
  'process/process.cpp',
  'process/reaper.cpp',
  'process/thread.cpp',
  'process/wait_test.cpp',
  'process/wakeup_test.cpp',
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
  # caller, pointers that have to be checked before they are touched, an errno
  # for a result -- matters more than what they call.
  'syscall/arguments.cpp',
  'syscall/attention.cpp',
  'syscall/channel.cpp',
  'syscall/event.cpp',
  'syscall/exception.cpp',
  'syscall/debug.cpp',
  'syscall/device.cpp',
  'syscall/error.cpp',
  'syscall/futex.cpp',
  'syscall/guest.cpp',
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
  'sync/lockorder.cpp',
  'sync/semaphore.cpp',
  'sync/spinlock.cpp',
)

kernel_c_sources = files(
  'runtime/crt.c',
)

kernel_asm_sources = []

# The same three lists for upstream code that builds with the kernel's own
# flags, which is libunwind. They are separate only so that
# first_party_warning_flags can apply to the first-party archives and not to
# these: the flags each object is compiled with are otherwise identical, and a
# machine or architecture directory appends to these the way it appends to the
# others.
kernel_upstream_c_sources = []
kernel_upstream_cpp_sources = []
kernel_upstream_asm_sources = []

#############################################################
# Machine and architecture sources
#
# Adding a target means adding directories and one entry in the selection
# above, not editing the source lists here.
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
# One static_library per distinct flag set. Meson never links these; they only
# collect objects for the ld invocation below.
#
# The kernel's own code is compiled once per build mode, since only the test
# mode defines DBG (kernel_mode_flags in the top-level meson.build). The
# upstream libraries never test DBG, so one copy serves both.
#############################################################

# libunwind, compiled as kernel_main is but without first_party_warning_flags or
# the mode's flags. It is warning clean under -Wall today and is not
# code this tree can fix, so a warning from it is something to read rather than
# something that should stop the build.
kernel_upstream = static_library(
  'kernel_upstream',
  kernel_upstream_cpp_sources + kernel_upstream_c_sources,
  sources: [libc_generated_headers, system_call_generated_headers],
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include,
  cpp_args: c_flags + cxx_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include,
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
# Suppress warnings from external sources built with our target flags. Freestanding, as llvm-libc
# builds itself, which also keeps its memcpy and the rest from being compiled into calls to
# themselves.
kernel_libc = static_library(
  'kernel_libc',
  libc_sources,
  sources: libc_generated_headers,
  cpp_args: c_flags + kernel_flags + kernel_file_prefix + kernel_include + libc_flags + [
    '-std=gnu++23',
    '-ffreestanding',
    '-w',
  ],
)

# Assembly uses c_flags like every other group, so -nostdlibinc keeps host
# headers off the search path. (-fvisibility=hidden has no effect on assembly.)
kernel_asm_include = [
  '-I' + libunwind_src,
  '-I' + kernel_src / 'include',
  '-I' + kernel_src / 'arch' / arch / 'include',
]

# libunwind's, for the reason kernel_upstream exists.
kernel_upstream_asm = static_library(
  'kernel_upstream_asm',
  kernel_upstream_asm_sources,
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_asm_include,
)

#############################################################
# Final link
#
#   ld -pie -z max-page-size=0x1000 -Tlink.ld --eh-frame-hdr <archives> -o Kernel
#
# The archives are wrapped in --whole-archive so every member is pulled in
# exactly as loose objects were.
#
# The image is a static position-independent executable, linked where it runs
# with aslr=0, which boot relocates itself to run elsewhere (kernel/layout.md).
# Its relocations are packed as DT_RELR, with each one's linked value written in
# place (--apply-dynamic-relocs) so the image is already correct at its link
# address, where boot runs it before relocating. link-and-split.py refuses an
# image with any relocation boot does not apply.
#############################################################

# Per-architecture, because the script encodes where the kernel is linked and
# loaded.
link_script = kernel_src / 'arch' / arch / 'link.ld'

kernel_images = {}
foreach mode : build_modes
  kernel_main = static_library(
    'kernel_main_' + mode,
    # The generated dispatch table joins the portable sources; it is the kernel
    # side of common-include/base/system, and belongs with the handlers in
    # syscall/. The only architecture specific piece of the path is
    # arch/<arch>/syscall.cpp, which the subdir above contributes.
    kernel_cpp_sources + kernel_c_sources + [system_call_dispatch],
    # Ordering edge only: the generated llvm-libc headers are <string.h> and
    # friends for every translation unit here, and without this Ninja is free to
    # start compiling before hdrgen has run. Same hazard the asmoffsets.h comment
    # in the arch directory describes, and the same fix.
    # The generated system call headers are a second: <base/system/numbers.h> and
    # <base/system/kernel.h> are what every handler includes.
    sources: [libc_generated_headers, system_call_generated_headers],
    c_args: c_flags + kernel_mode_flags[mode] + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + first_party_warning_flags,
    cpp_args: c_flags + kernel_mode_flags[mode] + cxx_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + first_party_warning_flags,
  )

  # The kernel heap.
  kernel_malloc = static_library(
    'kernel_malloc_' + mode,
    files('runtime/slab_allocator.cpp'),
    sources: [libc_generated_headers, system_call_generated_headers],
    cpp_args: c_flags + kernel_mode_flags[mode] + cxx_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include + first_party_warning_flags,
  )

  kernel_asm = static_library(
    'kernel_asm_' + mode,
    kernel_asm_sources + kernel_offset_asm_sources[mode],
    c_args: c_flags + kernel_mode_flags[mode] + kernel_flags + kernel_file_prefix + kernel_asm_include + first_party_warning_flags,
  )

  kernel_bin = custom_target(
    mode + '-Kernel',
    output: [mode + '-Kernel', mode + '-Kernel.dbg'],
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
      '-pie',
      '--no-dynamic-linker',
      '-z',
      'pack-relative-relocs',
      '--apply-dynamic-relocs',
      '-z',
      'max-page-size=0x1000',
      '-T',
      link_script,
      '--eh-frame-hdr',
      '--gc-sections',
      # Nothing extends a kernel class after the link: the kernel only loads
      # processes, into their own address spaces, and has no loadable drivers.
      '--lto-whole-program-visibility',
      '--whole-archive',
      '@INPUT@',
      '--no-whole-archive',
    ],
  )

  # Index 0 is the stripped image, index 1 the separated debug info, which stays
  # in the build directory for tools/faults.py and lldb.
  kernel_images += {mode: kernel_bin[0]}
endforeach

