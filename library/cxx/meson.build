# User-space libc++, above libbase and below libbase-cpp. All callers use the
# same generated __config_site. Source lists come from external/meson.build;
# iostream support is enabled for user space. libc++abi/libunwind live in libbase.

# Build libc++ against libc++abi with its library-build macros and explicit ABI
# visibility annotations. Suppress warnings from external sources under our flags.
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
