#############################################################
#   Desktop C++ Runtime Library
#
#   libc++ itself, for ring three. The runtime ABI underneath it -- libc++abi
#   and libunwind -- is in library/cxxabi and is folded into library/base, for
#   the reason given there.
#
#   It sits above library/base and below library/base-cpp. libc++ needs a C
#   library and mlibc is it; nothing here calls a system call directly.
#
#   The site configuration is generated in external/libcxx-user, which explains
#   each switch. Anything compiled against these headers has to see that same
#   __config_site, which is why it is on user_include rather than named here.
#
#   Sources come from external/meson.build so that the kernel and user mode
#   build the same list from one place. The one addition is iostream.cpp, which
#   user mode has stdio to back and the kernel does not.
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
cxx_library_flags = user_library_flags + user_visibility_flags + user_include + [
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
  # from_chars_floating_point.h includes <shared/fp_bits.h>, which llvm-libc
  # publishes for libc++ to use. It is header only and reaches none of llvm-libc's
  # own C headers, so it does not put a second C library on this path: the
  # directory named is the repository root, one level above the include/ that
  # would shadow mlibc's <stdio.h>.
  '-I' + llvm_libc_include,
]

cxx_library = static_library(
  'c++',
  libcxx_sources + libcxx_user_sources,
  # The interface headers end with the generated calls.h, and mlibc's headers
  # are reachable from here, so the generator has to have run first.
  sources: system_call_generated_headers,
  c_args: cxx_library_flags,
  cpp_args: cxx_library_flags + user_cxx_flags,
  pic: true,
)

# The shared object. No version script: libc++ annotates its own boundary with
# _LIBCPP_EXPORTED_FROM_ABI and _LIBCPP_HIDE_FROM_ABI and is compiled
# -fvisibility=hidden, so what it exports is already what it means to.
#
# --no-undefined is the test. Nothing loads this yet, so what can be checked is
# that it resolves: everything libc++ wants from the C library has to come from
# libbase.so and from nowhere else, which states the layering as a link rather
# than as a comment.
cxx_shared_library = custom_target(
  'libc++.so',
  output: ['libc++.so', 'libc++.so.dbg'],
  input: [cxx_library, base_shared_library[0]],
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
    'libc++.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)
