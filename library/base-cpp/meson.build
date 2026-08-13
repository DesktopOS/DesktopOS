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

base_cpp_library_flags = user_flags + user_visibility_flags + user_include + [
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
  pic: false,
)
