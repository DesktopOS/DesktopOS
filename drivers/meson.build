# Driver declarations. Device Manager matches manifest `devices` entries;
# the top-level Programs and archive rules build and package these services.

# OpenBSD's 802.11 stack and the compatibility layer under it. See drivers/wireless.md.
subdir('wireless')

# The Bluetooth driver and Sapphire, Pigweed's host stack under it. See drivers/bluetooth.md.
subdir('bluetooth')

program_sources += {
  # Two programs over one bus, for the reason the USB pair below are two: the controller is what
  # publishes a port and the ATA command set is what makes what is on one a disk, and those are
  # different device classes to the Device Manager.
  #
  # block/buffers.cpp is the memory a driver lends its callers to transfer through; see
  # drivers/block.capnp. AtaDisk lends what Ahci allocates, so only the controller maps them.
  'Ahci': files('ahci/ahci.cpp', 'block/buffers.cpp'),
  'AtaDisk': files('ahci/atadisk.cpp'),
  'Nvme': files('nvme/nvme.cpp', 'nvme/controller.cpp', 'block/buffers.cpp'),
  'PciBus': files('pcibus/pcibus.cpp') + device_table_source,
  'Xhci': files('xhci/xhci.cpp', 'xhci/ring.cpp', 'xhci/configuration.cpp'),
  'UsbStorage': files('usbstorage/usbstorage.cpp', 'block/buffers.cpp'),
  # The HID transport for USB, which publishes each HID interface as a HID device for the class
  # drivers below and for programs; see drivers/i2c.md#hid-devices. hid/functions.cpp serves each
  # function for every HID transport.
  'UsbHid': files('usbhid/usbhid.cpp', 'usbhid/interface.cpp', 'hid/report.cpp', 'hid/functions.cpp'),
  # audio/input.cpp is the recording half every sound driver serves the same way.
  'Hda': files('hda/hda.cpp', 'hda/commands.cpp', 'audio/input.cpp'),
  'VirtioSound': files('virtiosound/virtiosound.cpp', 'audio/input.cpp'),
  'VirtioEntropy': files('virtioentropy/virtioentropy.cpp'),
  # A TPM 2.0 on either of the TCG's interfaces, whose commands Lock builds; see drivers/tpm.md.
  'Tpm': files('tpm/tpm.cpp', 'tpm/crb.cpp', 'tpm/fifo.cpp', 'firmware/firmware.cpp'),
  'VirtioBlock': files('virtioblock/virtioblock.cpp', 'block/buffers.cpp'),
  # The ethernet class half, shared by every ethernet driver: connections, frame path ownership
  # and the pool. See drivers/ethernet.md.
  'VirtioNet': files('virtionet/virtionet.cpp', 'ethernet/device.cpp'),
  'Rtl8168': files('rtl8168/rtl8168.cpp', 'ethernet/device.cpp'),
  # CDC Ethernet adapters on USB, ECM and NCM; ntb.cpp is NCM's transfer blocks.
  'UsbEthernet': files(
    'usbethernet/usbethernet.cpp',
    'usbethernet/ntb.cpp',
    'ethernet/device.cpp',
    'usb/client.cpp',
  ),
  # Cameras of the USB Video Class; uvc.cpp is what they describe and negotiate.
  'UsbVideo': files('usbvideo/usbvideo.cpp', 'usbvideo/uvc.cpp', 'usb/client.cpp'),
  # Sound devices of the USB Audio Class; uac.cpp is what they describe and the arithmetic of their
  # packets. audio/output.cpp is the playback half.
  'UsbAudio': files(
    'usbaudio/usbaudio.cpp',
    'usbaudio/uac.cpp',
    'audio/input.cpp',
    'audio/output.cpp',
    'usb/client.cpp',
  ),
  # The command layout is a separate file, so what the device reads and the order of operations are
  # separate concerns, the split services/fatfs keeps between fat.cpp and the code that awaits.
  'FirmwareFb': files('firmwarefb/firmwarefb.cpp'),
  'VirtioGpu': files('virtiogpu/virtiogpu.cpp'),
  'VirtioKeyboard': files('virtiokeyboard/virtiokeyboard.cpp'),
  # A second driver for the same device ID. Which one takes a virtio input device is decided by
  # asking what it can produce, since a keyboard and a tablet are both pci:1af4:1052; each declines
  # the other's devices.
  'VirtioPointer': files('virtiopointer/virtiopointer.cpp'),
  # A bus for its named ports, each published for the driver of what is on it.
  'VirtioConsole': files('virtioconsole/virtioconsole.cpp'),
  # Class drivers for HID devices any transport publishes; see drivers/i2c.md#hid-devices.
  # hid/contactdevice.cpp reads a touchpad's or a touchscreen's function for the first two.
  'HidTouchpad': files('hidtouchpad/hidtouchpad.cpp', 'hid/report.cpp', 'hid/contacts.cpp', 'hid/contactdevice.cpp'),
  'HidTouchscreen': files(
    'hidtouchscreen/hidtouchscreen.cpp',
    'hid/report.cpp',
    'hid/contacts.cpp',
    'hid/contactdevice.cpp',
  ),
  'HidPointer': files('hidpointer/hidpointer.cpp', 'hid/report.cpp', 'hid/pointer.cpp'),
  'HidKeyboard': files('hidkeyboard/hidkeyboard.cpp', 'hid/report.cpp', 'hid/keyboard.cpp'),
}

# The transport, the queue and the capability programming are shared libraries, libvirtio.so and
# libpci.so, built from library/virtio and library/pci. Native PCI drivers use the PCI half.
program_libraries += {
  'Ahci': ['pci'],
  'Nvme': ['pci'],
  'Xhci': ['pci'],
  'Hda': ['pci'],
  'Rtl8168': ['pci'],
  'VirtioSound': ['virtio'],
  'VirtioEntropy': ['virtio'],
  'VirtioBlock': ['virtio'],
  'VirtioNet': ['virtio'],
  'VirtioGpu': ['virtio'],
  'VirtioKeyboard': ['virtio'],
  'VirtioPointer': ['virtio'],
  'VirtioConsole': ['virtio'],
}

