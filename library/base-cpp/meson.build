#############################################################
#   Desktop C++ Base Library
#
#   The C++ half of what a program links: the coroutine executor, the wrappers
#   whose interface is a C++ one rather than a call the kernel provides, and --
#   in the shared object, not in the archive -- the RPC layer and the encoding
#   underneath it.
#
#   The archive here is the executor, the error boundary that turns a system
#   call's errno back into the exception the kernel raised, and the definitions
#   of the exceptions themselves. libbase-cpp.so is that archive together with
#   base-rpc, capnp and kj, because almost everything a program does it does over
#   RPC, and an encoding every program carries a copy of is one that should be
#   loaded once instead. The archives stay for the one program that cannot load
#   anything: see library/base-rpc/meson.build.
#
#   Separate from library/base because the two have different obligations.
#   libbase exports a C ABI and is callable from any language; everything here is
#   C++ and will depend on libc++ once user space has one. Keeping them apart is
#   what lets libbase stay free of C++ runtime symbols.
#
#   The namespace and the header paths are shared with libbase: a program says
#   desktop::base and includes <base/...> whichever library the definition comes
#   from, so which of the two carries a given function is a build question rather
#   than something a caller spells differently.
#############################################################

base_cpp_library_flags = user_flags + user_visibility_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
]

base_cpp_library = static_library(
  'base-cpp',
  files('error.cpp', 'exception.cpp', 'executor.cpp'),
  # The interface headers end with the generated calls.h, so it has to be
  # written before anything that reaches one of them compiles.
  sources: system_call_generated_headers,
  c_args: base_cpp_library_flags + first_party_warning_flags,
  cpp_args: base_cpp_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

# The shared object. From this library and base-rpc it exports what
# desktop/export.h marked -- the Executor, the Awaitable, and the RPC client,
# server and message. From capnp and kj it exports everything, which is what
# library/capnp/meson.build's lack of user_visibility_flags decides: a program
# includes upstream's headers, so upstream's definitions have to be reachable.
#
# All four archives are taken whole. capnp and kj especially: a program reaches
# past base-rpc into the encoding itself -- apps/test/test.cpp builds its own
# MallocMessageBuilder -- so an object holding only the parts base-rpc referred
# to would not be what the archives were.
#
# --no-undefined against both libraries below it is the whole of the layering
# this file claims: the coroutine runtime reaches libc++ for the allocation a
# frame needs and the base library for its system calls, and the encoding
# reaches the same two and nothing else.
base_cpp_shared_library = custom_target(
  'libbase-cpp.so',
  output: ['libbase-cpp.so', 'libbase-cpp.so.dbg'],
  input: [
    base_cpp_library,
    base_rpc_library,
    capnp_library,
    kj_library,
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
    'libbase-cpp.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '@INPUT1@',
    '@INPUT2@',
    '@INPUT3@',
    '--no-whole-archive',
    '@INPUT4@',
    '@INPUT5@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)
