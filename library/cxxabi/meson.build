# C++ ABI and unwinding support, included in libbase.so. mlibc needs exception
# handling for callbacks that unwind through C frames; placing this runtime above
# libc++ would create a dependency cycle. See library/README.md.

cxxabi_library_flags = user_flags + user_visibility_flags + user_include + [
  '-w',
  '-D_LIBCPP_BUILDING_LIBRARY',
  '-DLIBCXX_BUILDING_LIBCXXABI',
  '-D_LIBCXXABI_BUILDING_LIBRARY',
  '-I' + libcxx_src,
  '-I' + libcxxabi_src,
  '-I' + libunwind_src,
  # libunwind reaches for dladdr to put a function name on a frame. mlibc keeps
  # Dl_info behind its glibc option, which this build does not enable, and the
  # name backs unw_get_proc_name -- which nothing on the path from throw to
  # catch calls.
  #
  # Not _LIBUNWIND_IS_BAREMETAL, which would also switch the frame tables over
  # to linker-defined bounds and give up the PT_GNU_EH_FRAME lookup that the
  # eventual loader needs.
  '-D_LIBUNWIND_USE_DLADDR=0',
]

# thread_atexit.cpp is first party and everything else here is upstream's. See
# that file for what libc++abi leaves out on a target that is not Linux.
#
# It is not compiled with the -w above, which is there to silence upstream's
# warnings rather than to hide our own.
cxxabi_port_library = static_library(
  'c++abi_port',
  files('thread_atexit.cpp'),
  sources: system_call_generated_headers,
  cpp_args: user_flags + user_visibility_flags + user_include + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

cxxabi_library = static_library(
  'c++abi',
  libcxxabi_sources + libcxxabi_user_sources + libunwind_cpp_sources + libunwind_c_sources + libunwind_asm_sources,
  link_whole: [cxxabi_port_library],
  # The interface headers end with the generated calls.h, and mlibc's headers
  # are reachable from here, so the generator has to have run first.
  sources: system_call_generated_headers,
  c_args: cxxabi_library_flags,
  cpp_args: cxxabi_library_flags + user_cxx_flags,
  pic: true,
)
