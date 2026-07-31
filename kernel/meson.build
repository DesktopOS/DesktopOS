#############################################################
#   Desktop Kernel
#
#   Ported from kernel/Makefile. The old build discovered sources with
#   $(shell find ...) and tracked headers by depending on *every* file under
#   kernel-include/, common-include/muon/ and kernel/include/ -- so any header
#   edit rebuilt ~700 objects, while edits under common-include/musl,
#   common-include/libcxx and kernel/stdc were not tracked at all. Sources are
#   now listed explicitly and Ninja tracks headers properly.
#############################################################

kernel_src = meson.current_source_dir()
kernel_build = meson.current_build_dir()

# Shared by every kernel translation unit (old Makefile: -I. -Iinclude).
kernel_local_include = [
  '-I' + kernel_src,
  '-I' + kernel_src / 'include',
]

# The old build ran the compiler from inside kernel/, so __FILE__ expanded to
# e.g. "boot/main.cpp". Meson compiles from the build directory and passes
# "../kernel/boot/main.cpp", which would otherwise show up in every serial debug
# line (kernel/debug/ uses __FILE__). Rewrite just the macro, not the debug info
# paths -- gdb and clangd still need the real ones.
kernel_file_prefix = ['-fmacro-prefix-map=../kernel/=']

#############################################################
# Generated offsets header
#
# asmoffsets.h is produced by compiling crt/asmoffsets.cpp to assembly and
# extracting "-> symbol $value" markers. Under the old build this was a plain
# pattern-rule prerequisite of the .S rule, which made it a genuine race under
# `make -j`: nothing else ordered it before the assembler ran. Expressing it as
# a custom_target gives Ninja a real ordering edge.
#
# It lands in the *build* tree. A stale generated copy is still committed at
# kernel/include/internal/asmoffsets.h, so the build directory must come first
# on the include path (see kernel_asm_include below) for the fresh one to win.
#############################################################

asmoffsets_h = custom_target(
  'asmoffsets.h',
  output: 'asmoffsets.h',
  input: 'crt/asmoffsets.cpp',
  command: [
    asmoffsets_tool,
    '--output', '@OUTPUT@',
    '--',
    meson.get_compiler('cpp').cmd_array()[0],
    c_flags, cxx_flags,
    '-no-integrated-as',
    kernel_local_include, kernel_include,
    '-S', '@INPUT@', '-o', '-',
  ],
)

# The generated header is included as <internal/asmoffsets.h>, so the directory
# that must be on the search path is the parent of an "internal" directory.
asmoffsets_dir = custom_target(
  'asmoffsets-include',
  output: 'internal',
  input: asmoffsets_h,
  command: [
    python, '-c',
    'import os, shutil, sys; os.makedirs(sys.argv[2], exist_ok=True); ' +
    'shutil.copy2(sys.argv[1], os.path.join(sys.argv[2], "asmoffsets.h"))',
    '@INPUT@', '@OUTPUT@',
  ],
)

#############################################################
# Source lists
#############################################################

subdir('stdc')

kernel_cpp_sources = files(
  'boot/main.cpp',
  'debug/init.cpp',
  'debug/serial.cpp',
  'io/DriverDatabase.cpp',
  'io/driver.cpp',
  'io/init.cpp',
  'io/interop.cpp',
  'kernel/InterruptProtection.cpp',
  'kernel/Timer.cpp',
  'kernel/apic.cpp',
  'kernel/descriptor.cpp',
  'kernel/dpc.cpp',
  'kernel/exception.cpp',
  'kernel/init.cpp',
  'kernel/interop.cpp',
  'kernel/interrupt.cpp',
  'kernel/panic.cpp',
  'kernel/processor.cpp',
  'kernel/time.cpp',
  'libcxx/algorithm.cpp',
  'libcxx/any.cpp',
  'libcxx/bind.cpp',
  'libcxx/chrono.cpp',
  'libcxx/condition_variable.cpp',
  'libcxx/debug.cpp',
  'libcxx/exception.cpp',
  'libcxx/future.cpp',
  'libcxx/hash.cpp',
  'libcxx/ios.cpp',
  'libcxx/locale.cpp',
  'libcxx/memory.cpp',
  'libcxx/mutex.cpp',
  'libcxx/new.cpp',
  'libcxx/optional.cpp',
  'libcxx/regex.cpp',
  'libcxx/shared_mutex.cpp',
  'libcxx/stdexcept.cpp',
  'libcxx/string.cpp',
  'libcxx/strstream.cpp',
  'libcxx/system_error.cpp',
  'libcxx/thread.cpp',
  'libcxx/typeinfo.cpp',
  'libcxx/utility.cpp',
  'libcxx/valarray.cpp',
  'libcxx/vector.cpp',
  'libcxxabi/abort_message.cpp',
  'libcxxabi/cxa_aux_runtime.cpp',
  'libcxxabi/cxa_default_handlers.cpp',
  'libcxxabi/cxa_demangle.cpp',
  'libcxxabi/cxa_exception.cpp',
  'libcxxabi/cxa_exception_storage.cpp',
  'libcxxabi/cxa_guard.cpp',
  'libcxxabi/cxa_handlers.cpp',
  'libcxxabi/cxa_personality.cpp',
  'libcxxabi/cxa_thread_atexit.cpp',
  'libcxxabi/cxa_unexpected.cpp',
  'libcxxabi/cxa_vector.cpp',
  'libcxxabi/cxa_virtual.cpp',
  'libcxxabi/fallback_malloc.cpp',
  'libcxxabi/private_typeinfo.cpp',
  'libcxxabi/stdlib_exception.cpp',
  'libcxxabi/stdlib_new_delete.cpp',
  'libcxxabi/stdlib_stdexcept.cpp',
  'libcxxabi/stdlib_typeinfo.cpp',
  'memory/HyperspaceMapping.cpp',
  'memory/PageDatabaseEntry.cpp',
  'memory/Pte.cpp',
  'memory/init.cpp',
  'memory/interop.cpp',
  'memory/paging.cpp',
  'memory/physical.cpp',
  'memory/pool.cpp',
  'object/Object.cpp',
  'object/init.cpp',
  'process/Process.cpp',
  'process/Thread.cpp',
  'process/init.cpp',
  'runtime/ElfExecutable.cpp',
  'runtime/exception.cpp',
  'sync/Lock.cpp',
  'sync/Semaphore.cpp',
  'sync/Spinlock.cpp',
  'unwind/Unwind-EHABI.cpp',
  'unwind/libunwind.cpp',
)

