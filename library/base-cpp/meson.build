#############################################################
#   Desktop C++ Base Library
#
#   The C++ half of what a program links: the coroutine executor, the wrappers
#   whose interface is a C++ one rather than a call the kernel provides, the
#   clients that make the C library work, and -- in the shared object, not in the
#   archive -- the RPC layer and the encoding underneath it.
#
#   Separate from library/base because the two have different obligations.
#   libbase exports a C ABI and is callable from any language; everything here is
#   C++ and depends on libc++. Keeping them apart is what lets libbase stay free
#   of C++ runtime symbols.
#
#   The namespace and the header paths are shared with libbase: a program says
#   desktop::base and includes <base/...> whichever library the definition comes
#   from, so which of the two carries a given function is a build question rather
#   than something a caller spells differently.
#
#   **The C library's own clients are here.** libbase declares a table for files,
#   for logging and for entropy and cannot fill any of them: filling one means a
#   Cap'n Proto client on an executor, and both are above the C library. So the
#   descriptor table, the namespace walk it is built on, the Logger client and
#   the entropy client are in this library, and each installs itself into
#   libbase's table before a program's own code runs. That used to be a list of
#   source files a program either named or did not, which made where a program's
#   log lines went a property of its link. It is one library now, and a program
#   that wants the other answer says so -- see logToDebugPort in <base/log.h>.
#
#   The archive is all of that. libbase-cpp.so is the archive together with
#   base-rpc, capnp, kj and the interfaces those clients speak, because almost
#   everything a program does it does over RPC, and an encoding every program
#   carries a copy of is one that should be loaded once instead. The archives
#   stay for the one program that cannot load anything: see
#   library/base-rpc/meson.build.
#############################################################

base_cpp_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

# The generated headers the four clients include, as edges rather than as
# sources: Ninja cannot compile a file against a header it has still to write.
base_cpp_schema_headers = []
base_cpp_schema_libraries = []
foreach name : base_cpp_schemas
  base_cpp_schema_headers += [capnp_generated[name][0], capnp_rpc_generated[name]]
  base_cpp_schema_libraries += schema_libraries[name]
endforeach

base_cpp_library = static_library(
  'base-cpp',
  files(
    'entropy.cpp',
    'error.cpp',
    'exception.cpp',
    'executor.cpp',
    'files.cpp',
    'log.cpp',
    'spawn.cpp',
    'stats.cpp',
    'vfs.cpp',
  ),
  # The interface headers end with the generated calls.h, so it has to be
  # written before anything that reaches one of them compiles.
  sources: system_call_generated_headers + base_cpp_schema_headers,
  c_args: base_cpp_library_flags + first_party_warning_flags,
  cpp_args: base_cpp_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

# The shared object. From this library and base-rpc it exports what
# desktop/export.h marked -- the Executor, the Awaitable, and the RPC client,
# server and message. From capnp, kj and the schema archives it exports
# everything, which is what the lack of user_visibility_flags on those decides: a
# program includes upstream's headers and the generated ones, so what they
# declare has to be reachable.
#
# Every archive but the two libraries below is taken whole. capnp and kj
# especially: a program reaches past base-rpc into the encoding itself --
# apps/test/test.cpp builds its own MallocMessageBuilder -- so an object holding
# only the parts base-rpc referred to would not be what the archives were. The
# schemas for the same reason one level up: a program that names one of these
# seven interfaces resolves it here rather than linking a second copy, so all of
# each has to be present whether or not the clients in this library reached it.
#
# --no-undefined against the two libraries below it is the whole of the layering
# this file claims: the coroutine runtime reaches libc++ for the allocation a
# frame needs and the base library for its system calls, and the encoding
# reaches the same two and nothing else.
base_cpp_shared_inputs = [
  base_cpp_library,
  base_rpc_library,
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
foreach input : [cxx_shared_library[0], base_shared_library[0]]
  base_cpp_shared_arguments += '@INPUT' + base_cpp_shared_position.to_string() + '@'
  base_cpp_shared_position += 1
endforeach

base_cpp_shared_library = custom_target(
  'libbase-cpp.so',
  output: ['libbase-cpp.so', 'libbase-cpp.so.dbg'],
  input: base_cpp_shared_inputs + [cxx_shared_library[0], base_shared_library[0]],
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
