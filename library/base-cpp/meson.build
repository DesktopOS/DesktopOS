#############################################################
#   Desktop C++ Base Library
#
#   The C++ half of what a program links: the coroutine executor, and the
#   wrappers whose interface is a C++ one rather than a call the kernel provides.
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

base_cpp_library_flags = user_library_flags + user_visibility_flags + user_include + [
  '-fmacro-prefix-map=../library/=',
]

base_cpp_library = static_library(
  'base-cpp',
  files('executor.cpp'),
  # The interface headers end with the generated calls.h, so it has to be
  # written before anything that reaches one of them compiles.
  sources: system_call_generated_headers,
  c_args: base_cpp_library_flags,
  cpp_args: base_cpp_library_flags + user_cxx_flags,
  pic: true,
)

# The shared object. What it exports is what desktop/export.h marked, which is
# the Executor and Awaitable classes and nothing else.
#
# --no-undefined against both libraries below it is the whole of the layering
# this file claims: the coroutine runtime reaches libc++ for the allocation a
# frame needs and the base library for its system calls, and nothing else.
base_cpp_shared_library = custom_target(
  'libbase-cpp.so',
  output: ['libbase-cpp.so', 'libbase-cpp.so.dbg'],
  input: [base_cpp_library, cxx_shared_library[0], base_shared_library[0]],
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
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)
