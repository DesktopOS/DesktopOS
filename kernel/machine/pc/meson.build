# PC firmware and machine support: the UEFI handoff, the fixed-format firmware
# tables the machine cannot start without, and port-0xe9 debug output.
# User-space drivers own the display, and the Acpi service owns the namespace,
# the interpreter and everything built on them -- see services/acpi/acpi.md. The
# EFI application that produces the handoff is built separately -- see the root
# meson.build and kernel/boot.md -- because it is a PE image for a different
# target.

kernel_cpp_sources += files(
  'amd_vi.cpp',
  'boot_variables.cpp',
  'chipset.cpp',
  'debugcon.cpp',
  'firmware_tables.cpp',
  'firmware_tables_test.cpp',
  'init.cpp',
  'main.cpp',
  'panic_record.cpp',
  'panic_variables.cpp',
  'power.cpp',
  'runtime_services.cpp',
  'vt_d.cpp',
  'watchdog.cpp',
)
