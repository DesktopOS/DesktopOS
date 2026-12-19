# Desktop C++ base library: executor, service clients and C++ wrappers.
# The shared object also includes RPC, Cap'n Proto, KJ and client schemas. Static
# constructors install file and log operations into libbase. The archives
# remain available for the statically linked Loader. See library/README.md.

base_cpp_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines

# The generated headers the four clients include, as edges rather than as
# sources: Ninja cannot compile a file against a header it has still to write.
base_cpp_schema_headers = []
base_cpp_schema_libraries = []
foreach name : base_cpp_schemas
  base_cpp_schema_headers += [capnp_generated[name][0], capnp_rpc_generated[name]]
  base_cpp_schema_libraries += schema_libraries[name]
endforeach

base_cpp_libraries = {}
base_cpp_shared_libraries = {}
foreach build, options : library_builds
  base_cpp_library = static_library(
    options['prefix'] + 'base-cpp',
    files(
      'commandline.cpp',
      'counters.cpp',
      'error.cpp',
      'exception.cpp',
      'executor.cpp',
      'worker.cpp',
      'files.cpp',
      'log.cpp',
      'memoryfiles.cpp',
      'names.cpp',
      'objects.cpp',
      'pathwatch.cpp',
      'spawn.cpp',
      'stats.cpp',
      'tunnel.cpp',
      'power.cpp',
      'registry.cpp',
      'localsockets.cpp',
      'pipes.cpp',
      'rings.cpp',
      'terminals.cpp',
      'discipline.cpp',
      'sockets.cpp',
      'vfs.cpp',
      'watchset.cpp',
      'region.cpp',
    ),
    # The interface headers include their generated .calls.h, so it must be generated first.
    sources: system_call_generated_headers + base_cpp_schema_headers,
    c_args: base_cpp_library_flags + first_party_warning_flags + options['flags'],
    cpp_args: base_cpp_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  # Export annotated first-party APIs and visible Cap'n Proto/KJ/schema symbols.
  # Take these archives whole because clients can use APIs beyond this library's
  # own references. --no-undefined resolves dependencies against libc++ and libbase.
  base_cpp_shared_inputs = [
    base_cpp_library,
    base_rpc_libraries[build],
    capnp_library,
    kj_library,
  ] + base_cpp_schema_libraries

  base_cpp_shared_arguments = ['--whole-archive']
  base_cpp_shared_position = 0
  foreach input : base_cpp_shared_inputs
    base_cpp_shared_arguments += '@INPUT' + base_cpp_shared_position.to_string() + '@'
    base_cpp_shared_position += 1
  endforeach
  base_cpp_shared_arguments += ['--no-whole-archive']
  foreach input : [cxx_shared_library[0], base_shared_libraries[build][0]]
    base_cpp_shared_arguments += '@INPUT' + base_cpp_shared_position.to_string() + '@'
    base_cpp_shared_position += 1
  endforeach

  base_cpp_shared_library = custom_target(
    options['prefix'] + 'libbase-cpp.so',
    output: [options['prefix'] + 'libbase-cpp.so', options['prefix'] + 'libbase-cpp.so.dbg'],
    input: base_cpp_shared_inputs + [cxx_shared_library[0], base_shared_libraries[build][0]],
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
      'libbase-cpp.so',
      '--no-undefined',
    ] + base_cpp_shared_arguments + [
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )
  base_cpp_shared_libraries += {build: base_cpp_shared_library}
  base_cpp_libraries += {build: base_cpp_library}
endforeach
base_cpp_library = base_cpp_libraries['production']
base_cpp_shared_library = base_cpp_shared_libraries['production']
