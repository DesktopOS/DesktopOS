#############################################################
#   OpenBSD's 802.11 stack and the layer it runs on
#
#   external/openbsd holds OpenBSD kernel sources at one commit
#   (tools/openbsd-import.py), with iwm's patches applied. They compile
#   against the compatibility headers in bsd/include, never the C
#   library's, which is why their flags start from -nostdlibinc rather
#   than user_include.
#   The C side reaches the program only through bsd/host.h, implemented
#   in C++ by bsd/host.cpp. See drivers/wireless.md.
#
#   Built twice: for the system, and for the build machine, where the
#   layer's checks run as a native test.
#############################################################

openbsd_root = src_root / 'external' / 'openbsd' / 'sys'
if not fs.exists(openbsd_root / 'net80211' / 'ieee80211.c')
  error('external/openbsd is empty. Populate it with:  tools/openbsd-import.py $(cat external/openbsd/COMMIT)')
endif

openbsd_vendored_sources = files(
  openbsd_root / 'crypto' / 'aes.c',
  openbsd_root / 'crypto' / 'arc4.c',
  openbsd_root / 'crypto' / 'cmac.c',
  openbsd_root / 'crypto' / 'hmac.c',
  openbsd_root / 'crypto' / 'key_wrap.c',
  openbsd_root / 'crypto' / 'md5.c',
  openbsd_root / 'crypto' / 'michael.c',
  openbsd_root / 'crypto' / 'sha1.c',
  openbsd_root / 'crypto' / 'sha2.c',
  openbsd_root / 'kern' / 'subr_tree.c',
  openbsd_root / 'kern' / 'uipc_mbuf.c',
  openbsd_root / 'kern' / 'uipc_mbuf2.c',
  openbsd_root / 'net' / 'if_media.c',
  openbsd_root / 'net80211' / 'ieee80211.c',
  openbsd_root / 'net80211' / 'ieee80211_amrr.c',
  openbsd_root / 'net80211' / 'ieee80211_crypto.c',
  openbsd_root / 'net80211' / 'ieee80211_crypto_bip.c',
  openbsd_root / 'net80211' / 'ieee80211_crypto_ccmp.c',
  openbsd_root / 'net80211' / 'ieee80211_crypto_tkip.c',
  openbsd_root / 'net80211' / 'ieee80211_crypto_wep.c',
  openbsd_root / 'net80211' / 'ieee80211_input.c',
  openbsd_root / 'net80211' / 'ieee80211_ioctl.c',
  openbsd_root / 'net80211' / 'ieee80211_node.c',
  openbsd_root / 'net80211' / 'ieee80211_output.c',
  openbsd_root / 'net80211' / 'ieee80211_pae_input.c',
  openbsd_root / 'net80211' / 'ieee80211_pae_output.c',
  openbsd_root / 'net80211' / 'ieee80211_proto.c',
  openbsd_root / 'net80211' / 'ieee80211_ra.c',
  openbsd_root / 'net80211' / 'ieee80211_ra_vht.c',
  openbsd_root / 'net80211' / 'ieee80211_regdomain.c',
  openbsd_root / 'net80211' / 'ieee80211_rssadapt.c',
)

openbsd_layer_sources = files(
  'bsd/kern/bus_dma.c',
  'bsd/kern/if.c',
  'bsd/kern/init.c',
  'bsd/kern/pci.c',
  'bsd/kern/sleep.c',
  'bsd/kern/subr.c',
  'bsd/kern/task.c',
  'bsd/kern/timeout.c',
  'bsd/kern/wlan.c',
)

# The kernel environment: the compatibility headers ahead of the vendored tree, and nothing from
# the C library. -fno-strict-aliasing and -fwrapv as OpenBSD's kernel builds.
openbsd_flags = [
  '-std=gnu11',
  '-ffreestanding',
  '-nostdlibinc',
  '-fno-strict-aliasing',
  '-fwrapv',
  '-D_KERNEL',
  '-I' + meson.current_source_dir() / 'bsd' / 'include',
  '-I' + openbsd_root,
  '-I' + meson.current_source_dir() / 'bsd',
]

# The warnings OpenBSD's own kernel build leaves off.
openbsd_vendored_warning_flags = [
  '-Wno-pointer-sign',
  '-Wno-unused-but-set-variable',
  '-Wno-unused-variable',
  '-Wno-unused-function',
]

openbsd_library = static_library(
  'openbsd',
  openbsd_layer_sources,
  c_args: user_program_flags + user_visibility_flags + openbsd_flags + first_party_warning_flags,
  link_whole: static_library(
    'openbsd-vendored',
    openbsd_vendored_sources,
    c_args: user_program_flags + user_visibility_flags + openbsd_flags + openbsd_vendored_warning_flags,
    pic: false,
  ),
  pic: false,
)

