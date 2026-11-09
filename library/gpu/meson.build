gpu_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

gpu_schema_headers = []
foreach schema : ['device', 'display', 'gpu', 'service_registry']
  gpu_schema_headers += [capnp_generated[schema][0], capnp_rpc_generated[schema]]
endforeach

gpu_shared_libraries = {}
foreach build, options : library_builds
  gpu_library = static_library(
    options['prefix'] + 'gpu',
    files('native.cpp'),
    sources: system_call_generated_headers + gpu_schema_headers,
    cpp_args: gpu_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  gpu_shared_library = custom_target(
    options['prefix'] + 'libgpu.so',
    output: [options['prefix'] + 'libgpu.so', options['prefix'] + 'libgpu.so.dbg'],
    input: [
      gpu_library,
      schema_libraries['device'],
      schema_libraries['display'],
      schema_libraries['gpu'],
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
      'libgpu.so',
      '--no-undefined',
      '--whole-archive',
      '@INPUT0@',
      '@INPUT1@',
      '@INPUT2@',
      '@INPUT3@',
      '--no-whole-archive',
      '@INPUT4@',
      '@INPUT5@',
      '@INPUT6@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )
  gpu_shared_libraries += {build: gpu_shared_library}
endforeach
gpu_shared_library = gpu_shared_libraries['production']
user_libraries += {'gpu': gpu_shared_library[0]}
test_user_libraries += {'gpu': gpu_shared_libraries['test'][0]}
user_library_schemas += {'gpu': ['device', 'display', 'gpu']}
