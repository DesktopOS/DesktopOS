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
  # libunwind uses dladdr to name frames. mlibc keeps Dl_info behind its glibc option, which this
  # build does not enable, and the name only backs unw_get_proc_name, which throwing and catching
  # never call.
  #
  # Not _LIBUNWIND_IS_BAREMETAL, which would also switch frame table lookup to linker-defined bounds
  # and give up the PT_GNU_EH_FRAME lookup that dynamically loaded objects need.
  '-D_LIBUNWIND_USE_DLADDR=0',
]

# thread_atexit.cpp is first-party and everything else here is upstream. See that file for what
# libc++abi omits on non-Linux targets.
#
# It is not compiled with the -w above, which silences upstream's warnings, not ours.
#
# Apart from the archive below, and joined to it in libbase, so that only this has a test build.
cxxabi_port_libraries = {}
foreach build, options : library_builds
  cxxabi_port_libraries += {
    build: static_library(
      options['prefix'] + 'c++abi_port',
      files('thread_atexit.cpp'),
      sources: system_call_generated_headers,
      cpp_args: user_flags + user_visibility_flags + user_include + user_cxx_flags + first_party_warning_flags + options['flags'],
      pic: true,
    ),
  }
endforeach

cxxabi_library = static_library(
  'c++abi',
  libcxxabi_sources + libcxxabi_user_sources + libunwind_cpp_sources + libunwind_c_sources + libunwind_asm_sources,
  # The interface headers include their generated .calls.h, reachable through mlibc's headers, so the
  # generator must run first.
  sources: system_call_generated_headers,
  c_args: cxxabi_library_flags,
  cpp_args: cxxabi_library_flags + user_cxx_flags,
  pic: true,
)
