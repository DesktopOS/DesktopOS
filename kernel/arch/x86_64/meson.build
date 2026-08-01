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
  'hyperspace_mapping.cc',
  'init.cc',
  'interrupt.cc',
  'paging.cc',
  'processor.cc',
  'pte.cc',
  'time.cc',
)

kernel_asm_sources += files(
  'debug.S',
  'kernel.S',
  'port.S',
  'startup.S',
)

# NASM, not the clang integrated assembler: this is the only file in the tree
# in Intel syntax with NASM directives, and it is the 32-bit entry point GRUB
# hands control to.
kernel_nasm_sources += files('boot.asm')
