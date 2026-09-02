#############################################################
#   Desktop File System Library
#
#   The half of a file system that is the same in every format: reading the
#   volume, caching the pages of every open file, answering the page faults on
#   them, and everything a file system service does that is not the format --
#   opening the partition layer, answering probe and mount, and narrowing a
#   mount that asked for less than the device allows. Its headers are in
#   user-include/filesystem.
#
#   A library rather than a list of source files, which is what it was. The
#   reason it could not be one was that library/ was read before the schemas
#   existed; see the Programs section of the top-level meson.build.
#
#   What a format program is left with is the format: fat.cpp says what the
#   bytes mean and fatformat.cpp answers the questions this library asks. That
#   claim is what services/files.md is about, and it is stronger now that the
#   rest is an object rather than three files each program compiled.
#
#   ArchiveFs links none of this. An archive is a file system already in memory:
#   its bytes are in a pageset before the program starts, so a file of it is a
#   window onto that pageset and there is nothing to read or cache. What it does
#   use -- Entry and Format -- is header only.
#############################################################

filesystem_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

filesystem_library = static_library(
  'filesystem',
  files('reader.cpp', 'service.cpp', 'volume.cpp'),
  # The interface headers end with the generated calls.h, and the four schemas
  # this speaks are written by targets of their own.
  sources: system_call_generated_headers + [
    capnp_generated['filesystem'][0],
    capnp_rpc_generated['filesystem'],
    capnp_generated['volume'][0],
    capnp_rpc_generated['volume'],
    capnp_generated['block'][0],
    capnp_rpc_generated['block'],
    capnp_generated['service_registry'][0],
    capnp_rpc_generated['service_registry'],
  ],
  c_args: filesystem_library_flags + first_party_warning_flags,
  cpp_args: filesystem_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

# Two of the four interfaces are taken whole, and the other two are not named:
# filesystem and service_registry are inside libbase-cpp.so, which every program
# that loads this one also loads. What is left is the two this library is alone
# in speaking -- the partition layer it mounts from and the device underneath it.
filesystem_shared_library = custom_target(
  'libfilesystem.so',
  output: ['libfilesystem.so', 'libfilesystem.so.dbg'],
  input: [
    filesystem_library,
    schema_libraries['volume'],
    schema_libraries['block'],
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
    'libfilesystem.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '@INPUT1@',
    '@INPUT2@',
    '--no-whole-archive',
    '@INPUT3@',
    '@INPUT4@',
    '@INPUT5@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'filesystem': filesystem_shared_library[0]}
user_library_schemas += {'filesystem': ['volume', 'block']}
