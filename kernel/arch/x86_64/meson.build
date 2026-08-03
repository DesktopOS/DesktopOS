#############################################################
#   x86-64 architecture support
#
#   Everything here is specific to the instruction set: the mode transitions
#   and descriptor tables, the interrupt and exception plumbing, the page table
#   format, and the context switch. Nothing that is specific to a particular
#   board or its firmware belongs here -- that goes under kernel/machine/.
#############################################################

kernel_cpp_sources += files(
  'apic.cc',
  'descriptor.cc',
  'exception.cc',
  'init.cc',
  'interrupt.cc',
  'paging.cc',
  'processor.cc',
  'pte.cc',
  'time.cc',
)

# boot.S is the 32-bit entry point GRUB hands control to; the rest is 64-bit.
kernel_asm_sources += files(
  'boot.S',
  'debug.S',
  'kernel.S',
  'port.S',
  'startup.S',
)
