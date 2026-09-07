#############################################################
#   Desktop Window Library
#
#   The client half of services/compositor/window.capnp: opening the compositor,
#   making a window, holding the memory it draws into, and saying what changed in
#   it. Its headers are in user-include/window.
#
#   A library rather than a list of source files, which is what it was. The
#   reason it could not be one was that library/ was read before the schemas
#   existed; see the Programs section of the top-level meson.build.
#
#   The interface is inside libwindow.so, so a program that draws links one thing
#   and gets the client and the encoding of what it speaks. The Compositor is the
#   other side and does not link this: it serves the interface rather than calling
#   it, and takes the schema archive on its own.
#
#   What is deliberately not here is drawing. The glyphs moved to
#   user-include/font once the Compositor needed them for a caption, but a
#   renderer over them has one caller each side and nothing to share yet: the
#   Console draws cells and the Compositor draws chrome.
#############################################################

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
