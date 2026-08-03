#############################################################
#   Desktop Core Library
#
#   The system call interface as user mode sees it, plus the process entry
#   point. A program calls desktop::write; nothing outside this directory knows
#   how the trap is made or which registers carry the arguments.
#
#   It is a static archive today and programs link the whole of it in. The
#   kernel cannot load anything else yet: Process::load rejects everything but
#   ET_EXEC and ignores PT_DYNAMIC and PT_INTERP, and the dynamic linker in
#   kernel/runtime/elf_executable.cc resolves against the kernel, so it is not
#   the one that would run here. Keeping the system call stubs private is what
#   makes the eventual shared build a change to this file rather than to every
#   program.
#############################################################

# _start and the system call stubs are the only architecture specific pieces.
# The directory goes on the include path rather than being reached by a relative
# include, so that adding an architecture is a directory and nothing else.
desktop_arch = host_machine.cpu_family()

desktop_library_flags = user_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
  '-I' + meson.current_source_dir() / 'arch' / desktop_arch,
]

desktop_library = static_library(
  'desktop',
  files(
    'arch' / desktop_arch / 'start.S',
    'console.cc',
    'process.cc',
    'runtime.cc',
    'string.cc',
  ),
  c_args: desktop_library_flags,
  cpp_args: desktop_library_flags + user_cxx_flags,
  pic: false,
)
