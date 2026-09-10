# Driver declarations. Device Manager matches manifest `devices` entries;
# the top-level Programs and archive rules build and package these services.

program_sources += {
  'NullDriver': files('nulldriver/nulldriver.cpp'),
  # Two programs over one bus, for the reason the USB pair below are two: the controller is what
  # publishes a port and the ATA command set is what makes what is on one a disk, and those are
  # different device classes to the Device Manager.
  'Ahci': files('ahci/ahci.cpp'),
  'AtaDisk': files('ahci/atadisk.cpp'),
  'PciBus': files('pcibus/pcibus.cpp'),
  'Xhci': files('xhci/xhci.cpp', 'xhci/ring.cpp'),
  'UsbStorage': files('usbstorage/usbstorage.cpp'),
  # Two programs over one report parser, for the same reason the two virtio input
  # drivers are two programs: a keyboard and a pointer are the same interface class
  # on the same bus, so which of them takes an interface is decided by reading what
  # the device says it reports and not by its identifiers.
  'UsbKeyboard': files(
    'usbhid/usbkeyboard.cpp',
    'usbhid/interface.cpp',
    'usbhid/report.cpp',
  ),
  'UsbPointer': files(
    'usbhid/usbpointer.cpp',
    'usbhid/interface.cpp',
    'usbhid/report.cpp',
  ),
  'VirtioEntropy': files('virtioentropy/virtioentropy.cpp'),
  'VirtioBlock': files('virtioblock/virtioblock.cpp'),
  # The command layout is a file of its own, so that what the device reads is one
  # thing to get right and the order the commands go in is another -- the split
  # services/fatfs keeps between fat.cpp and the code that awaits.
  'FirmwareFb': files('firmwarefb/firmwarefb.cpp'),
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
  'Ahci': ['pci'],
  'Xhci': ['pci'],
  'VirtioEntropy': ['virtio'],
  'VirtioBlock': ['virtio'],
  'VirtioGpu': ['virtio'],
  'VirtioKeyboard': ['virtio'],
  'VirtioPointer': ['virtio'],
}

capnp_schemas += {
  'ata': 'drivers/ata.capnp',
  'entropy': 'drivers/entropy.capnp',
  'block': 'drivers/block.capnp',
  'display': 'drivers/display.capnp',
  'keyboard': 'drivers/keyboard.capnp',
  'pointer': 'drivers/pointer.capnp',
  'usb': 'drivers/usb.capnp',
}

program_schemas += {
  'NullDriver': ['device', 'service_registry', 'logger'],
  'Ahci': ['device', 'ata', 'service_registry', 'logger'],
  'AtaDisk': ['device', 'ata', 'block', 'service_registry', 'logger'],
  'PciBus': ['device', 'service_registry', 'logger'],
  'Xhci': ['device', 'usb', 'service_registry', 'logger'],
  'UsbStorage': ['device', 'usb', 'block', 'service_registry', 'logger'],
  'UsbKeyboard': ['device', 'usb', 'keyboard', 'service_registry', 'logger'],
  'UsbPointer': ['device', 'usb', 'pointer', 'service_registry', 'logger'],
  'VirtioEntropy': ['device', 'entropy', 'service_registry', 'logger'],
  'VirtioBlock': ['device', 'block', 'service_registry', 'logger'],
  'FirmwareFb': ['device', 'display', 'service_registry', 'logger'],
  'VirtioGpu': ['device', 'display', 'service_registry', 'logger'],
  'VirtioKeyboard': ['device', 'keyboard', 'service_registry', 'logger'],
  'VirtioPointer': ['device', 'pointer', 'service_registry', 'logger'],
}

service_programs += [
  'NullDriver',
  'Ahci',
  'AtaDisk',
  'PciBus',
  'Xhci',
  'UsbStorage',
  'UsbKeyboard',
  'UsbPointer',
  'VirtioEntropy',
  'VirtioBlock',
  'FirmwareFb',
  'VirtioGpu',
  'VirtioKeyboard',
  'VirtioPointer',
]

service_manifests += files(
  'nulldriver/nulldriver.json',
  'ahci/ahci.json',
  'ahci/atadisk.json',
  'pcibus/pcibus.json',
  'xhci/xhci.json',
  'usbstorage/usbstorage.json',
  'usbhid/usbkeyboard.json',
  'usbhid/usbpointer.json',
  'virtioentropy/virtioentropy.json',
  'virtioblock/virtioblock.json',
  'firmwarefb/firmwarefb.json',
  'virtiogpu/virtiogpu.json',
  'virtiokeyboard/virtiokeyboard.json',
  'virtiopointer/virtiopointer.json',
)
