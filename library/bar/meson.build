# Bar items: the BarItem interface's structures as plain values, and the publisher services serve
# their items with; see README.md. The schema's code is here rather than in each service and the
# Shell, as libopen.so carries the open schema.

bar_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

bar_library = static_library(
  'bar',
  files('wire.cpp', 'publisher.cpp'),
  sources: system_call_generated_headers + [
    capnp_generated['baritem'][0],
    capnp_rpc_generated['baritem'],
  ],
  cpp_args: bar_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

bar_shared_library = custom_target(
  'libbar.so',
  output: ['libbar.so', 'libbar.so.dbg'],
  input: [
    bar_library,
    schema_libraries['baritem'],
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
    'libbar.so',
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

user_libraries += {'bar': bar_shared_library[0]}
user_library_schemas += {'bar': ['baritem']}
