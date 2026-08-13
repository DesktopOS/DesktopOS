#############################################################
#   Desktop C++ Runtime Library
#
#   libc++, libc++abi and libunwind, for ring three. One archive, because the
#   three are one thing to a program: a throw reaches libc++abi, which reaches
#   libunwind, and separating them would only mean three names for a dependency
#   that is never partial.
#
#   It sits above library/base and below library/base-cpp. libc++ needs a C
#   library and mlibc is it; nothing here calls a system call directly.
#
#   The site configuration is generated in external/libcxx-user, which explains
#   each switch. Anything compiled against these headers has to see that same
#   __config_site, which is why it is on user_include rather than named here.
#
#   Sources come from external/meson.build so that the kernel and user mode
#   build the same list from one place. The differences are two files:
#   iostream.cpp, which user mode has stdio to back, and libc++abi's own
#   cxa_exception_storage.cpp, which user mode can use because mlibc sets up a
#   thread control block before main and the kernel cannot.
#############################################################

# -w for the reason kernel_runtime gets it: this code is warning clean against
# its own build flags rather than against -Wall on a target its CMake has never
# heard of.
#
# The three BUILDING macros switch the libraries into building-the-library mode.
# LIBCXX_BUILDING_LIBCXXABI is what libcxx/src/exception.cpp keys on to route
# std::exception through libc++abi rather than through a fallback.
#
# -fvisibility=hidden is not optional here and is not merely this tree's policy:
# libc++ annotates its own boundary with _LIBCPP_EXPORTED_FROM_ABI and
# _LIBCPP_HIDE_FROM_ABI, and those say nothing unless the default is hidden.
# Built any other way it would export every inline function it has.
cxx_library_flags = user_flags + user_visibility_flags + user_include + [
  '-w',
  '-D_LIBCPP_BUILDING_LIBRARY',
  '-DLIBCXX_BUILDING_LIBCXXABI',
  '-D_LIBCXXABI_BUILDING_LIBRARY',
  # libc++ and libc++abi include their own private headers by a path relative to
  # src ("include/ryu/ryu.h", "include/refstring.h"), which upstream supplies as
  # target_include_directories(... PRIVATE).
  '-I' + libcxx_src,
  '-I' + libcxxabi_src,
  # libunwind's sources reach their own headers the same way.
  '-I' + libunwind_src,
  # from_chars_floating_point.h includes <shared/fp_bits.h>, which llvm-libc
  # publishes for libc++ to use. It is header only and reaches none of llvm-libc's
  # own C headers, so it does not put a second C library on this path: the
  # directory named is the repository root, one level above the include/ that
  # would shadow mlibc's <stdio.h>.
  '-I' + llvm_libc_include,
  # libunwind reaches for dladdr to put a function name on a frame. mlibc keeps
  # Dl_info behind its glibc option, which this build does not enable, and the
  # name is a debugging nicety rather than part of unwinding: it backs
  # unw_get_proc_name, which nothing on the path from throw to catch calls.
  #
  # Not _LIBUNWIND_IS_BAREMETAL, which would also switch the frame tables over to
  # linker-defined bounds and give up the PT_GNU_EH_FRAME lookup that the eventual
  # dynamic linker needs.
  '-D_LIBUNWIND_USE_DLADDR=0',
]

cxx_library = static_library(
  'c++',
  libcxx_sources + libcxx_user_sources + libcxxabi_sources + libcxxabi_user_sources + libunwind_cpp_sources + libunwind_c_sources + libunwind_asm_sources,
  # The interface headers end with the generated calls.h, and mlibc's headers
  # are reachable from here, so the generator has to have run first.
  sources: system_call_generated_headers,
  c_args: cxx_library_flags,
  cpp_args: cxx_library_flags + user_cxx_flags,
  pic: false,
)
