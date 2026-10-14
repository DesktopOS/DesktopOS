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
  # The time zone sources reach their private headers as "include/tzdb/...", relative to
  # src/experimental, which the overlaid tzdb.cpp in the build directory is not beside.
  '-I' + libcxx_src / 'experimental',
  # libunwind's sources reach their own headers the same way.
  # from_chars_floating_point.h includes <shared/fp_bits.h>, which llvm-libc publishes for libc++.
  # It is header-only and includes none of llvm-libc's C headers. The directory is the repository
  # root, one level above the include/ that would shadow mlibc's <stdio.h>.
  '-I' + llvm_libc_include,
]

cxx_library = static_library(
  'c++',
  libcxx_sources + libcxx_user_sources,
  # The interface headers include their generated .calls.h, reachable through mlibc's headers, so the
  # generator must run first.
  sources: system_call_generated_headers,
  c_args: cxx_library_flags,
  cpp_args: cxx_library_flags + user_cxx_flags,
  pic: true,
)

# The shared object. No version script: libc++ marks its boundary with _LIBCPP_EXPORTED_FROM_ABI and
# _LIBCPP_HIDE_FROM_ABI and is compiled with -fvisibility=hidden, so its exports are already
# correct.
#
# --no-undefined checks the layering: everything libc++ needs from the C library must come from
# libbase.so.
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