# The native GPU service, which a GPU driver serves through a backend of its own: the Gpu interface's
# connections, contexts, resources and timelines, and the vdrm framing both native-context protocols
# use. See drivers/gpuservice/README.md.
gpuservice_sources = files(
  'gpuservice/connections.cpp',
  'gpuservice/progress.cpp',
  'gpuservice/server.cpp',
  'gpuservice/usage.cpp',
  'gpuservice/vdrm.cpp',
)

# Mesa's headers for a native GPU context's protocol, which drivers include rather than copy so
# they cannot disagree with the client library on a layout. amdgpu/include holds the one header
# drm.h expects that mlibc names differently.
native_context_flags = [
  '-I' + meson.current_source_dir() / 'amdgpu' / 'include',
  '-I' + src_root / 'external' / 'mesa' / 'src',
  '-I' + src_root / 'external' / 'mesa' / 'include',
  '-I' + src_root / 'external' / 'mesa' / 'include' / 'drm-uapi',
]

# The PS/2 drivers, x86-64 only: an 8042 is reached through I/O ports, and the virt board has no I/O
# space. Three drivers over one bus, as with the AHCI pair: the controller owns two serial ports,
# and what is on each is a keyboard or a pointer, two device classes that are not the controller's.
# Which driver takes a port is decided by asking the device, as with the pairs above.
ps2_drivers = arch == 'x86_64'

if ps2_drivers
  program_sources += {
    'I8042': files('i8042/i8042.cpp'),
    'Ps2Keyboard': files('ps2/ps2keyboard.cpp', 'ps2/port.cpp'),
    'Ps2Mouse': files('ps2/ps2mouse.cpp', 'ps2/port.cpp'),
  }

  program_schemas += {
    'I8042': ['device', 'ps2', 'service_registry', 'logger'],
    'Ps2Keyboard': ['device', 'ps2', 'keyboard', 'service_registry', 'logger'],
    'Ps2Mouse': ['device', 'ps2', 'pointer', 'service_registry', 'logger'],
  }

  service_programs += ['I8042', 'Ps2Keyboard', 'Ps2Mouse']
  package_manifests += files(
    'i8042/i8042.json',
    'ps2/ps2keyboard.json',
    'ps2/ps2mouse.json',
  )
endif

