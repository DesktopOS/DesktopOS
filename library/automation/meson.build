# Reaching windows' controls from outside them: the Automation interface's code, which the toolkit
# serves every window's controls with, and the client that lists the windows and reads, sets and
# activates their controls; see README.md. The schema's code is here rather than in each, as
# libwindow.so carries the window schema, whose Compositor calls the client makes.

automation_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines

automation_shared_libraries = {}
foreach build, options : library_builds
  automation_library = static_library(
    options['prefix'] + 'automation',
    files('automation.cpp'),
    sources: system_call_generated_headers + [
      capnp_generated['automation'][0],
      capnp_rpc_generated['automation'],
      capnp_generated['description'][0],
      capnp_generated['window'][0],
      capnp_rpc_generated['window'],
    ],
    cpp_args: automation_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  automation_shared_library = custom_target(
    options['prefix'] + 'libautomation.so',
    output: [options['prefix'] + 'libautomation.so', options['prefix'] + 'libautomation.so.dbg'],
    input: [
      automation_library,
      schema_libraries['automation'],
      window_shared_libraries[build][0],
      description_shared_libraries[build][0],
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
      'libautomation.so',
      '--no-undefined',
      '--whole-archive',
      '@INPUT0@',
      '@INPUT1@',
      '--no-whole-archive',
      '@INPUT2@',
      '@INPUT3@',
      '@INPUT4@',
      '@INPUT5@',
      '@INPUT6@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )
  automation_shared_libraries += {build: automation_shared_library}
endforeach
automation_shared_library = automation_shared_libraries['production']
user_libraries += {'automation': automation_shared_library[0]}
test_user_libraries += {'automation': automation_shared_libraries['test'][0]}
user_library_schemas += {'automation': ['automation']}
user_library_requires += {'automation': ['window', 'description']}
