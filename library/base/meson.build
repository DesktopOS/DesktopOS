#############################################################
#   Desktop Base Library
#
#   Everything a user mode program links against: the C library, the system
#   call interface as user mode sees it, and the process entry point.
#
#   mlibc is archived into this library rather than sitting beside it, so that a
#   program links one thing and so that the eventual shared build makes the C
#   library shared with it. The port mlibc needs -- abi-bits, the sysdep
#   implementations, crt1 and the entry point -- is in mlibc/ below, in the
#   shape a sysdeps directory has upstream; mlibc's own sources and the flags
#   they are compiled with come from external/meson.build.
#
#   Everything a program can call is desktop::base, whether it is written here
#   or generated: a call that has nothing to add over the trap is the generated
#   stub itself, and one that has -- write and exit both go through the C
#   library so that buffered output and atexit handlers survive -- is a source
#   beside this file. Either way nothing outside this directory knows how the
#   trap is made or which registers carry the arguments.
#
#   It is a static archive today and programs link the whole of it in. The
#   kernel cannot load anything else yet: Process::load rejects everything but
#   ET_EXEC and ignores PT_DYNAMIC and PT_INTERP, and the dynamic linker in
#   kernel/runtime/elf_executable.cpp resolves against the kernel, so it is not
#   the one that would run here. Keeping the system call stubs private is what
#   makes the eventual shared build a change to this file rather than to every
#   program.
#############################################################

# _start and the system call stubs are the only architecture specific pieces.
# The directory goes on the include path rather than being reached by a relative
# include, so that adding an architecture is a directory and nothing else.
base_arch = host_machine.cpu_family()

base_library_flags = user_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
  '-I' + meson.current_source_dir() / 'arch' / base_arch,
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
  pic: false,
)

mlibc_libc_library = static_library(
  'mlibc_libc',
  mlibc_source_groups['libc'],
  c_args: mlibc_libc_c_flags,
  cpp_args: mlibc_libc_flags,
  pic: false,
)

mlibc_math_library = static_library(
  'mlibc_math',
  mlibc_source_groups['math'],
  c_args: mlibc_musl_flags,
  pic: false,
)

mlibc_regex_library = static_library(
  'mlibc_regex',
  mlibc_source_groups['regex'],
  c_args: mlibc_musl_flags,
  pic: false,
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
  '-I' + meson.current_source_dir() / 'arch' / base_arch,
  '-I' + src_root / 'common-include',
  '-I' + generated_include,
  '-I' + src_root / 'user-include',
  '-fmacro-prefix-map=../library/=',
]

# crt1.S is assembly, which Meson passes c_args; the rest is C++.
base_port_flags = base_port_c_flags + user_cxx_flags

base_port_library = static_library(
  'base_port',
  files(
    'mlibc/crt1.S',
    'mlibc/entry.cpp',
    'mlibc/sysdeps.cpp',
  ),
  # sysdeps.cpp calls the system call interface, so the generated part of it has
  # to be written before this compiles.
  sources: system_call_generated_headers,
  c_args: base_port_c_flags,
  cpp_args: base_port_flags,
  pic: false,
)

base_library = static_library(
  'base',
  files(
    'console.cpp',
    'executor.cpp',
    'memory.cpp',
    'new.cpp',
    'process.cpp',
      # The generated stubs need no ordering edge of the kind base_port_library gets
      # below: the headers they include come out of the same target they do, so
      # Ninja cannot compile them before it has run it.
  ) + [system_call_stubs],
  c_args: base_library_flags,
  cpp_args: base_library_flags + user_cxx_flags,
  link_whole: [
    base_port_library,
    mlibc_rtld_library,
    mlibc_libc_library,
    mlibc_math_library,
    mlibc_regex_library,
  ],
  pic: false,
)