# The drivers of an Apple laptop: its SSD and its SMC, which are coprocessors (drivers/README.md), and
# its display, its keyboard and touchpad, with the pin controllers and SPI controllers they are behind
# (drivers/i2c.md#spi). AppleSound is its headphone jack and AppleAop the processor its microphones
# are behind (drivers/audio.md#a-macs-sound). Its PCIe host is PciBus's, but for bringing up the
# ports. Its USB-C ports are AppleUsb's to bring up as AppleTypeC, over AppleI2c, says what is in
# them, and their controllers Xhci's (drivers/README.md#a-macs-usb-c-ports).
if arch == 'aarch64'
  program_sources += {
    'PciBus': program_sources['PciBus'] + files(
      'firmware/firmware.cpp',
      'firmware/pins.cpp',
      'pcibus/appleports.cpp',
      'registers/registers.cpp',
    ),
    'AppleAop': files(
      'admac/admac.cpp',
      'admac/recording.cpp',
      'appleaop/appleaop.cpp',
      'appleaop/endpoint.cpp',
      'appleaop/microphones.cpp',
      'audio/input.cpp',
      'registers/companion.cpp',
      'registers/memory.cpp',
      'registers/registers.cpp',
      'rtkit/coprocessor.cpp',
      'rtkit/protocol.cpp',
      'rtkit/rings.cpp',
    ),
    'AppleDcp': files(
      'appledcp/accelerator.cpp',
      'appledcp/appledcp.cpp',
      'appledcp/attributes.cpp',
      'appledcp/calls.cpp',
      'appledcp/engine.cpp',
      'appledcp/hdmi.cpp',
      'appledcp/port.cpp',
      'appledcp/screen.cpp',
      'appledcp/services.cpp',
      'applephy/mapped.cpp',
      'applephy/phy.cpp',
      'firmware/firmware.cpp',
      'firmware/pins.cpp',
      'registers/companion.cpp',
      'registers/memory.cpp',
      'registers/registers.cpp',
      'rtkit/coprocessor.cpp',
      'rtkit/protocol.cpp',
      'rtkit/rings.cpp',
    ),
    'AppleGpio': files('applegpio/applegpio.cpp'),
    'AppleGpu': files(
      'applegpu/applegpu.cpp',
      'applegpu/client.cpp',
      'applegpu/compute.cpp',
      'applegpu/gpu.cpp',
      'applegpu/memory.cpp',
      'applegpu/mmu.cpp',
      'applegpu/native.cpp',
      'applegpu/pagetable.cpp',
      'applegpu/queue.cpp',
      'applegpu/render.cpp',
      'applegpu/tiler.cpp',
      'registers/companion.cpp',
      'registers/registers.cpp',
      'rtkit/coprocessor.cpp',
      'rtkit/protocol.cpp',
    ) + gpuservice_sources,
    'AppleI2c': files('applei2c/applei2c.cpp', 'firmware/firmware.cpp', 'firmware/pins.cpp'),
    'AppleNvme': files(
      '../services/volumes/guidtable.cpp',
      'applenvme/applenvme.cpp',
      'applenvme/guard.cpp',
      'block/buffers.cpp',
      'nvme/controller.cpp',
      'registers/companion.cpp',
      'registers/registers.cpp',
      'rtkit/coprocessor.cpp',
      'rtkit/protocol.cpp',
    ),
    'AppleSmc': files(
      'applesmc/applesmc.cpp',
      'applesmc/controller.cpp',
      'applesmc/keys.cpp',
      'registers/companion.cpp',
      'registers/registers.cpp',
      'rtkit/coprocessor.cpp',
      'rtkit/protocol.cpp',
    ),
    'AppleSound': files(
      'admac/admac.cpp',
      'admac/recording.cpp',
      'applesound/amplifier.cpp',
      'applesound/applesound.cpp',
      'applesound/clock.cpp',
      'applesound/jack.cpp',
      'applesound/port.cpp',
      'applesound/speakers.cpp',
      'audio/input.cpp',
      'audio/output.cpp',
      'speakers/heat.cpp',
      'speakers/protection.cpp',
      'firmware/firmware.cpp',
      'firmware/pins.cpp',
      'registers/companion.cpp',
      'registers/memory.cpp',
      'registers/registers.cpp',
    ),
    'AppleSpi': files('applespi/applespi.cpp', 'firmware/firmware.cpp', 'firmware/pins.cpp'),
    'AppleSpiHid': files(
      'applespihid/applespihid.cpp',
      'applespihid/protocol.cpp',
      'firmware/firmware.cpp',
      'hid/report.cpp',
      'hid/functions.cpp',
    ),
    'AppleTypeC': files('appletypec/appletypec.cpp', 'firmware/firmware.cpp'),
    'AppleUsb': files(
      'applephy/mapped.cpp',
      'applephy/phy.cpp',
      'appleusb/appleusb.cpp',
      'appleusb/core.cpp',
      'firmware/firmware.cpp',
      'registers/registers.cpp',
    ),
  }
  program_schemas += {
    'AppleAop': ['device', 'devicetree', 'audio', 'service_registry', 'logger'],
    'AppleDcp': [
      'device',
      'devicetree',
      'gpio',
      'gpu',
      'display',
      'acpi',
      'power',
      'service_registry',
      'logger',
    ],
    'AppleGpio': ['device', 'devicetree', 'gpio', 'service_registry', 'logger'],
    'AppleGpu': ['device', 'devicetree', 'gpio', 'gpu', 'service_registry', 'logger'],
    'AppleI2c': ['device', 'devicetree', 'i2c', 'gpio', 'acpi', 'power', 'service_registry', 'logger'],
    'AppleNvme': ['device', 'devicetree', 'gpio', 'block', 'sensors', 'service_registry', 'logger'],
    'AppleSmc': [
      'device',
      'devicetree',
      'gpio',
      'acpi',
      'power',
      'sensors',
      'service_registry',
      'logger',
    ],
    'AppleSound': [
      'device',
      'devicetree',
      'audio',
      'i2c',
      'gpio',
      'acpi',
      'power',
      'service_registry',
      'logger',
    ],
    'AppleSpi': ['device', 'devicetree', 'spi', 'gpio', 'acpi', 'power', 'service_registry', 'logger'],
    'AppleSpiHid': [
      'device',
      'devicetree',
      'spi',
      'gpio',
      'hid',
      'touchpad',
      'acpi',
      'power',
      'service_registry',
      'logger',
    ],
    'AppleTypeC': [
      'device',
      'devicetree',
      'i2c',
      'usbc',
      'gpio',
      'acpi',
      'power',
      'service_registry',
      'logger',
    ],
    'AppleUsb': [
      'device',
      'devicetree',
      'usb',
      'usbc',
      'gpio',
      'acpi',
      'power',
      'service_registry',
      'logger',
    ],
  }
  program_extra_flags += {'AppleGpu': native_context_flags}
  service_programs += [
    'AppleAop',
    'AppleDcp',
    'AppleGpio',
    'AppleGpu',
    'AppleI2c',
    'AppleNvme',
    'AppleSmc',
    'AppleSound',
    'AppleSpi',
    'AppleSpiHid',
    'AppleTypeC',
    'AppleUsb',
  ]
  package_manifests += files(
    'appleaop/appleaop.json',
    'appledcp/appledcp.json',
    'applegpio/applegpio.json',
    'applegpu/applegpu.json',
    'applei2c/applei2c.json',
    'applenvme/applenvme.json',
    'applesmc/applesmc.json',
    'applesound/applesound.json',
    'applespi/applespi.json',
    'applespihid/applespihid.json',
    'appletypec/appletypec.json',
    'appleusb/appleusb.json',
  )
endif