openbsd_native_library = static_library(
  'openbsd-native',
  openbsd_layer_sources,
  c_args: openbsd_flags + first_party_warning_flags,
  link_whole: static_library(
    'openbsd-vendored-native',
    openbsd_vendored_sources,
    c_args: openbsd_flags + openbsd_vendored_warning_flags,
    native: true,
  ),
  native: true,
)

openbsd_test_sources = files('bsd/test/layer_test.c')
openbsd_host_sources = files('bsd/host.cpp')
openbsd_include_flags = ['-I' + meson.current_source_dir() / 'bsd']

# The layer's checks on the build machine: timeouts, tasks, sleeping, locks, mbufs, crypto vectors,
# CCMP and net80211 attaching. The same checks run in the system as OpenBsdLayerTest.
openbsd_layer_test = executable(
  'openbsd-layer-test',
  files('bsd/test/layer_test_main.cpp') + openbsd_host_sources,
  cpp_args: ['-std=gnu++23'] + openbsd_include_flags + first_party_warning_flags,
  link_whole: static_library(
    'openbsd-layer-test-native',
    openbsd_test_sources,
    c_args: openbsd_flags + first_party_warning_flags,
    native: true,
  ),
  link_with: openbsd_native_library,
  native: true,
)
test('OpenBSD layer', openbsd_layer_test, timeout: 60)

program_sources += {'OpenBsdLayerTest': files('bsd/test/layer_test_main.cpp') + openbsd_host_sources}
program_archives += {
  'OpenBsdLayerTest': [
    static_library(
      'openbsd-layer-test',
      openbsd_test_sources,
      c_args: user_program_flags + user_visibility_flags + openbsd_flags + first_party_warning_flags,
      pic: false,
    ),
    openbsd_library,
  ],
}
program_extra_flags += {'OpenBsdLayerTest': openbsd_include_flags}
test_tool_programs += ['OpenBsdLayerTest']

#############################################################
#   The simulated radio
#
#   Radios on a software medium (sim/sim.c), driven by WirelessSim, which
#   serves the station on the ethernet and wireless classes through
#   radio.cpp, as a hardware driver would, and its test controls on the
#   name wirelesssim. Installed only in the test media, where tools/run.py
#   names software:wirelesssim on the boot command line.
#############################################################

capnp_schemas += {'wirelesssim': 'drivers/wireless/sim/wirelesssim.capnp'}

wireless_radio_sources = files('radio.cpp', '../ethernet/device.cpp') + openbsd_host_sources

program_sources += {'WirelessSim': files('sim/wirelesssim.cpp') + wireless_radio_sources}
program_archives += {
  'WirelessSim': [
    static_library(
      'wirelesssim-medium',
      files('sim/sim.c'),
      c_args: user_program_flags + user_visibility_flags + openbsd_flags + first_party_warning_flags,
      pic: false,
    ),
    openbsd_library,
  ],
}
program_schemas += {
  'WirelessSim': ['device', 'ethernet', 'wireless', 'wirelesssim', 'service_registry', 'logger'],
}
program_extra_flags += {'WirelessSim': openbsd_include_flags}

# The medium on the build machine: a station and an access point through a wrong key, joining,
# frames both ways, a rekey and the access point going away. Slow by unit-test standards, since
# net80211 takes about eight seconds to give up on an access point that stopped beaconing.
wireless_sim_test = executable(
  'wireless-sim-test',
  files('sim/sim_test_main.cpp') + openbsd_host_sources,
  cpp_args: ['-std=gnu++23'] + openbsd_include_flags + first_party_warning_flags,
  link_whole: static_library(
    'wirelesssim-test-native',
    files('sim/sim.c', 'sim/sim_test.c'),
    c_args: openbsd_flags + first_party_warning_flags,
    native: true,
  ),
  link_with: openbsd_native_library,
  native: true,
)
test('simulated wireless medium', wireless_sim_test, timeout: 120)
test_service_programs += ['WirelessSim']
test_package_manifests += files('sim/wirelesssim.json')

#############################################################
#   iwm
#
#   OpenBSD's driver for Intel's 7000, 8000 and 9000 series, with the
#   patches in external/openbsd/patches, on a PCI function iwm/iwm.cpp
#   claims, served through
#   radio.cpp as the simulator's station is. Its received frames reach
#   net80211 through bsd_wlan_inputm, which the define below names in
#   place of ieee80211_inputm. The firmware is installed from
#   firmware/iwlwifi.
#############################################################

