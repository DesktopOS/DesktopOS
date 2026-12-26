# Shared filesystem service, pager, cache and block-reader implementation.
# Formats implement user-include/filesystem/format.h. ArchiveFs uses its existing
# in-memory pageset without this pager/reader library. See services/files.md.

filesystem_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines

filesystem_shared_libraries = {}
foreach build, options : library_builds
  filesystem_library = static_library(
    options['prefix'] + 'filesystem',
    files('reader.cpp', 'service.cpp', 'volume.cpp'),
    # The interface headers end with their generated .calls.h, and the schemas this
    # speaks are written by targets of their own.
    sources: system_call_generated_headers + [
      capnp_generated['filesystem'][0],
      capnp_rpc_generated['filesystem'],
      capnp_generated['volume'][0],
      capnp_rpc_generated['volume'],
      capnp_generated['block'][0],
      capnp_rpc_generated['block'],
      capnp_generated['service_registry'][0],
      capnp_rpc_generated['service_registry'],
      capnp_generated['terminal'][0],
      capnp_rpc_generated['terminal'],
    ],
    c_args: filesystem_library_flags + first_party_warning_flags + options['flags'],
    cpp_args: filesystem_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  # Two of the four interfaces are linked whole. The other two, filesystem and service_registry, are
  # in libbase-cpp.so, which every program loading this one also loads. The two linked here are used
  # only by this library: the partition layer it mounts from and the block device beneath it.
  filesystem_shared_library = custom_target(
    options['prefix'] + 'libfilesystem.so',
    output: [options['prefix'] + 'libfilesystem.so', options['prefix'] + 'libfilesystem.so.dbg'],
    input: [
      filesystem_library,
      schema_libraries['volume'],
      schema_libraries['block'],
      base_cpp_shared_libraries[build][0],
      cxx_shared_library[0],
      base_shared_libraries[build][0],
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
  filesystem_shared_libraries += {build: filesystem_shared_library}
endforeach
filesystem_shared_library = filesystem_shared_libraries['production']
user_libraries += {'filesystem': filesystem_shared_library[0]}
test_user_libraries += {'filesystem': filesystem_shared_libraries['test'][0]}
user_library_schemas += {'filesystem': ['volume', 'block']}

# UTF-8, case folding and name matching are header-only, so they are tested on the build machine.
name_test = executable(
  'name-test',
  files('name_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('file names', name_test)

# The byte-range lock table every file system's FileLocks channels share, which is header-only for
# the same reason.
locks_test = executable(
  'locks-test',
  files('locks_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('byte-range locks', locks_test)

# What a volume holds unwritten and how it holds writers back, which needs nothing of the system.
unwritten_test = executable(
  'unwritten-test',
  files('unwritten_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('unwritten files', unwritten_test)