# The I2C drivers, x86-64 only for now: what is on an I2C bus is found in the ACPI namespace. The
# buses are the AMD MP2's (AmdMp2) and Intel's LPSS controllers (LpssI2c), I2cHid is the HID over
# I2C transport above either, and AmdGpio and IntelGpio the controllers whose pins carry their
# devices' interrupts; firmware.cpp opens the ACPI service, reads _DSD properties and finds other
# devices by firmware name. See drivers/i2c.md. IntelAudio, the speakers and microphones an Intel
# audio controller reaches over SoundWire, reads their description the same way
# (drivers/intelaudio/README.md).
if arch == 'x86_64'
  program_sources += {
    'AmdGpio': files('amdgpio/amdgpio.cpp'),
    'AmdMp2': files('amdmp2/amdmp2.cpp', 'firmware/firmware.cpp'),
    'IntelGpio': files('intelgpio/intelgpio.cpp', 'firmware/firmware.cpp'),
    'LpssI2c': files('lpssi2c/lpssi2c.cpp', 'firmware/firmware.cpp'),
    'I2cHid': files('i2chid/i2chid.cpp', 'firmware/firmware.cpp', 'hid/report.cpp', 'hid/functions.cpp'),
    'IntelAudio': files(
      'intelaudio/intelaudio.cpp',
      'intelaudio/soundwire.cpp',
      'intelaudio/cs42l43.cpp',
      'intelaudio/cs35l56.cpp',
      'intelaudio/cirrusdsp.cpp',
      'intelaudio/dsp.cpp',
      'intelaudio/soffiles.cpp',
      'intelaudio/pipelines.cpp',
      'intelaudio/displaycodec.cpp',
      'intelaudio/monitors.cpp',
      'hda/commands.cpp',
      'audio/input.cpp',
      'firmware/firmware.cpp',
    ),
  }
  program_schemas += {
    'AmdGpio': ['device', 'gpio', 'service_registry', 'logger'],
    'AmdMp2': ['device', 'i2c', 'gpio', 'acpi', 'power', 'service_registry', 'logger'],
    'IntelGpio': ['device', 'gpio', 'acpi', 'power', 'service_registry', 'logger'],
    'LpssI2c': ['device', 'i2c', 'gpio', 'acpi', 'power', 'service_registry', 'logger'],
    'I2cHid': ['device', 'i2c', 'gpio', 'hid', 'acpi', 'power', 'service_registry', 'logger'],
    'IntelAudio': ['device', 'audio', 'displayaudio', 'gpio', 'acpi', 'service_registry', 'logger'],
  }
  program_libraries += {'AmdMp2': ['pci'], 'LpssI2c': ['pci'], 'IntelAudio': ['pci']}
  service_programs += ['AmdGpio', 'AmdMp2', 'IntelGpio', 'LpssI2c', 'I2cHid', 'IntelAudio']
  package_manifests += files(
    'amdgpio/amdgpio.json',
    'amdmp2/amdmp2.json',
    'intelgpio/intelgpio.json',
    'lpssi2c/lpssi2c.json',
    'i2chid/i2chid.json',
    'intelaudio/intelaudio.json',
  )

  # The Intel GPU driver: the eDP panel, monitors on the USB-C ports, the GTs, and the xe native
  # context. See drivers/intelgpu/README.md.
  program_sources += {
    'IntelGpu': files(
      'intelgpu/intelgpu.cpp',
      'intelgpu/audio.cpp',
      'intelgpu/aux.cpp',
      'intelgpu/capture.cpp',
      'intelgpu/ccs.cpp',
      'intelgpu/ct.cpp',
      'intelgpu/ddi.cpp',
      'intelgpu/display.cpp',
      'intelgpu/dmc.cpp',
      'intelgpu/engine.cpp',
      'intelgpu/gpu.cpp',
      'intelgpu/gt.cpp',
      'intelgpu/gt_setup.cpp',
      'intelgpu/guc.cpp',
      'intelgpu/guc_firmware.cpp',
      'intelgpu/huc.cpp',
      'intelgpu/interrupts.cpp',
      'intelgpu/lrc.cpp',
      'intelgpu/memory.cpp',
      'intelgpu/monitor.cpp',
      'intelgpu/native.cpp',
      'intelgpu/output.cpp',
      'intelgpu/panelpower.cpp',
      'intelgpu/phy.cpp',
      'intelgpu/pipe.cpp',
      'intelgpu/ppgtt.cpp',
      'intelgpu/queries.cpp',
      'intelgpu/sound.cpp',
      'intelgpu/submission.cpp',
      'intelgpu/typec.cpp',
      'intelgpu/vbt.cpp',
      'intelgpu/vm.cpp',
    ) + gpuservice_sources,
  }
  program_schemas += {
    'IntelGpu': ['device', 'display', 'displayaudio', 'gpu', 'sensors', 'service_registry', 'logger'],
  }
  program_libraries += {'IntelGpu': ['pci']}
  program_extra_flags += {'IntelGpu': native_context_flags}
  service_programs += ['IntelGpu']
  package_manifests += files('intelgpu/intelgpu.json')
endif

# Where Mesa's amdgpu native-context protocol is defined: its headers, and libdrm's amdgpu.h for the
# structures they embed. The AMD GPU driver serves the protocol and TestSuite speaks it; see
# drivers/amdgpu/protocol.h. amdgpu/include holds the one header drm.h expects that mlibc names
# differently.
amdgpu_protocol_flags = [
  '-I' + meson.current_source_dir() / 'amdgpu' / 'include',
  '-I' + src_root / 'external' / 'mesa' / 'src',
  '-I' + src_root / 'external' / 'mesa' / 'src' / 'amd',
  '-I' + src_root / 'external' / 'mesa' / 'include',
  '-I' + src_root / 'external' / 'mesa' / 'include' / 'drm-uapi',
  '-I' + src_root / 'external' / 'libdrm' / 'amdgpu',
]

# Linux's DCN 1.0 bandwidth calculation, kept as upstream wrote it, and the headers that stand in
# for the kernel's around it. Its arithmetic is the kernel's, which fuses no multiply-adds, so
# neither does anything compiled with it. See drivers/amdgpu/dml/README.md.
amdgpu_dml_sources = files(
  'amdgpu/dml/dcn_calc_auto.c',
  'amdgpu/dml/dcn_calc_math.c',
  'amdgpu/dml/dml1_display_rq_dlg_calc.c',
)
amdgpu_dml_flags = [
  '-I' + meson.current_source_dir() / 'amdgpu' / 'dml',
  '-I' + meson.current_source_dir() / 'amdgpu' / 'dml' / 'shim',
  '-ffp-contract=off',
]

# The AMD GPU driver, x86-64 only: the only chips it knows are integrated in x86 processors. See
# drivers/amdgpu/README.md.
if arch == 'x86_64'
  program_sources += {
    'AmdGpu': files(
      'amdgpu/amdgpu.cpp',
      'amdgpu/atom.cpp',
      'amdgpu/aux.cpp',
      'amdgpu/backend.cpp',
      'amdgpu/backlight.cpp',
      'amdgpu/bandwidth.cpp',
      'amdgpu/compute.cpp',
      'amdgpu/connectors.cpp',
      'amdgpu/context.cpp',
      'amdgpu/ddc.cpp',
      'amdgpu/display.cpp',
      'amdgpu/dplink.cpp',
      'amdgpu/firmware.cpp',
      'amdgpu/gfx.cpp',
      'amdgpu/gfxoff.cpp',
      'amdgpu/heap.cpp',
      'amdgpu/hub.cpp',
      'amdgpu/ih.cpp',
      'amdgpu/info.cpp',
      'amdgpu/native.cpp',
      'amdgpu/panel.cpp',
      'amdgpu/pipe.cpp',
      'amdgpu/psp.cpp',
      'amdgpu/sdma.cpp',
      'amdgpu/smu.cpp',
      'amdgpu/socgating.cpp',
      'amdgpu/submitter.cpp',
      'amdgpu/vbios.cpp',
      'amdgpu/vcn.cpp',
      'amdgpu/vm.cpp',
      'firmware/firmware.cpp',
    ) + gpuservice_sources,
  }
  # Linux's DCN 1.0 bandwidth calculation, which bandwidth.cpp drives (drivers/amdgpu/dml/README.md).
  program_upstream_sources += {'AmdGpu': amdgpu_dml_sources}
  program_extra_c_flags += {'AmdGpu': amdgpu_dml_flags + port_warning_flags}
  program_schemas += {
    'AmdGpu': ['device', 'display', 'gpu', 'sensors', 'acpi', 'power', 'gpio', 'service_registry', 'logger'],
  }
  program_libraries += {'AmdGpu': ['pci']}
  program_extra_flags += {'AmdGpu': amdgpu_protocol_flags + amdgpu_dml_flags}
  service_programs += ['AmdGpu']
  package_manifests += files('amdgpu/amdgpu.json')
