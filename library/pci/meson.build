#############################################################
#   Desktop PCI Library
#
#   The small part every bus-mastering PCI driver otherwise gets subtly
#   differently wrong: enabling memory and DMA, finding MSI-X or MSI, and
#   programming one vector. Its header is in user-include/pci.
#
#   A library rather than a file each of six drivers compiled. It speaks no
#   interface and reaches nothing but the C++ library, which is why it is the
#   one object here with no schema in it and nothing below it but libc++ and
#   libbase.
#############################################################

pci_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
]

pci_library = static_library(
  'pci',
  files('pci.cpp'),
  cpp_args: pci_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

pci_shared_library = custom_target(
  'libpci.so',
  output: ['libpci.so', 'libpci.so.dbg'],
  input: [pci_library, cxx_shared_library[0], base_shared_library[0]],
  build_by_default: true,
  command: [
    link_tool,
    '--ld',
    cross_tools['ld'],
    '--objcopy',
    cross_tools['objcopy'],
    '--output',
    '@OUTPUT0@',
    '--debug-output',
    '@OUTPUT1@',
    '--style',
    'shared',
    '--',
    '-shared',
    '-soname',
    'libpci.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'pci': pci_shared_library[0]}
user_library_schemas += {'pci': []}

# Capability programming is pure memory and register layout, and is cheaper and clearer to exercise
# on the build machine than through a synthetic PCI function in every booted image.
pci_test = executable(
  'pci-test',
  files('pci_test.cpp', 'pci.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + src_root / 'user-include',
  ] + first_party_warning_flags,
)
test('PCI message interrupts', pci_test)
