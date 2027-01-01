#############################################################
#   Devicetree machine support: QEMU's virt board and Apple's Macs
#
#   The firmware handoff and the devices these boards provide, as distinct
#   from the instruction set in kernel/arch/aarch64. There is no firmware
#   description service to call: everything the machine knows about itself it
#   reads out of the devicetree whose address the boot loader leaves in x0. See
#   kernel/arch/aarch64/README.md.
#############################################################

kernel_cpp_sources += devicetree_source + files(
  'boot_variables.cpp',
  'dart.cpp',
  'devices.cpp',
  'devicetree.cpp',
  'main.cpp',
  'power.cpp',
  'serial.cpp',
  'smmu_v3.cpp',
  'watchdog.cpp',
)
