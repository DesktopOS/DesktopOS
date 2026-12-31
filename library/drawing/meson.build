drawing_shared_libraries = {}
foreach build, options : library_builds
  drawing_library = static_library(
    options['prefix'] + 'drawing',
    files(
      'text.cpp',
      'glass.cpp',
      'tone.cpp',
      'cube.cpp',
      'icons.cpp',
      'fit.cpp',
      'installed.cpp',
      'status.cpp',
      'vulkan.cpp',
    ),
    cpp_args: user_flags + user_visibility_flags + user_type_visibility_flags + user_include + user_cxx_flags + skia_public_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )
  drawing_shared_library = custom_target(
    options['prefix'] + 'libdrawing.so',
    output: [options['prefix'] + 'libdrawing.so', options['prefix'] + 'libdrawing.so.dbg'],
    input: [
      drawing_library,
      skia_shared_library[0],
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
      'libdrawing.so',
      '--no-undefined',
      '--whole-archive',
      '@INPUT0@',
      '--no-whole-archive',
      '@INPUT1@',
      '@INPUT2@',
      '@INPUT3@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )
  drawing_shared_libraries += {build: drawing_shared_library}
endforeach
drawing_shared_library = drawing_shared_libraries['production']
user_libraries += {'drawing': drawing_shared_library[0]}
test_user_libraries += {'drawing': drawing_shared_libraries['test'][0]}
user_library_schemas += {'drawing': []}
user_library_requires += {'drawing': ['skia']}
