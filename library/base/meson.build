#############################################################
#   Desktop Base Library
#
#   The bottom of user space: the C library, the system call interface as user
#   mode sees it, and the process entry point. It depends on nothing but the
#   kernel, and what it exports is a C ABI, so a language that is not C++ can
#   reach the system through it. The C++ half of the base system is beside it in
#   library/base-cpp, and depends on this.
#
#   mlibc is archived into this library rather than sitting beside it, so that a
#   program links one thing and so that the eventual shared build makes the C
#   library shared with it. The port mlibc needs -- abi-bits, the sysdep
#   implementations, crt1 and the entry point -- is in mlibc/ below, in the
#   shape a sysdeps directory has upstream; mlibc's own sources and the flags
#   they are compiled with come from external/meson.build.
#
#   What this exports is the __desktop_ entry points: one per system call,
#   generated into stubs.cpp, plus the process reservation in memory.cpp. They
#   have C linkage and register-width arguments, so reaching the system needs
#   neither a C++ compiler nor this build's name mangling. The desktop::base
#   names a program writes are inline wrappers over them, in the headers, and
#   cost nothing at the boundary.
#
#   Only what owns state is a source here. Everything whose whole body is a cast
#   or a forward to the C library -- write, exit, allocate, release -- is inline
#   beside its declaration in user-include, because a definition in this archive
#   would be a second symbol that exists only to reach the first.
#
#   Either way nothing outside this directory knows how the trap is made or
#   which registers carry the arguments.
#
#   operator new and delete are library/cxx's, from libc++abi. mlibc references
#   the sized delete for the deleting destructors its own cxxabi emits, so this
#   archive is not self contained in a static link and resolves that reference
#   from the C++ library above it. Making it self contained needs mlibc's hidden
#   placeholders, which only work once there is a shared object boundary for
#   hidden to mean something across; see external/meson.build.
#
#   It is a static archive today and programs link the whole of it in. The
#   kernel cannot load anything else yet: Process::load rejects everything but
#   ET_EXEC and ignores PT_DYNAMIC and PT_INTERP, and the dynamic linker in
#   kernel/runtime/elf_executable.cpp resolves against the kernel, so it is not
#   the one that would run here. Keeping the system call stubs private is what
#   makes the eventual shared build a change to this file rather than to every
#   program.
#############################################################

# _start, the thread trampoline and the system call stubs are the only
# architecture specific pieces, and all three live in arch/<cpu_family>/ so that
# adding an architecture is a directory and nothing else. The stubs are a header
# and are reached by putting that directory on the include path rather than by a
# relative include, for the same reason.
base_arch = host_machine.cpu_family()
base_arch_dir = meson.current_source_dir() / 'arch' / base_arch

base_library_flags = user_flags + user_visibility_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
  '-I' + base_arch_dir,
]

# mlibc is built in four groups because upstream builds it in four groups, each
# with its own flags. They are separate static libraries only for that reason:
# link_whole below folds every object into the base archive, so what a program
# links is still one library.
mlibc_rtld_library = static_library(
  'mlibc_rtld',
  mlibc_source_groups['rtld'],
  c_args: mlibc_rtld_c_flags,
  cpp_args: mlibc_rtld_flags,
  pic: true,
)

mlibc_libc_library = static_library(
  'mlibc_libc',
  mlibc_source_groups['libc'],
  c_args: mlibc_libc_c_flags,
  cpp_args: mlibc_libc_flags,
  pic: true,
)

mlibc_math_library = static_library(
  'mlibc_math',
  mlibc_source_groups['math'],
  c_args: mlibc_musl_flags,
  pic: true,
)

mlibc_regex_library = static_library(
  'mlibc_regex',
  mlibc_source_groups['regex'],
  c_args: mlibc_musl_flags,
  pic: true,
)

# The port. Compiled with the C library's flags rather than the base library's,
# because as far as the compiler is concerned it is part of mlibc: it reaches
# mlibc's internal headers, which a program never sees. The arch directory and
# common-include are added on top, for the system call stubs and the interface
# they implement.
#
# user-include is there too, and is the one thing here a program also sees. The
# C library's heap comes out of the same reservation base/memory.h hands a
# program, so that malloc and desktop::base::allocate are the same memory rather
# than two arenas that happen to be in one address space.
base_port_c_flags = mlibc_libc_c_flags + [
  '-I' + base_arch_dir,
  '-I' + src_root / 'common-include',
  '-I' + generated_include,
  '-I' + src_root / 'user-include',
  '-fmacro-prefix-map=../library/=',
]

# crt1.S is assembly, which Meson passes c_args; the rest is C++.
base_port_flags = base_port_c_flags + user_cxx_flags

mimalloc_flags = [
  '-I' + mimalloc / 'include',
  '-I' + mimalloc / 'include' / 'mimalloc',
  '-I' + mimalloc / 'src',
  '-DMI_BUILD_RELEASE=1',
  '-DMI_DEBUG=0',
  '-DMI_SECURE=0',
  '-DMI_GUARDED=0',
  '-DMI_PADDING=0',
  '-include',
  meson.current_source_dir() / 'mlibc' / 'mimalloc_config.h',
  '-include',
  meson.project_build_root() / 'external' / 'mimalloc-prim.h',
]

# The OS primitives mimalloc calls out to, which are ours. Split out of the
# archive below for the reason library/cxxabi splits thread_atexit.cpp out of
# its own: it is first party, so first_party_warning_flags applies, and
# upstream's sources are in the same flag set but not held to it.
mimalloc_port_library = static_library(
  'mimalloc_port',
  files('mlibc/mimalloc_prim.c'),
  sources: [system_call_generated_headers, mimalloc_prim_overlay],
  c_args: base_port_c_flags + mimalloc_flags + first_party_warning_flags,
  pic: true,
)

