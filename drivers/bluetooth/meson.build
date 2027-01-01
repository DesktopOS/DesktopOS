# The Bluetooth driver, over Sapphire. See drivers/bluetooth.md.
subdir('sapphire')

capnp_schemas += {'bluetooth': 'drivers/bluetooth.capnp'}

program_sources += {
  'Bluetooth': files(
    '../../services/audio/mixer.cpp',
    '../audio/input.cpp',
    '../firmware/firmware.cpp',
    '../firmware/node.cpp',
    '../hid/functions.cpp',
    '../hid/report.cpp',
    '../vendorfirmware/archive.cpp',
    '../vendorfirmware/vendorfirmware.cpp',
    'a2dp.cpp',
    'bluetooth.cpp',
    'broadcom.cpp',
    'dispatcher.cpp',
    'encoder.cpp',
    'h4.cpp',
    'headset.cpp',
    'hogp.cpp',
    'intel.cpp',
    'intelpcie.cpp',
    'pcie.cpp',
    'remote.cpp',
    'usb.cpp',
    'usbvoice.cpp',
    'voice.cpp',
  ) + sapphire_patched_headers,
}
# Sapphire and the Pigweed sources it links, with the system's backends: its log, its cryptography
# over libcrypto, and the task the driver's dispatcher runs (sapphire/system). Then libsbc, the codec
# every Bluetooth audio device takes. AAC, which many take too, is libfdk-aac's.
libsbc_root = src_root / 'external' / 'libsbc'
libsbc_include = ['-I' + libsbc_root / 'include']
program_upstream_sources += {
  'Bluetooth': sapphire_sources + sapphire_pigweed_sources + sapphire_backend_sources + sapphire_emboss_headers + files(
    '../../external/libsbc/src/bits.c',
    '../../external/libsbc/src/sbc.c',
    'sapphire/log.cpp',
  ),
}
program_extra_c_flags += {'Bluetooth': libsbc_include}
program_extra_flags += {
  'Bluetooth': ['-I' + meson.current_source_dir() / 'sapphire' / 'system'] + sapphire_common_flags + openssl_include + libsbc_include + fdk_aac_encoder_include,
}
program_libraries += {'Bluetooth': ['libcrypto', 'fdk-aac', 'pci']}
program_schemas += {
  'Bluetooth': [
    'device',
    'serial',
    'usb',
    'hid',
    'audio',
    'bluetooth',
    'acpi',
    'devicetree',
    'filesystem',
    'gpio',
    'pci',
    'vfs',
    'service_registry',
    'logger',
  ],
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

# The audio stream's protocol: messages and their fragments, and the endpoints a peer sets up and
# controls.
bluetooth_audio_test = executable(
  'bluetooth-audio-test',
  files('avdtp_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('bluetooth audio stream', bluetooth_audio_test)

# The audio stream's packets in each codec, decoded again with libsbc and libfdk-aac.
bluetooth_encoder_test = executable(
  'bluetooth-encoder-test',
  files(
    '../../external/libsbc/src/bits.c',
    '../../external/libsbc/src/sbc.c',
    'encoder.cpp',
    'encoder_test.cpp',
  ),
  native: true,
  link_with: static_library(
    'fdk-aac-native',
    fdk_aac_sources,
    native: true,
    cpp_args: fdk_aac_upstream_flags + fdk_aac_quiet_flags,
  ),
  c_args: libsbc_include,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags + libsbc_include + fdk_aac_encoder_include + fdk_aac_include,
)
test('bluetooth audio encoders', bluetooth_encoder_test)

# The audio device's remote control: its buttons, what it is told of what plays, and its volume.
bluetooth_remote_test = executable(
  'bluetooth-remote-test',
  files('avrcp_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('bluetooth remote control', bluetooth_remote_test)

# A headset's microphone: the serial channel and the hands-free protocol its calls are set up with,
# and the sound of one in each codec.
bluetooth_headset_test = executable(
  'bluetooth-headset-test',
  files(
    '../../external/libsbc/src/bits.c',
    '../../external/libsbc/src/sbc.c',
    '../../services/audio/mixer.cpp',
    'headset_test.cpp',
    'voice.cpp',
  ),
  native: true,
  c_args: libsbc_include,
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include'] + first_party_warning_flags + libsbc_include,
)
test('bluetooth headset', bluetooth_headset_test)
