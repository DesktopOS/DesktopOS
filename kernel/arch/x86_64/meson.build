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
