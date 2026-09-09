# Window client and schema in libwindow.so; headers are in user-include/window.
# The Compositor serves this interface and links the schema separately.
# Font rasterization is provided by libfont.so. See services/windows.md.

window_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

window_library = static_library(
  'window',
  files('window.cpp'),
  # The interface headers end with the generated calls.h, and window.capnp.h is
  # written by a target of its own; neither can be compiled against before it
  # exists.
  sources: system_call_generated_headers + [
    capnp_generated['window'][0],
    capnp_rpc_generated['window'],
    capnp_generated['service_registry'][0],
    capnp_rpc_generated['service_registry'],
  ],
  c_args: window_library_flags + first_party_warning_flags,
  cpp_args: window_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

# --no-undefined against the three below it is the whole of the layering this
# file claims: a window is a channel, a pageset and a mapping, and the client
# reaches libbase-cpp for the first, libbase for the other two, and libc++ for
# the vector of events it hands back.
#
# service_registry is not named. It is in libbase-cpp.so, which every program
# that loads this one also loads.
window_shared_library = custom_target(
  'libwindow.so',
  output: ['libwindow.so', 'libwindow.so.dbg'],
  input: [
    window_library,
    schema_libraries['window'],
    base_cpp_shared_library[0],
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
    'libwindow.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '@INPUT1@',
    '--no-whole-archive',
    '@INPUT2@',
    '@INPUT3@',
    '@INPUT4@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'window': window_shared_library[0]}
user_library_schemas += {'window': ['window']}

buffer_state_test = executable(
  'buffer-state-test',
  files('buffer-state_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('window buffer ownership', buffer_state_test)
