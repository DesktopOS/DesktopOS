#############################################################
#   Desktop Drivers
#
#   A driver is a service whose manifest also names the devices it drives. It
#   is packed, started and reached exactly as any other service is -- what
#   makes it a driver is the `devices` key the Device Manager reads, and not
#   anything about how it is built or where it lives.
#
#   Declarations only. The Programs section of the top-level meson.build
#   compiles and links what is named here, and the Boot archive section packs
#   it into /Desktop/Services beside the rest.
#############################################################

program_sources += {
  'NullDriver': files('nulldriver/nulldriver.cpp') + base_log_source,
  'PciBus': files('pcibus/pcibus.cpp') + base_log_source,
  'Xhci': files('xhci/xhci.cpp', 'xhci/ring.cpp', 'pci/pci.cpp') + base_log_source,
  'UsbStorage': files('usbstorage/usbstorage.cpp') + base_log_source,
  # The transport and the queue are files of the driver's rather than a library
  # of their own, the way the Loader keeps its ELF work in files of its own.
  # There is one virtio driver; when there are three, a shared object in the
  # boot archive is the question to ask, and this is a few hundred lines until
  # then.
  'VirtioEntropy': files(
    'virtioentropy/virtioentropy.cpp',
    'virtio/transport.cpp',
    'virtio/pci.cpp',
    'pci/pci.cpp',
    'virtio/queue.cpp',
  ) + base_log_source,
  'VirtioBlock': files(
    'virtioblock/virtioblock.cpp',
    'virtio/transport.cpp',
    'virtio/pci.cpp',
    'pci/pci.cpp',
    'virtio/queue.cpp',
  ) + base_log_source,
  # The command layout is a file of its own, so that what the device reads is one
  # thing to get right and the order the commands go in is another -- the split
  # services/filesystem keeps between fat.cpp and the code that awaits.
  'VirtioGpu': files(
    'virtiogpu/virtiogpu.cpp',
    'virtio/transport.cpp',
    'virtio/pci.cpp',
    'pci/pci.cpp',
    'virtio/queue.cpp',
  ) + base_log_source,
  'VirtioKeyboard': files(
    'virtiokeyboard/virtiokeyboard.cpp',
    'virtio/transport.cpp',
    'virtio/pci.cpp',
    'pci/pci.cpp',
    'virtio/queue.cpp',
  ) + base_log_source,
  # A second driver for the same device id. Which of the two takes a virtio input
  # device is decided by asking it what it can produce, not by the id: a keyboard
  # and a tablet are both pci:1af4:1052, so each declines what the other is for.
  'VirtioPointer': files(
    'virtiopointer/virtiopointer.cpp',
    'virtio/transport.cpp',
    'virtio/pci.cpp',
    'pci/pci.cpp',
    'virtio/queue.cpp',
  ) + base_log_source,
}

capnp_schemas += {
  'entropy': 'drivers/entropy.capnp',
  'block': 'drivers/block.capnp',
  'display': 'drivers/display.capnp',
  'keyboard': 'drivers/keyboard.capnp',
  'pointer': 'drivers/pointer.capnp',
  'usb': 'drivers/usb.capnp',
}

program_schemas += {
  'NullDriver': ['device', 'service_registry', 'logger'],
  'PciBus': ['device', 'service_registry', 'logger'],
  'Xhci': ['device', 'usb', 'service_registry', 'logger'],
  'UsbStorage': ['device', 'usb', 'block', 'service_registry', 'logger'],
  'VirtioEntropy': ['device', 'entropy', 'service_registry', 'logger'],
  'VirtioBlock': ['device', 'block', 'service_registry', 'logger'],
  'VirtioGpu': ['device', 'display', 'service_registry', 'logger'],
  'VirtioKeyboard': ['device', 'keyboard', 'service_registry', 'logger'],
  'VirtioPointer': ['device', 'pointer', 'service_registry', 'logger'],
}

service_programs += [
  'NullDriver',
  'PciBus',
  'Xhci',
  'UsbStorage',
  'VirtioEntropy',
  'VirtioBlock',
  'VirtioGpu',
  'VirtioKeyboard',
  'VirtioPointer',
]

service_manifests += files(
  'nulldriver/nulldriver.json',
  'pcibus/pcibus.json',
  'xhci/xhci.json',
  'usbstorage/usbstorage.json',
  'virtioentropy/virtioentropy.json',
  'virtioblock/virtioblock.json',
  'virtiogpu/virtiogpu.json',
  'virtiokeyboard/virtiokeyboard.json',
  'virtiopointer/virtiopointer.json',
)

# Capability programming is pure memory/register layout and is cheaper and clearer to exercise on
# the build machine than through a synthetic PCI function in every booted image.
pci_test = executable(
  'pci-test',
  files('pci/pci_test.cpp', 'pci/pci.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'pci',
  ] + first_party_warning_flags,
)
test('PCI message interrupts', pci_test)
