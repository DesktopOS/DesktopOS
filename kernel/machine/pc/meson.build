#############################################################
#   PC machine support
#
#   The firmware handoff and the legacy devices that come with a PC, as
#   distinct from the instruction set in kernel/arch/x86_64. main.cc is the
#   Multiboot2 entry point and owns everything GRUB tells the kernel about
#   memory and loaded modules; serial.cc drives COM1 at 0x3f8, which is where
#   DbgPrintf output goes.
#############################################################

kernel_cpp_sources += files(
  'init.cc',
  'main.cc',
  'serial.cc',
)
