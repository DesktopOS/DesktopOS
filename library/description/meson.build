# The words the desktop describes controls and commands' output in, as plain values and in messages;
# see README.md. The schema's code is here, so whatever carries descriptions in its own messages, as
# automation does, links this library.

description_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines

description_shared_libraries = {}
foreach build, options : library_builds
  description_library = static_library(
    options['prefix'] + 'description',
    files('description.cpp', 'terminal.cpp', 'wire.cpp'),
    sources: system_call_generated_headers + [
      capnp_generated['description'][0],
    ],
    cpp_args: description_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  description_shared_library = custom_target(
    options['prefix'] + 'libdescription.so',
    output: [options['prefix'] + 'libdescription.so', options['prefix'] + 'libdescription.so.dbg'],
    input: [
      description_library,
      schema_libraries['description'],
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
      'libdescription.so',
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
  description_shared_libraries += {build: description_shared_library}
endforeach
description_shared_library = description_shared_libraries['production']
user_libraries += {'description': description_shared_library[0]}
test_user_libraries += {'description': description_shared_libraries['test'][0]}
user_library_schemas += {'description': ['description']}

# Everything that only looks at plain values, on the build machine.
description_test = executable(
  'description-test',
  files('description.cpp', 'description_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + meson.project_source_root() / 'common-include',
  ] + first_party_warning_flags,
)
test('descriptions', description_test)