program_sources += {
  'Iwm': files('iwm/iwm.cpp', 'dma.cpp', 'function.cpp', 'temperature.cpp') + wireless_radio_sources,
}
program_archives += {
  'Iwm': [
    static_library(
      'iwm-openbsd',
      files(openbsd_root / 'dev' / 'pci' / 'if_iwm.c'),
      c_args: user_program_flags + user_visibility_flags + openbsd_flags + openbsd_vendored_warning_flags + [
        '-Dieee80211_inputm=bsd_wlan_inputm',
      ],
      pic: false,
    ),
    static_library(
      'iwm-softc',
      files('iwm/killswitch.c', 'iwm/beacon.c', 'iwm/power.c', 'iwm/timeouts.c', 'iwm/scan.c', 'iwm/thermometer.c'),
      # if_iwmreg.h defines static functions only if_iwm.c calls.
      c_args: user_program_flags + user_visibility_flags + openbsd_flags + first_party_warning_flags + [
        '-Wno-unused-function',
      ],
      pic: false,
    ),
    openbsd_library,
  ],
}
program_libraries += {'Iwm': ['pci']}
program_schemas += {'Iwm': ['device', 'ethernet', 'wireless', 'sensors', 'service_registry', 'logger']}
program_extra_flags += {'Iwm': openbsd_include_flags}
service_programs += ['Iwm']
package_manifests += files('iwm/iwm.json')

#############################################################
#   iwlmld
#
#   Our fork of OpenBSD's iwx, for Intel's Wi-Fi 7 cards, whose firmware
#   speaks only the MLD API: if_iwx.c here, with OpenBSD's own kept in
#   external/openbsd to diff against. Served through radio.cpp as iwm is.
#   The firmware is installed from firmware/iwlwifi.
#############################################################

program_sources += {
  'Iwlmld': files(
    'iwlmld/iwlmld.cpp',
    'iwlmld/he.cpp',
    'iwlmld/sar.cpp',
    'dma.cpp',
    'function.cpp',
    'temperature.cpp',
    '../firmware/firmware.cpp',
  ) + wireless_radio_sources,
}
program_archives += {
  'Iwlmld': [
    static_library(
      'iwlmld-driver',
      files('iwlmld/if_iwx.c'),
      # IWX_DEBUG keeps the driver's own debugging messages; iwlmld.cpp says when they are made.
      c_args: user_program_flags + user_visibility_flags + openbsd_flags + openbsd_vendored_warning_flags + [
        '-Dieee80211_inputm=bsd_wlan_inputm',
        '-DIWX_DEBUG',
      ],
      pic: false,
    ),
    openbsd_library,
  ],
}
program_libraries += {'Iwlmld': ['pci']}
program_schemas += {'Iwlmld': ['device', 'ethernet', 'wireless', 'sensors', 'acpi', 'service_registry', 'logger']}
program_extra_flags += {'Iwlmld': openbsd_include_flags}
service_programs += ['Iwlmld']
package_manifests += files('iwlmld/iwlmld.json')

# The platform's SAR tables, against the variables captured on the XPS 13.
iwlmld_sar_test = executable(
  'iwlmld-sar-test',
  files('iwlmld/sar_test.cpp', 'iwlmld/sar.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Intel SAR tables', iwlmld_sar_test)

# What the firmware is told of 802.11ax, against what Linux told it of the same access point.
iwlmld_he_test = executable(
  'iwlmld-he-test',
  files('iwlmld/he_test.cpp', 'iwlmld/he.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('Intel 802.11ax settings', iwlmld_he_test)

#############################################################
#   bwfm
#
#   OpenBSD's driver for Broadcom's cards, whose firmware runs the radio,
#   for the one in an Apple silicon Mac. Served through radio.cpp as iwm
#   is. The firmware is Apple's, which may not be distributed, and is read
#   from the boot partition (firmware/README.md).
#############################################################

if arch == 'aarch64'
  program_sources += {
    'Bwfm': files('bwfm/archive.cpp', 'bwfm/bwfm.cpp', 'dma.cpp', 'function.cpp') + wireless_radio_sources,
  }
  program_archives += {
    'Bwfm': [
      static_library(
        'bwfm-openbsd',
        files(openbsd_root / 'dev' / 'ic' / 'bwfm.c', openbsd_root / 'dev' / 'pci' / 'if_bwfm_pci.c'),
        # __HAVE_FDT has it read the card's address and board from the devicetree.
        c_args: user_program_flags + user_visibility_flags + openbsd_flags + openbsd_vendored_warning_flags + [
          '-Dieee80211_inputm=bsd_wlan_inputm',
          '-D__HAVE_FDT',
        ],
        pic: false,
      ),
      openbsd_library,
    ],
  }
  program_libraries += {'Bwfm': ['pci']}
  program_schemas += {
    'Bwfm': [
      'device',
      'devicetree',
      'ethernet',
      'filesystem',
      'gpio',
      'pci',
      'vfs',
      'wireless',
      'service_registry',
      'logger',
    ],
  }
  program_extra_flags += {'Bwfm': openbsd_include_flags}
  service_programs += ['Bwfm']
  package_manifests += files('bwfm/bwfm.json')
endif

bwfm_archive_test = executable(
  'bwfm-archive-test',
  files('bwfm/archive_test.cpp', 'bwfm/archive.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('wireless firmware archive', bwfm_archive_test)