mimalloc_library = static_library(
  'mimalloc',
  mimalloc_sources,
  link_whole: [mimalloc_port_library],
  sources: [system_call_generated_headers, mimalloc_prim_overlay],
  c_args: base_port_c_flags + mimalloc_flags,
  cpp_args: base_port_flags + mimalloc_flags,
  pic: true,
)

# thread_entry.S is in this library rather than in the start-up archive with
# crt1.S, even though both are where something begins: the Clone sysdep takes its
# address, so it has to be in the same library as the sysdep. A thread is
# something the C library makes, and a program is not.
#
# tlsdesc.S is here because it has to be in libbase.so: what calls it is compiled
# into every object the loader binds, and what fills in the pointer to it is the
# loader, which finds it by name in whatever it has loaded.
base_port_library = static_library(
  'base_port',
  files(
    'mlibc/malloc.cpp',
    'mlibc/mimalloc_platform.cpp',
    'mlibc/sysdeps.cpp',
    'mlibc/thread.cpp',
  ) + [base_arch_dir / 'thread_entry.S', base_arch_dir / 'tlsdesc.S'],
  # These call the system call interface, so the generated part of it has to be
  # written before they compile.
  sources: system_call_generated_headers,
  c_args: base_port_c_flags + first_party_warning_flags,
  cpp_args: base_port_flags + first_party_warning_flags,
  pic: true,
)

# Process start-up, which belongs to the image being started rather than to the
# C library. _start is the entry point of a program and __mlibc_entry calls main,
# so neither can be inside a shared object: a library that referred to main would
# be one that only linked into a program that had one.
#
# A program links this and the C library does not contain it, which is the
# arrangement crt1.o has anywhere. mlibc's rtld group goes with it rather than
# into the archive, for the same reason and one more: built MLIBC_STATIC_BUILD it
# is the start-up path __dlapi_enter runs inside the program, and it recompiles
# a set of mlibc's internal sources with its own flags -- so a shared object
# taking both it and the C library whole would have two of each of them.
base_startup_library = static_library(
  'base_startup',
  files('mlibc/entry.cpp') + [base_arch_dir / 'crt1.S'],
  sources: system_call_generated_headers,
  c_args: base_port_c_flags + first_party_warning_flags,
  cpp_args: base_port_flags + first_party_warning_flags,
  pic: true,
)

# The same, for a program that is linked dynamically rather than statically.
#
# It replaces both base_startup_library and mlibc's rtld: there is no interpreter
# in a dynamic program here, because the loader binds every relocation from
# outside the process before it runs. What is left is what can only happen
# inside -- the thread control block, the constructors, and dl_iterate_phdr --
# and the calls the C library expects a dynamic linker to answer.
#
# crt1.S is in both archives rather than an archive of its own. _start is a
# handful of instructions, and a program links one of these or the other and
# never both.
base_dynamic_library = static_library(
  'base_dynamic',
  files('mlibc/dynamic.cpp') + [base_arch_dir / 'crt1.S'],
  sources: system_call_generated_headers,
  c_args: base_port_c_flags + first_party_warning_flags,
  cpp_args: base_port_flags + first_party_warning_flags,
  pic: true,
)

base_library = static_library(
  'base',
  files(
    'entropy.cpp',
    'files.cpp',
    'spawn.cpp',
    'log.cpp',
    'memory.cpp',
    'process.cpp',
    'signal.cpp',
    'trace.cpp',
  ) + [system_call_stubs],
  # stubs.cpp needs no edge of its own -- Ninja cannot compile a file it has still
  # to generate -- but the three sources above do. They include the system call
  # headers without being generated from them, so nothing ordered them after the
  # generator and Ninja was free to compile them first, against whatever calls.h
  # the last configuration left behind.
  sources: system_call_generated_headers,
  c_args: base_library_flags + first_party_warning_flags,
  cpp_args: base_library_flags + user_cxx_flags + first_party_warning_flags,
  link_whole: [
    base_port_library,
    cxxabi_library,
    mimalloc_library,
    mlibc_libc_library,
    mlibc_math_library,
    mlibc_regex_library,
  ],
  pic: true,
)

#############################################################
# The shared object
#
# Built from the same objects as the archive above, which is what -fPIC on the
# libraries buys: there is no second compilation of mlibc here, only a second
# link.
#
# Nothing loads it yet. It is built so that it is known to link, and so that the
# loader has something to read out of the boot archive when it is written.
#
# --no-undefined is deliberately not passed, and this is the one library where
# that is true. What it has left undefined is the interface mlibc expects a
# dynamic linker to provide -- the __dlapi_ family, __rtld_allocateTcb and
# mlibc::tcb_available_flag -- plus the compiler-rt complex-multiply helpers
# that nothing in this build supplies. That set is the loader's contract rather
# than a link error, so it is written down (see the plan) rather than forced to
# zero by giving this library something below it to resolve against.
#
# base_startup_library is deliberately absent: see above.
#############################################################

base_version_script = meson.current_source_dir() / 'base.map'

base_shared_library = custom_target(
  'libbase.so',
  output: ['libbase.so', 'libbase.so.dbg'],
  input: [base_library, compiler_rt_library],
  depend_files: files('base.map'),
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
    'shared',
    '--',
    '-shared',
    '-soname',
    'libbase.so',
    '--version-script',
    base_version_script,
    # The C library is what a program resolves against, so all of it is here
    # whether or not anything in this link refers to it.
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    # Not taken whole: a link needs the two or three builtins it refers to and
    # not the hundred and sixty it does not.
    '@INPUT1@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)
