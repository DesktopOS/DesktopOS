#############################################################
#   x86-64 architecture support
#
#   Everything here is specific to the instruction set: the mode transitions
#   and descriptor tables, the interrupt and exception plumbing, the page table
#   format, and the context switch. Nothing that is specific to a particular
#   board or its firmware belongs here -- that goes under kernel/machine/.
#############################################################

kernel_cpp_sources += files(
  'apic.cpp',
  'descriptor.cpp',
  'exception.cpp',
  'init.cpp',
  'interrupt.cpp',
  'paging.cpp',
  'processor.cpp',
  'pte.cpp',
  'syscall.cpp',
  'time.cpp',
)

# boot.S is the 32-bit entry point GRUB hands control to; the rest is 64-bit.
kernel_asm_sources += files(
  'boot.S',
  'debug.S',
  'kernel.S',
  'port.S',
  'startup.S',
)

#############################################################
# Generated offsets header
#
# asmoffsets.h is produced by compiling asmoffsets.cpp to assembly
# and extracting "-> symbol $value" markers. Under the old build this was a plain
# pattern-rule prerequisite of the .S rule, which made it a genuine race under
# `make -j`: nothing else ordered it before the assembler ran. Expressing it as
# a custom_target gives Ninja a real ordering edge.
#
# It is written only into the *build* tree. It describes structures whose layout
# is the architecture's, and only the .S files here read it, so it is
# <arch/asmoffsets.h> like the rest of them. Meson custom_target outputs cannot
# contain a path separator, so the target declares an "arch" *directory* as its
# output and tools/asmoffsets.py writes the header inside it.
#
# This target is declared here rather than in kernel/meson.build so that the
# directory it claims is build/kernel/arch/<arch>/arch/. Declared one level up
# it would claim build/kernel/arch, which is also where Meson keeps the build
# directory for this subdir() -- and `ninja -t clean` then refuses to remove a
# target output that is not empty.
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
  output: 'arch',
  input: 'asmoffsets.cpp',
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
    # This step reads the assembly it is about to throw away, and -flto makes
    # -S emit LLVM IR instead, which carries no "-> symbol $value" markers.
    # -fwhole-program-vtables has to come off with it: clang rejects it outright
    # without -flto.
    '-fno-lto',
    '-fno-whole-program-vtables',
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
