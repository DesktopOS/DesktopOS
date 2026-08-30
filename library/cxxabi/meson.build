#############################################################
#   Desktop C++ Runtime ABI
#
#   libc++abi and libunwind: the Itanium C++ ABI entry points and the stack
#   unwinder behind them. Everything a throw needs that is not the standard
#   library itself.
#
#   This is folded into library/base rather than into library/cxx, and the
#   reason is a cycle. mlibc is compiled -fexceptions, because an exception
#   raised in a callback -- a qsort comparator, an atexit handler -- has to
#   unwind back out through the C library frames between it and its handler, and
#   -fno-exceptions marks those frames nounwind so that crossing one terminates
#   instead. But -fexceptions gives mlibc landing pads, and so references to
#   __gxx_personality_v0 and _Unwind_Resume; if those came from a library above
#   it, the C library would depend on the C++ library, which depends on the C
#   library for malloc.
#
#   Putting the runtime ABI at the bottom, with the C library, is what breaks
#   that. libbase resolves its own unwinding, libc++ depends on libbase, and the
#   graph is a line rather than a loop -- which matters here more than it does
#   on a system with a mature dynamic linker, because the loader that will read
#   these is going to be written from scratch.
#
#   The price is that libbase exports the __cxa_* and _Unwind_* surface on top
#   of the C library's. That is the trade taken deliberately: a C program that
#   never throws simply never calls any of it.
#############################################################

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
