# Window client and schema in libwindow.so; headers are in user-include/window.
# The Compositor serves this interface and links the schema separately.
# Text is drawn by libdrawing.so through Skia. See services/windows.md.

window_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

window_shared_libraries = {}
foreach build, options : library_builds
  window_library = static_library(
    options['prefix'] + 'window',
    files('surface.cpp', 'window.cpp', 'keymap.cpp'),
    # The interface headers end with their generated .calls.h, and window.capnp.h is
    # written by a target of its own; neither can be compiled against before it
    # exists.
    sources: system_call_generated_headers + [
      capnp_generated['keyboard'][0],
      capnp_generated['window'][0],
      capnp_rpc_generated['window'],
      capnp_generated['service_registry'][0],
      capnp_rpc_generated['service_registry'],
    ],
    c_args: window_library_flags + first_party_warning_flags + options['flags'],
    cpp_args: window_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  # --no-undefined against the four libraries below: a window is a channel, a pageset and a mapping,
  # using libbase-cpp for the first, libbase for the other two, and libc++ for the event vector it
  # returns; and opening a program's first ordinary window joins its single instance through
  # libopen (services/open.md#single-instances).
  #
  # service_registry is not listed. It is in libbase-cpp.so, which every program loading this one also
  # loads.
  window_shared_library = custom_target(
    options['prefix'] + 'libwindow.so',
    output: [options['prefix'] + 'libwindow.so', options['prefix'] + 'libwindow.so.dbg'],
    input: [
      window_library,
      schema_libraries['window'],
      base_cpp_shared_libraries[build][0],
      cxx_shared_library[0],
      base_shared_libraries[build][0],
      open_shared_libraries[build][0],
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
      'libwindow.so',
      '--no-undefined',
      '--whole-archive',
      '@INPUT0@',
      '@INPUT1@',
      '--no-whole-archive',
      '@INPUT2@',
      '@INPUT3@',
      '@INPUT4@',
      '@INPUT5@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )
  window_shared_libraries += {build: window_shared_library}
endforeach
window_shared_library = window_shared_libraries['production']
user_libraries += {'window': window_shared_library[0]}
test_user_libraries += {'window': window_shared_libraries['test'][0]}
user_library_schemas += {'window': ['window']}

buffer_state_test = executable(
  'buffer-state-test',
  files('buffer-state_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('window buffer ownership', buffer_state_test)

damage_test = executable(
  'window-damage-test',
  files('damage_test.cpp'),
  native: true,
  include_directories: include_directories('../../user-include', '../../common-include'),
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('window surface damage', damage_test)

keymap_test = executable(
  'keymap-test',
  files('keymap.cpp', 'keymap_test.cpp'),
  sources: capnp_generated['keyboard'][0],
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
    '-DCAPNP_LITE=1',
  ] + capnp_include + first_party_warning_flags,
)
test('keyboard text', keymap_test)