kernel_c_sources = files(
  'runtime/malloc.c',
  'unwind/Unwind-sjlj.c',
  'unwind/UnwindLevel1-gcc-ext.c',
  'unwind/UnwindLevel1.c',
)

kernel_asm_sources = files(
  'boot/startup.S',
  'debug/debug.S',
  'io/port.S',
  'kernel/kernel.S',
  'unwind/UnwindRegistersRestore.S',
  'unwind/UnwindRegistersSave.S',
)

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
  kernel_cpp_sources + kernel_c_sources,
  c_args: c_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include,
  cpp_args: c_flags + cxx_flags + kernel_flags + kernel_file_prefix + kernel_local_include + kernel_include,
)

# Makefile: stdc/%.o gets -w -Istdc/internal and, notably, no -Iinclude.
#
# The musl .s files are folded in here too. The old build assembled them with
# `As` (bare standard_flags) rather than `AS`, but clang treats .s as
# assembler-with-no-preprocessing, so the extra -D/-I/-w flags are inert.
kernel_musl = static_library(
  'kernel_musl',
  musl_c_sources + musl_asm_sources,
  c_args: c_flags + kernel_flags + kernel_file_prefix + [
    '-w',
    '-I' + kernel_src / 'stdc' / 'internal',
  ] + kernel_include,
)

# Makefile: $(AS) $(kernel_flags) -Iunwind -Iinclude
#
# Deliberately preserved oddity: this group uses preproc_flags, NOT c_flags, so
# these six files get neither -nostdlibinc nor -fvisibility=hidden and the host
# /usr/include stays on their search path. Faithful to the old build; worth
# revisiting separately.
kernel_asm_include = [
  '-I' + kernel_build,          # generated internal/asmoffsets.h wins ...
  '-I' + kernel_src / 'unwind',
  '-I' + kernel_src / 'include', # ... over the stale committed copy here
]

kernel_asm = static_library(
  'kernel_asm',
  kernel_asm_sources,
  c_args: preproc_flags + kernel_flags + kernel_file_prefix + kernel_asm_include,
  # Forces asmoffsets.h to exist before any .S is assembled -- this is what
  # removes the old `make -j` race.
  sources: [asmoffsets_dir],
)

# Makefile: nasm -f elf64 -Fdwarf  (Meson supplies -f elf64 from cpu_family)
kernel_nasm = static_library(
  'kernel_nasm',
  files('boot/boot.asm'),
  nasm_args: ['-Fdwarf'],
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
  input: [kernel_main, kernel_musl, kernel_asm, kernel_nasm],
  depends: [libkernel_stub] + crt_objects,
  depend_files: [link_script],
  build_by_default: true,
  command: [
    link_tool,
    '--ld', cross_tools['ld'],
    '--objcopy', cross_tools['objcopy'],
    '--output', '@OUTPUT0@',
    '--debug-output', '@OUTPUT1@',
    '--style', 'kernel',
    '--',
    '-L', kernel_build,
    '-lKernel',
    '--hash-style=gnu',
    '-E',
    '-z', 'max-page-size=0x1000',
    '-T', link_script,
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
