# The Bluetooth driver, over Sapphire. See drivers/bluetooth.md.
subdir('sapphire')

capnp_schemas += {'bluetooth': 'drivers/bluetooth.capnp'}

program_sources += {
  'Bluetooth': files(
    'bluetooth.cpp',
    'dispatcher.cpp',
    'h4.cpp',
    'hogp.cpp',
    'intel.cpp',
    'pcie.cpp',
    'usb.cpp',
    '../firmware/firmware.cpp',
    '../hid/report.cpp',
    '../hid/functions.cpp',
  ) + sapphire_patched_headers,
}
# Sapphire and the Pigweed sources it links, with the system's backends: its log, its cryptography
# over libcrypto, and the task the driver's dispatcher runs (sapphire/system).
program_upstream_sources += {
  'Bluetooth': sapphire_sources + sapphire_pigweed_sources + sapphire_backend_sources + sapphire_emboss_headers + files(
    'sapphire/log.cpp',
  ),
}
program_extra_flags += {
  'Bluetooth': ['-I' + meson.current_source_dir() / 'sapphire' / 'system'] + sapphire_common_flags + openssl_include,
}
program_libraries += {'Bluetooth': ['libcrypto', 'pci']}
program_schemas += {
  'Bluetooth': ['device', 'serial', 'usb', 'hid', 'bluetooth', 'acpi', 'service_registry', 'logger'],
}
service_programs += ['Bluetooth']
package_manifests += files('bluetooth.json')

# What the USB transport and the Intel loader do that the build machine can check: packet
# reassembly, connection counting, Read Version's TLV form, and the Secure Send fragments and
# device configuration records the installed firmware becomes.
bluetooth_transport_test = executable(
  'bluetooth-transport-test',
  files('transport_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test(
  'bluetooth transport',
  bluetooth_transport_test,
  args: files(
    '../../firmware/intel-bluetooth/ibt-18-16-1.sfi',
    '../../firmware/intel-bluetooth/ibt-18-16-1.ddc',
    '../../firmware/intel-bluetooth/ibt-1190-01a1-iml.sfi',
    '../../firmware/intel-bluetooth/ibt-1190-01a1-pci.sfi',
    '../../firmware/intel-bluetooth/ibt-1190-01a1-pci.ddc',
  ),
)
