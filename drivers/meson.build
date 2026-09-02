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
  'NullDriver': files('nulldriver/nulldriver.cpp'),
  'PciBus': files('pcibus/pcibus.cpp'),
  'Xhci': files('xhci/xhci.cpp', 'xhci/ring.cpp'),
  'UsbStorage': files('usbstorage/usbstorage.cpp'),
  'VirtioEntropy': files('virtioentropy/virtioentropy.cpp'),
  'VirtioBlock': files('virtioblock/virtioblock.cpp'),
  # The command layout is a file of its own, so that what the device reads is one
  # thing to get right and the order the commands go in is another -- the split
  # services/fatfs keeps between fat.cpp and the code that awaits.
  'VirtioGpu': files('virtiogpu/virtiogpu.cpp'),
  'VirtioKeyboard': files('virtiokeyboard/virtiokeyboard.cpp'),
  # A second driver for the same device id. Which of the two takes a virtio input
  # device is decided by asking it what it can produce, not by the id: a keyboard
  # and a tablet are both pci:1af4:1052, so each declines what the other is for.
  'VirtioPointer': files('virtiopointer/virtiopointer.cpp'),
}

# The transport, the queue and the capability programming are libraries in
# library/virtio and library/pci. They were a set of files each driver compiled,
# with a note here saying to ask about a shared object when there were three
# virtio drivers; there are five, and libvirtio.so is the answer. Xhci takes the
# PCI half alone, being the one bus-mastering driver that is not virtio.
program_libraries += {
  'Xhci': ['pci'],
  'VirtioEntropy': ['virtio'],
  'VirtioBlock': ['virtio'],
  'VirtioGpu': ['virtio'],
  'VirtioKeyboard': ['virtio'],
  'VirtioPointer': ['virtio'],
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
