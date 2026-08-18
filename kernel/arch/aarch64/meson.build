#############################################################
#   aarch64 architecture support
#
#   Everything here is specific to the instruction set: the exception level
#   descent and the vector table, the page table format, the interrupt
#   protection level, and the context switch. Nothing that is specific to a
#   particular board or its firmware belongs here -- that goes under
#   kernel/machine/.
#
#   Under construction. The port is being brought up one subsystem at a time,
#   and this file grows a source at a time with it; see README.md for what is
#   present and what is not.
#############################################################

kernel_cpp_sources += files(
  'boot_tables.cpp',
  'paging.cpp',
  'processor.cpp',
  'time.cpp',
)

kernel_asm_sources += files(
  'start.S',
)
