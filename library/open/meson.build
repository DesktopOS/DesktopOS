# Intents, single instances, recent documents, and the Open service's interface, which the
# programs it opens, the desktop that opens them and the file dialogs that reach it all use; see
# services/open.md. The schema's code is here rather than in each, as libwindow.so carries the
# window schema.

open_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

open_shared_libraries = {}
foreach build, options : library_builds
  open_library = static_library(
    options['prefix'] + 'open',
    files('entries.cpp', 'instance.cpp', 'intent.cpp', 'recent.cpp'),
    sources: system_call_generated_headers + [capnp_generated['open'][0], capnp_rpc_generated['open']],
    cpp_args: open_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  open_shared_library = custom_target(
    options['prefix'] + 'libopen.so',
    output: [options['prefix'] + 'libopen.so', options['prefix'] + 'libopen.so.dbg'],
    input: [
      open_library,
      schema_libraries['open'],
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
      'libopen.so',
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
  open_shared_libraries += {build: open_shared_library}
endforeach
open_shared_library = open_shared_libraries['production']
user_libraries += {'open': open_shared_library[0]}
test_user_libraries += {'open': open_shared_libraries['test'][0]}
user_library_schemas += {'open': ['open']}
