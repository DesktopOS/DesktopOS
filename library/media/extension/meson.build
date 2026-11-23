# libmediaextension.so: both ends of the protocol between Previewer and a media extension
# (../extensions.md#the-protocol). An extension links it, through the SDK, and implements
# <media/extension.h>'s Provider; Previewer links it for client.h, which gives what an extension
# reads and decodes as the media engine's own interfaces. It carries the protocol's schema.

media_extension_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

media_extension_shared_libraries = {}
foreach build, options : library_builds
  media_extension_library = static_library(
    options['prefix'] + 'mediaextension',
    files('client.cpp', 'protocol.cpp', 'serve.cpp'),
    sources: system_call_generated_headers + [
      capnp_generated['media_extension'][0],
      capnp_rpc_generated['media_extension'],
    ],
    cpp_args: media_extension_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  media_extension_shared_library = custom_target(
    options['prefix'] + 'libmediaextension.so',
    output: [options['prefix'] + 'libmediaextension.so', options['prefix'] + 'libmediaextension.so.dbg'],
    input: [
      media_extension_library,
      schema_libraries['media_extension'],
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
      'libmediaextension.so',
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
  media_extension_shared_libraries += {build: media_extension_shared_library}
endforeach
user_libraries += {'mediaextension': media_extension_shared_libraries['production'][0]}
test_user_libraries += {'mediaextension': media_extension_shared_libraries['test'][0]}
user_library_schemas += {'mediaextension': ['media_extension']}
