#############################################################
#   PC machine support
#
#   The firmware handoff and the legacy devices that come with a PC, as
#   distinct from the instruction set in kernel/arch/x86_64. main.cpp is the
#   Multiboot2 entry point and owns everything GRUB tells the kernel about
#   memory and loaded modules; serial.cpp drives COM1 at 0x3f8, which is where
#   DbgPrintf output goes; console.cpp is VGA text mode at 0xb8000, which is
#   where printf goes, and which mirrors into serial.cpp.
#
#   ACPI belongs here for the same reason: it is what the PC's firmware
#   describes itself with. acpi.cpp is the two-phase bring-up the kernel calls,
#   acpi_os.cpp is ACPICA's OS services layer on top of the kernel's locks,
#   threads and mappings, and ACPICA itself compiles from the submodule.
#############################################################

kernel_cpp_sources += files(
  'acpi.cpp',
  'acpi_os.cpp',
  'console.cpp',
  'init.cpp',
  'main.cpp',
  'serial.cpp',
)

# acpica_sources comes from external/meson.build, which the root meson.build
# processes before this one. No archive of its own: kernel_main already carries
# acpica_include and already lists acpica_acenv as an ordering edge, because
# kernel/include/private/kernel.h includes acpi.h.
kernel_c_sources += acpica_sources
