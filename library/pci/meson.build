# Shared PCI helpers for memory/DMA enablement and MSI-X/MSI programming.
# Public headers are in user-include/pci.

pci_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
]

pci_shared_libraries = {}
foreach build, options : library_builds
  pci_library = static_library(
    options['prefix'] + 'pci',
    files('pci.cpp'),
    cpp_args: pci_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  pci_shared_library = custom_target(
    options['prefix'] + 'libpci.so',
    output: [options['prefix'] + 'libpci.so', options['prefix'] + 'libpci.so.dbg'],
    input: [pci_library, cxx_shared_library[0], base_shared_libraries[build][0]],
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
  pci_shared_libraries += {build: pci_shared_library}
endforeach
pci_shared_library = pci_shared_libraries['production']
user_libraries += {'pci': pci_shared_library[0]}
test_user_libraries += {'pci': pci_shared_libraries['test'][0]}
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
