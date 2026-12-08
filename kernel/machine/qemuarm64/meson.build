#############################################################
#   QEMU virt machine support
#
#   The firmware handoff and the devices the virt board provides, as distinct
#   from the instruction set in kernel/arch/aarch64. There is no firmware
#   description service to call: everything this machine knows about itself it
#   reads out of the devicetree whose address QEMU leaves in x0. See
#   kernel/arch/aarch64/README.md.
#############################################################

kernel_cpp_sources += files(
  'boot_variables.cpp',
  'devices.cpp',
  'devicetree.cpp',
  'main.cpp',
  'power.cpp',
  'serial.cpp',
  'smmu_v3.cpp',
)
