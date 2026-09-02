#############################################################
#   Desktop Virtio Library
#
#   The transport and the queue: what a virtio device looks like from a driver
#   whichever bus it is on, the modern PCI transport, and the split virtqueue
#   underneath both. Its headers are in user-include/virtio.
#
#   A library rather than three files each of five drivers compiled.
#   drivers/meson.build used to say to revisit this when there were three of
#   them; there are five.
#
#   It reaches libpci.so for the capability programming its PCI transport does,
#   and nothing else but the C++ and base libraries. No interface: a virtio
#   device is registers and a ring, and what the driver above answers over a
#   channel is the driver's own.
#############################################################

virtio_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
]

virtio_library = static_library(
  'virtio',
  files('transport.cpp', 'pci.cpp', 'queue.cpp'),
  # These make system calls, so the generated part of that interface has to be
  # written before they compile.
  sources: system_call_generated_headers,
  cpp_args: virtio_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

virtio_shared_library = custom_target(
  'libvirtio.so',
  output: ['libvirtio.so', 'libvirtio.so.dbg'],
  input: [
    virtio_library,
    pci_shared_library[0],
    cxx_shared_library[0],
    base_shared_library[0],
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

user_libraries += {'virtio': virtio_shared_library[0]}
user_library_schemas += {'virtio': []}
