#############################################################
#   PC machine support
#
#   The firmware handoff and the legacy devices that come with a PC, as
#   distinct from the instruction set in kernel/arch/x86_64. main.cpp is the
#   Multiboot2 entry point and owns everything GRUB tells the kernel about
#   memory and loaded modules; serial.cpp drives COM1 at 0x3f8, which is where
#   DbgPrintf output goes; console.cpp is VGA text mode at 0xb8000, which is
#   where printf goes, and which mirrors into serial.cpp.
#############################################################

kernel_cpp_sources += files(
  'console.cpp',
  'init.cpp',
  'main.cpp',
  'serial.cpp',
)
