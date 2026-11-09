# Virtio transports and split virtqueues. PCI transport uses libpci;
# individual drivers define their own RPC interfaces.

virtio_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
]

virtio_shared_libraries = {}
foreach build, options : library_builds
  virtio_library = static_library(
    options['prefix'] + 'virtio',
    files('transport.cpp', 'pci.cpp', 'queue.cpp'),
    # These make system calls, so the generated part of that interface has to be
    # written before they compile.
    sources: system_call_generated_headers,
    cpp_args: virtio_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  virtio_shared_library = custom_target(
    options['prefix'] + 'libvirtio.so',
    output: [options['prefix'] + 'libvirtio.so', options['prefix'] + 'libvirtio.so.dbg'],
    input: [
      virtio_library,
      pci_shared_libraries[build][0],
      cxx_shared_library[0],
      base_shared_libraries[build][0],
    ],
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
      'libvirtio.so',
      '--no-undefined',
      '--whole-archive',
      '@INPUT0@',
      '--no-whole-archive',
      '@INPUT1@',
      '@INPUT2@',
      '@INPUT3@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )
  virtio_shared_libraries += {build: virtio_shared_library}
endforeach
virtio_shared_library = virtio_shared_libraries['production']
user_libraries += {'virtio': virtio_shared_library[0]}
test_user_libraries += {'virtio': virtio_shared_libraries['test'][0]}
user_library_schemas += {'virtio': []}
user_library_requires += {'virtio': ['pci']}

virtio_pci_test = executable(
  'virtio-pci-test',
  files('pci_test.cpp', 'pci.cpp', '../pci/pci.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'common-include',
    '-I' + src_root / 'user-include',
  ] + first_party_warning_flags,
)
test('virtio PCI shared memory', virtio_pci_test)
