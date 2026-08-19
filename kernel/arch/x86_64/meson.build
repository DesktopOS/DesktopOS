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
  'boot_tables.cpp',
  'context.cpp',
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
# kernel.S and startup.S are not here: they read the generated offsets and are
# assembled from the copies produced below.
kernel_asm_sources += files(
  'boot.S',
  'debug.S',
  'port.S',
)

#############################################################
# Generated offsets
#
# asmoffsets.h is produced by compiling asmoffsets.cpp to assembly and
# extracting "-> symbol $value" markers, which is how the assembly here learns
# where a structure keeps its members.
#
# The depfile is what makes the offsets track the structures they describe.
# asmoffsets.cpp is one line per member and almost never changes; the headers it
# takes offsetof against change constantly, and without the depfile Ninja has no
# reason to rerun this when one of them does.
#
# The values are then substituted into the assembly rather than included by it,
# which is what makes a layout change reach the assembler in the same build that
# regenerated them. tools/inline-offsets.py says what goes wrong otherwise; the
# short of it is that a generated header reaches an object file through an
# order-only edge, and an order-only edge never makes anything dirty.
#############################################################

asmoffsets = custom_target(
  'asmoffsets.h',
  output: 'asmoffsets.h',
  input: 'asmoffsets.cpp',
  depfile: 'asmoffsets.d',
  # The depfile keeps the offsets in step with the structures, but it exists
  # only once this has run, so on a clean build Ninja is free to start it before
  # hdrgen and the other generators have written the headers it includes. That
  # is a race rather than a failure: it fails when a header is half-written, and
  # succeeds on the rerun that follows. The libraries in kernel/meson.build take
  # the same three edges for the same reason.
  depends: [libc_generated_headers, acpica_acenv, system_call_generated_headers],
  command: [
    asmoffsets_tool,
    '--output',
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

foreach name : ['kernel', 'startup']
  kernel_asm_sources += custom_target(
    name + '.gen.S',
    output: name + '.gen.S',
    # The offsets are an ordinary input, so Ninja rebuilds this when they
    # change and the assembly that comes out of it changes with them.
    input: [name + '.S', asmoffsets],
    command: [
      inline_offsets_tool,
      '--input',
      '@INPUT0@',
      '--offsets',
      '@INPUT1@',
      '--output',
      '@OUTPUT@',
    ],
  )
endforeach
