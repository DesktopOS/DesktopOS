#############################################################
#   PC machine support
#
#   The firmware handoff and the legacy devices that come with a PC, as
#   distinct from the instruction set in kernel/arch/x86_64. main.cpp is the
#   Multiboot2 entry point and owns everything GRUB tells the kernel about
#   memory and loaded modules; debugcon.cpp is the one character QEMU's debug
#   console at port 0xe9 takes, which is where everything the kernel emits
#   goes. There is no console here any more: the display belongs to user space,
#   and what a program prints reaches it rather than the kernel. See
#   services/output.md.
#
#   ACPI belongs here for the same reason: it is what the PC's firmware
#   describes itself with. acpi.cpp is the two-phase bring-up the kernel calls,
#   acpi_os.cpp is ACPICA's OS services layer on top of the kernel's locks,
#   threads and mappings, and ACPICA itself compiles from the submodule.
#############################################################

kernel_cpp_sources += files(
  'acpi.cpp',
  'acpi_os.cpp',
  'debugcon.cpp',
  'devices.cpp',
  'init.cpp',
  'main.cpp',
)

# acpica_sources comes from external/meson.build, which the root meson.build
# processes before this one. It goes in the upstream group rather than the
# first-party one, which is what keeps -Werror off it; kernel/meson.build
# compiles that group with the same acpica_include and the same acpica_acenv
# ordering edge, which kernel/include/kernel/acpi.h needs because it includes
# acpi.h.
kernel_upstream_c_sources += acpica_sources
