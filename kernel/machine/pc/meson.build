# PC firmware and machine support: the UEFI handoff, ACPI/ACPICA services and
# port-0xe9 debug output. User-space drivers own the display. The EFI application
# that produces the handoff is built separately -- see the root meson.build and
# kernel/boot.md -- because it is a PE image for a different target.

kernel_cpp_sources += files(
  'acpi.cpp',
  'acpi_os.cpp',
  'debugcon.cpp',
  'devices.cpp',
  'firmware_tables.cpp',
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