endif

# The RAM disk driver, for the disks a boot loader places in memory. See kernel/boot.md#ram-disks.
program_sources += {'RamDisk': files('ramdisk/ramdisk.cpp', 'block/buffers.cpp')}
program_schemas += {'RamDisk': ['device', 'block', 'service_registry', 'logger']}
service_programs += ['RamDisk']
package_manifests += files('ramdisk/ramdisk.json')

capnp_schemas += {
  'audio': 'drivers/audio.capnp',
  'ata': 'drivers/ata.capnp',
  'entropy': 'drivers/entropy.capnp',
  'camera': 'drivers/camera.capnp',
  'ethernet': 'drivers/ethernet.capnp',
  'block': 'drivers/block.capnp',
  'display': 'drivers/display.capnp',
  'displayaudio': 'drivers/displayaudio.capnp',
  'gpio': 'drivers/gpio.capnp',
  'gpu': 'drivers/gpu.capnp',
  'hid': 'drivers/hid.capnp',
  'i2c': 'drivers/i2c.capnp',
  'keyboard': 'drivers/keyboard.capnp',
  'pointer': 'drivers/pointer.capnp',
  'touchpad': 'drivers/touchpad.capnp',
  'touchscreen': 'drivers/touchscreen.capnp',
  'ps2': 'drivers/ps2.capnp',
  'sensors': 'drivers/sensors.capnp',
  'serial': 'drivers/serial.capnp',
  'spi': 'drivers/spi.capnp',
  'tpm': 'drivers/tpm.capnp',
  'usb': 'drivers/usb.capnp',
  'usbc': 'drivers/usbc.capnp',
  'pci': 'drivers/pci.capnp',
  'wireless': 'drivers/wireless.capnp',
}

program_schemas += {
  'Ahci': ['device', 'ata', 'service_registry', 'logger'],
  'AtaDisk': ['device', 'ata', 'block', 'service_registry', 'logger'],
  'Nvme': ['device', 'block', 'sensors', 'service_registry', 'logger'],
  'PciBus': ['device', 'devicetree', 'pci', 'acpi', 'gpio', 'power', 'service_registry', 'logger'],
  'Xhci': ['device', 'usb', 'service_registry', 'logger'],
  'UsbStorage': ['device', 'usb', 'block', 'service_registry', 'logger'],
  'UsbHid': ['device', 'usb', 'hid', 'service_registry', 'logger'],
  'Hda': ['device', 'audio', 'service_registry', 'logger'],
  'VirtioSound': ['device', 'audio', 'service_registry', 'logger'],
  'VirtioEntropy': ['device', 'entropy', 'service_registry', 'logger'],
  'Tpm': ['device', 'tpm', 'acpi', 'power', 'gpio', 'service_registry', 'logger'],
  'VirtioBlock': ['device', 'block', 'service_registry', 'logger'],
  'VirtioNet': ['device', 'ethernet', 'service_registry', 'logger'],
  'Rtl8168': ['device', 'ethernet', 'pci', 'service_registry', 'logger'],
  'UsbEthernet': ['device', 'ethernet', 'usb', 'service_registry', 'logger'],
  'UsbVideo': ['device', 'camera', 'usb', 'service_registry', 'logger'],
  'UsbAudio': ['device', 'audio', 'usb', 'service_registry', 'logger'],
  'FirmwareFb': ['device', 'display', 'service_registry', 'logger'],
  'VirtioGpu': ['device', 'display', 'gpu', 'service_registry', 'logger'],
  'VirtioKeyboard': ['device', 'keyboard', 'service_registry', 'logger'],
  'VirtioPointer': ['device', 'pointer', 'service_registry', 'logger'],
  'VirtioConsole': ['device', 'serial', 'service_registry', 'logger'],
  'HidTouchpad': ['device', 'hid', 'touchpad', 'service_registry', 'logger'],
  'HidTouchscreen': ['device', 'hid', 'touchpad', 'touchscreen', 'service_registry', 'logger'],
  'HidPointer': ['device', 'hid', 'pointer', 'service_registry', 'logger'],
  'HidKeyboard': ['device', 'hid', 'keyboard', 'service_registry', 'logger'],
}

service_programs += [
  'Ahci',
  'AtaDisk',
  'Nvme',
  'PciBus',
  'Xhci',
  'UsbStorage',
  'UsbHid',
  'Hda',
  'VirtioSound',
  'VirtioEntropy',
  'Tpm',
  'VirtioBlock',
  'VirtioNet',
  'Rtl8168',
  'UsbEthernet',
  'UsbVideo',
  'UsbAudio',
  'FirmwareFb',
  'VirtioGpu',
  'VirtioKeyboard',
  'VirtioPointer',
  'VirtioConsole',
  'HidTouchpad',
  'HidTouchscreen',
  'HidPointer',
  'HidKeyboard',
]

