#############################################################
#   OpenBSD's 802.11 stack and the layer it runs on
#
#   external/openbsd holds OpenBSD kernel sources at one commit
#   (tools/openbsd-import.py). They compile unmodified against the
#   compatibility headers in bsd/include, never the C library's, which
#   is why their flags start from -nostdlibinc rather than user_include.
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
  'bsd/kern/if.c',
  'bsd/kern/init.c',
  'bsd/kern/sleep.c',
  'bsd/kern/subr.c',
  'bsd/kern/task.c',
  'bsd/kern/timeout.c',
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
if testing
  app_programs += ['OpenBsdLayerTest']
endif
