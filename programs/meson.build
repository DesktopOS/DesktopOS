#############################################################
#   Desktop Programs
#
#   User mode programs. Unlike kernel/ and drivers/, this has no Makefile
#   ancestor: the programs/ directory in the tree is 32-bit code that predates
#   the current system call interface by well over a decade and is not built.
#   Only the entries listed below are.
#
#   A program is a statically linked ET_EXEC image that imports nothing. It gets
#   none of kernel_include: it does not see kernel headers, libc++, or llvm-libc,
#   because from the kernel's side of the trap it is just an image with an entry
#   point.
#############################################################

# No -fPIC and no -mcmodel=large: the image is loaded at the address it was
# linked for, so ordinary small-model, absolute addressing is what it wants.
# -fno-stack-protector because there is no thread pointer set up to hold a
# canary -- fs is whatever it was, and reading through it would fault.
program_c_args = standard_flags + [
  '-ffreestanding',
  '-nostdlibinc',
  '-fno-pic',
  '-fno-stack-protector',
  '-fmacro-prefix-map=../programs/=',
  # For <desktop/syscall.h>, which is the only thing here a program shares with
  # the kernel. It is deliberately plain C and includes nothing, because the
  # rest of common-include assumes a C library that a program does not have.
  '-I' + src_root / 'common-include',
]

# The link address. It has to be page aligned, comfortably above zero so that a
# null dereference still faults, and inside the lower half.
program_load_address = '0x400000'

programs = {'Init': 'init/init.c'}

program_bin_map = {}
program_bins = []

foreach name, source : programs
  lib = static_library(
    'program_' + name,
    files(source),
    c_args: program_c_args,
    pic: false,
  )

  # ld defaults its entry point to the symbol _start, which is what the programs
  # define, so -e is not needed.
  target = custom_target(
    name,
    output: [name, name + '.dbg'],
    input: lib,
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
      'program',
      '--',
      '-z',
      'max-page-size=0x1000',
      '-Ttext',
      program_load_address,
      '--whole-archive',
      '@INPUT@',
      '--no-whole-archive',
    ],
  )

  program_bins += target[0]
  program_bin_map += {name: target[0]}
endforeach