package_manifests += files(
  'ahci/ahci.json',
  'ahci/atadisk.json',
  'nvme/nvme.json',
  'pcibus/pcibus.json',
  'xhci/xhci.json',
  'usbstorage/usbstorage.json',
  'usbhid/usbhid.json',
  'hda/hda.json',
  'virtiosound/virtiosound.json',
  'virtioentropy/virtioentropy.json',
  'tpm/tpm.json',
  'virtioblock/virtioblock.json',
  'virtionet/virtionet.json',
  'rtl8168/rtl8168.json',
  'usbethernet/usbethernet.json',
  'usbvideo/usbvideo.json',
  'usbaudio/usbaudio.json',
  'firmwarefb/firmwarefb.json',
  'virtiogpu/virtiogpu.json',
  'virtiokeyboard/virtiokeyboard.json',
  'virtiopointer/virtiopointer.json',
  'virtioconsole/virtioconsole.json',
  'hidtouchpad/hidtouchpad.json',
  'hidtouchscreen/hidtouchscreen.json',
  'hidpointer/hidpointer.json',
  'hidkeyboard/hidkeyboard.json',
)

# Report descriptors and touchpad, touchscreen, pointer and keyboard reports are pure layout, tested
# on the build machine against what real and emulated devices sent.
hid_test = executable(
  'hid-test',
  files(
    'hid/hid_test.cpp',
    'hid/report.cpp',
    'hid/contacts.cpp',
    'hid/pointer.cpp',
    'hid/keyboard.cpp',
  ),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('HID reports', hid_test)

# The packets of Apple's HID over SPI, and the touches in its touchpad's reports.
apple_spi_hid_test = executable(
  'apple-spi-hid-test',
  files('applespihid/protocol_test.cpp', 'applespihid/protocol.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple HID over SPI', apple_spi_hid_test)

# What Apple's coprocessors say over their mailboxes, and what they are answered.
rtkit_test = executable(
  'rtkit-test',
  files('rtkit/protocol_test.cpp', 'rtkit/protocol.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple coprocessor protocol', rtkit_test)

# Finding the files in the archive a Mac's own firmware is in.
firmware_archive_test = executable(
  'firmware-archive-test',
  files('vendorfirmware/archive_test.cpp', 'vendorfirmware/archive.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('firmware archive', firmware_archive_test)

# What the keys of a Mac's SMC say of its battery, buttons and clock.
apple_smc_test = executable(
  'apple-smc-test',
  files('applesmc/keys_test.cpp', 'applesmc/keys.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple SMC keys', apple_smc_test)

# The clock, the ports and the DMA controller of a Mac's sound, and what the codec of its headphone
# jack and the amplifiers of its speakers are told.
apple_sound_test = executable(
  'apple-sound-test',
  files(
    'admac/admac.cpp',
    'admac/recording.cpp',
    'applesound/amplifier.cpp',
    'applesound/clock.cpp',
    'applesound/port.cpp',
    'applesound/sound_test.cpp',
  ),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple sound', apple_sound_test)

# What keeps a Mac's speakers from being damaged, with speakers that are not there.
speaker_protection_test = executable(
  'speaker-protection-test',
  files('speakers/heat.cpp', 'speakers/protection.cpp', 'speakers/protection_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23', '-O2'] + first_party_warning_flags,
)
test('Speaker protection', speaker_protection_test, timeout: 120)

# How a Mac's always-on processor and its driver use each other's services, and what it is told of the
# microphones.
apple_aop_test = executable(
  'apple-aop-test',
  files(
    'appleaop/aop_test.cpp',
    'appleaop/endpoint.cpp',
    'appleaop/microphones.cpp',
    'rtkit/rings.cpp',
  ),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple always-on processor', apple_aop_test)

# What the chip that runs a Mac's USB-C port says is in it, and the two registers of it that may be
# written.
apple_typec_test = executable(
  'apple-typec-test',
  files('appletypec/chip_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple USB-C port chip', apple_typec_test)

# The order in which a Mac's USB-C port is brought up and turned off.
apple_usb_test = executable(
  'apple-usb-test',
  files('appleusb/port_test.cpp', 'appleusb/core.cpp', 'applephy/phy.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple USB-C port', apple_usb_test)

# The lanes of a Mac's PHY as a display's.
apple_phy_test = executable(
  'apple-phy-test',
  files('applephy/phy_test.cpp', 'applephy/phy.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple PHY', apple_phy_test)

# How a Mac's display coprocessor is called, what it says of its display, and how bright the panel is
# and what it is said to be.
apple_dcp_test = executable(
  'apple-dcp-test',
  files('appledcp/display_test.cpp', 'appledcp/calls.cpp', 'appledcp/attributes.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('Apple display coprocessor', apple_dcp_test)

# How it and its driver use each other's services, and what they say of a Mac's HDMI port.
apple_hdmi_test = executable(
  'apple-hdmi-test',
  files(
    'appledcp/port_test.cpp',
    'appledcp/attributes.cpp',
    'appledcp/port.cpp',
    'appledcp/services.cpp',
    'rtkit/rings.cpp',
  ),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple HDMI port', apple_hdmi_test)

# The tables a Mac's GPU walks.
apple_gpu_test = executable(
  'apple-gpu-test',
  files('applegpu/pagetable_test.cpp', 'applegpu/pagetable.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Apple GPU page tables', apple_gpu_test)

# Which blocks of a Mac's SSD its driver lets be written.
write_guard_test = executable(
  'write-guard-test',
  files('applenvme/guard_test.cpp', 'applenvme/guard.cpp', '../services/volumes/guidtable.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('writes to a Mac disk', write_guard_test)

# Configuration descriptors and which configuration Xhci selects, against descriptors devices sent.
xhci_configuration_test = executable(
  'xhci-configuration-test',
  files('xhci/configuration_test.cpp', 'xhci/configuration.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('USB configurations', xhci_configuration_test)

# Which packets a USB stream's completions account for, and which blocks they finish.
xhci_stream_test = executable(
  'xhci-stream-test',
  files('xhci/stream_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('USB streams', xhci_stream_test)

# NCM's transfer blocks, both ways.
ncm_test = executable(
  'ncm-test',
  files('usbethernet/ntb_test.cpp', 'usbethernet/ntb.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('NCM transfer blocks', ncm_test)

# A USB camera's descriptors and negotiation, and the pictures its payloads make.
usb_video_test = executable(
  'usb-video-test',
  files('usbvideo/uvc_test.cpp', 'usbvideo/uvc.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('USB cameras', usb_video_test)

# A USB sound device's descriptors, and the packets and samples it is sent.
usb_audio_test = executable(
  'usb-audio-test',
  files('usbaudio/uac_test.cpp', 'usbaudio/uac.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('USB audio', usb_audio_test)

# The AtomBIOS interpreter, on images built by the test. See drivers/amdgpu/README.md.
atom_test = executable(
  'atom-test',
  files('amdgpu/atom_test.cpp', 'amdgpu/atom.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('AtomBIOS interpreter', atom_test)

# Runs one of a video BIOS's command tables against registers replayed from a Linux register trace
# and compares its writes with amdgpu's. A tool rather than a test, since the images and traces are
# kept outside the repository. See Lighting a connector in drivers/amdgpu/README.md.
executable(
  'atom-replay',
  files('amdgpu/atom_replay.cpp', 'amdgpu/atom.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)

# The AMD GPU's hardware cursor registers, checked against the laptop's trace.
amdgpu_cursor_test = executable(
  'amdgpu-cursor-test',
  files('amdgpu/cursor_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('AMD GPU hardware cursor', amdgpu_cursor_test)

# The AMD GPU's display color blocks: S2.13 coefficients and the transform's register values.
amdgpu_colorblocks_test = executable(
  'amdgpu-colorblocks-test',
  files('amdgpu/colorblocks_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('AMD GPU color blocks', amdgpu_colorblocks_test)

# The AMD GPU's scan-out layouts, checked against what amdgpu and Mesa used on the laptop.
amdgpu_surfaces_test = executable(
  'amdgpu-surfaces-test',
  files('amdgpu/surfaces_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + src_root / 'external' / 'mesa' / 'include',
  ] + first_party_warning_flags,
)
test('AMD GPU scan-out layouts', amdgpu_surfaces_test)

# The AMD GPU's timing generator and AVI InfoFrame arithmetic, checked against the laptop's traces.
amdgpu_modeset_test = executable(
  'amdgpu-modeset-test',
  files('amdgpu/modeset_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('AMD GPU mode arithmetic', amdgpu_modeset_test)

# The AMD GPU's HDMI audio, checked against what amdgpu wrote for the laptop's monitor.
amdgpu_audio_test = executable(
  'amdgpu-audio-test',
  files('amdgpu/audio_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.current_source_dir(),
  ] + first_party_warning_flags,
)
test('AMD GPU HDMI audio', amdgpu_audio_test)

# The display engine's bandwidth calculation, checked against what amdgpu programmed for the
# laptop's panel and monitor.
amdgpu_bandwidth_test = executable(
  'amdgpu-bandwidth-test',
  files('amdgpu/bandwidth_test.cpp', 'amdgpu/bandwidth.cpp') + amdgpu_dml_sources,
  native: true,
  c_args: amdgpu_dml_flags + port_warning_flags,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + amdgpu_dml_flags + first_party_warning_flags,
)
test('AMD GPU display bandwidth', amdgpu_bandwidth_test)

# DisplayPort dual-mode adaptors' identification, checked against what the laptop's HDMI port gave.
amdgpu_dualmode_test = executable(
  'amdgpu-dualmode-test',
  files('amdgpu/dualmode_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('DisplayPort dual-mode adaptors', amdgpu_dualmode_test)

# DisplayPort sinks' capabilities and the links chosen and fallen back to for them.
displayport_dpcd_test = executable(
  'displayport-dpcd-test',
  files('displayport/dpcd_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('DisplayPort link choices', displayport_dpcd_test)

# How the AMD GPU driver sends a mode over a DisplayPort link: RGB or YCbCr 4:2:2, at 8 or 10 bits.
amdgpu_stream_test = executable(
  'amdgpu-stream-test',
  files('amdgpu/stream_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('AMD GPU DisplayPort streams', amdgpu_stream_test)

# The Intel GPU driver's reading of the Video BIOS Table: where the OpRegion puts it, the panel entry
# a PNP ID chooses, and the panel's power sequence, backlight and port.
intelgpu_vbt_test = executable(
  'intelgpu-vbt-test',
  files('intelgpu/vbt_test.cpp', 'intelgpu/vbt.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Intel Video BIOS Table', intelgpu_vbt_test)

# The Intel GPU driver's display arithmetic, checked against what xe wrote on the XPS 13: watermarks
# and buffer allocation, the core clock, the link, M/N and timings, the C10 PHY's PLL and drive
# levels, and the DMC firmware's layout.
intelgpu_display_test = executable(
  'intelgpu-display-test',
  files('intelgpu/display_test.cpp', 'intelgpu/dmc.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('Intel display arithmetic', intelgpu_display_test)

# The Intel GPU driver's modesets on a simulated display engine (intelgpu/simulation), which stands
# in for its registers and for the part of the base library they use: the panel and monitors lit,
# flipped and darkened, hot plug, links that do not train, and what firmware lit taken over.
intelgpu_engine_test = executable(
  'intelgpu-engine-test',
  files(
    'intelgpu/engine_test.cpp',
    'intelgpu/audio.cpp',
    'intelgpu/aux.cpp',
    'intelgpu/ddi.cpp',
    'intelgpu/dmc.cpp',
    'intelgpu/engine.cpp',
    'intelgpu/monitor.cpp',
    'intelgpu/panelpower.cpp',
    'intelgpu/phy.cpp',
    'intelgpu/pipe.cpp',
    'intelgpu/typec.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-include',
    meson.current_source_dir() / 'intelgpu/simulation/mmio.h',
    '-I' + meson.current_source_dir() / 'intelgpu/simulation',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('Intel display engine', intelgpu_engine_test)

# The Intel GPU driver's pipe color: CSC coefficients as xe wrote them on the XPS 13, and the
# degamma and gamma LUTs Output.setColor's transform becomes.
intelgpu_color_test = executable(
  'intelgpu-color-test',
  files('intelgpu/color_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('Intel pipe color', intelgpu_color_test)

# The Intel GPU driver's GT arithmetic, checked against what xe wrote on the XPS 13: the PAT, the
# GuC's parameters and messages, the rules' lists, the contexts and ring commands, and the vendored
# GuC and HuC firmware's headers.
intelgpu_gt_test = executable(
  'intelgpu-gt-test',
  files(
    'intelgpu/gt_test.cpp',
    'intelgpu/capture.cpp',
    'intelgpu/gt_setup.cpp',
    'intelgpu/guc_firmware.cpp',
    'intelgpu/lrc.cpp',
    'intelgpu/ppgtt.cpp',
    'intelgpu/queries.cpp',
  ),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-DGUC_FIRMWARE="' + (meson.project_source_root() / 'firmware' / 'xe' / 'ptl_guc_70.bin') + '"',
    '-DHUC_FIRMWARE="' + (meson.project_source_root() / 'firmware' / 'xe' / 'ptl_huc.bin') + '"',
    '-I' + src_root / 'external' / 'mesa' / 'include',
  ] + first_party_warning_flags,
)
test('Intel GT arithmetic', intelgpu_gt_test)

# EDIDs, read by display drivers and the compositor: a real monitor's and edited copies of it.
edid_test = executable(
  'edid-test',
  files('edid_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('EDID', edid_test)

# What the system takes a display to show from its EDID or a person's choice, and gamut coverage.
display_color_test = executable(
  'display-color-test',
  files('color_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('Display color', display_color_test)

# Fixed cyclic DMA accounting, including coalesced positions, starvation and wraparound, of
# playback and of recordings.
hda_ring_test = executable(
  'hda-ring-test',
  files('hda/ring_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('HDA stream rings', hda_ring_test)

# The Cirrus Logic amplifier files the XPS 13's speakers play through, parsed as the driver does.
cirrusdsp_test = executable(
  'intelaudio-cirrusdsp-test',
  files('intelaudio/cirrusdsp_test.cpp', 'intelaudio/cirrusdsp.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test(
  'Cirrus DSP files',
  cirrusdsp_test,
  args: files(
    '../firmware/cirrus/CS35L56_Rev4.5.9.wmfw',
    '../firmware/cirrus/cs35l56-b2-dsp1-misc-10280e53-spkid1-ampl.bin',
    '../firmware/cirrus/cs35l56-b2-dsp1-misc-10280e53-spkid1-ampr.bin',
    '../firmware/cirrus/cs35l56-b2-dsp1-misc-10280e53-spkid2-ampl.bin',
    '../firmware/cirrus/cs35l56-b2-dsp1-misc-10280e53-spkid2-ampr.bin',
    '../firmware/cirrus/cs35l56-b2-dsp1-misc-10280e53-spkid3-ampl.bin',
    '../firmware/cirrus/cs35l56-b2-dsp1-misc-10280e53-spkid3-ampr.bin',
  ),
)

# The Sound Open Firmware files the XPS 13's speakers and monitors play through and its microphones
# record through, parsed as the driver does.
soffiles_test = executable(
  'intelaudio-soffiles-test',
  files('intelaudio/soffiles_test.cpp', 'intelaudio/soffiles.cpp', 'intelaudio/pipelines.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test(
  'SOF files',
  soffiles_test,
  args: files(
    '../firmware/sof/sof-wcl.ri',
    '../firmware/sof/sof-wcl-openmodules.ri',
    '../firmware/sof/sof-sdca-1amp-id2.tplg',
    '../firmware/sof/sof-sdca-mic-id4.tplg',
    '../firmware/sof/sof-hdmi-pcm5-id5.tplg',
  ),
)

# The codec in Intel's display engine, on a simulated one. Its coroutines run on the simulated
# display engine's executor.
displaycodec_test = executable(
  'intelaudio-displaycodec-test',
  files('intelaudio/displaycodec_test.cpp', 'intelaudio/displaycodec.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.current_source_dir() / 'intelgpu/simulation',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('Intel display codec', displaycodec_test)

# PCI isolation groups, checked against the groups Linux formed on the laptop.
pcibus_groups_test = executable(
  'pcibus-groups-test',
  files('pcibus/groups_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('PCI isolation groups', pcibus_groups_test)

# QEMU's iommu-testdev, which writes where its registers say through the IOMMU in front of it, so
# the suite can check what translation lets through and what it refuses. Installed only in the
# test media; tools/run.py adds the device with --iommu. See kernel/iommu.md.
capnp_schemas += {'iommutest': 'drivers/iommutest/iommutest.capnp'}
program_sources += {'IommuTest': files('iommutest/iommutest.cpp')}
program_libraries += {'IommuTest': ['pci']}
program_schemas += {
  'IommuTest': ['device', 'devicetree', 'iommutest', 'pci', 'service_registry', 'logger'],
}
test_service_programs += ['IommuTest']
test_package_manifests += files('iommutest/iommutest.json')

# A bus with no hardware, whose driver the suite ends before it has published everything. Installed
# only in the test media, where tools/run.py names software:testbus on the boot command line.
capnp_schemas += {'testbus': 'drivers/testbus/testbus.capnp'}
program_sources += {'TestBus': files('testbus/testbus.cpp')}
program_schemas += {'TestBus': ['device', 'testbus', 'service_registry', 'logger']}
test_service_programs += ['TestBus']
test_package_manifests += files('testbus/testbus.json')

# A GPU with no hardware, for Linux in a virtual machine to reach on a test machine: the native GPU
# service and the AMD and Intel drivers' descriptions of a device, over memory. Installed only in the
# test media, where tools/run.py names software:testgpu on the boot command line. See
# services/vms.md#testing-the-gpu.
program_sources += {
  'TestGpu': files(
    'testgpu/testgpu.cpp',
    'testgpu/xe.cpp',
    'amdgpu/info.cpp',
    'intelgpu/gt_setup.cpp',
    'intelgpu/queries.cpp',
  ) + gpuservice_sources,
}
program_schemas += {'TestGpu': ['device', 'gpu', 'service_registry', 'logger']}
program_extra_flags += {'TestGpu': amdgpu_protocol_flags}
test_service_programs += ['TestGpu']
test_package_manifests += files('testgpu/testgpu.json')
