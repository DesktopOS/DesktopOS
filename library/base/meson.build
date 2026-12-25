# Desktop base library: system-call stubs, mlibc, allocator and C++ ABI runtime.
# Shared-library layout and startup dependencies are documented in library/README.md
# and library/loader.md. The static archives also support the bootstrap Loader.

# _start, the thread trampoline and the system call stubs are the only architecture-specific pieces,
# all in arch/<cpu_family>/, so adding an architecture is just a directory. The stubs are a header
# reached through the include path rather than a relative include, for the same reason.
base_arch = host_machine.cpu_family()
base_arch_dir = meson.current_source_dir() / 'arch' / base_arch

base_library_flags = user_flags + user_visibility_flags + user_include + [
  '-I' + base_arch_dir,
]

# mlibc is built in four groups, as upstream does, each with its own flags. They are separate static
# libraries only for that; link_whole folds them into the base archive, so programs still link one
# library.
mlibc_rtld_library = static_library(
  'mlibc_rtld',
  mlibc_source_groups['rtld'],
  c_args: mlibc_rtld_c_flags,
  cpp_args: mlibc_rtld_flags,
  pic: true,
)

mlibc_libc_library = static_library(
  'mlibc_libc',
  mlibc_source_groups['libc'],
  c_args: mlibc_libc_c_flags,
  cpp_args: mlibc_libc_flags,
  pic: true,
)

mlibc_math_library = static_library(
  'mlibc_math',
  mlibc_source_groups['math'],
  c_args: mlibc_musl_flags,
  pic: true,
)

mlibc_regex_library = static_library(
  'mlibc_regex',
  mlibc_source_groups['regex'],
  c_args: mlibc_musl_flags,
  pic: true,
)

# memcpy, memmove, memset, memcmp, memchr and strlen, from llvm-libc in place of mlibc's
# (user_libc_string_sources in external/meson.build). Freestanding, as llvm-libc builds itself, which
# also keeps each from being compiled into a call to itself. llvm-libc hides its namespace and gives the C names the attribute below, which makes them
# what libbase exports. strlen and memchr look for their byte a vector at a time, which llvm-libc
# makes of the compiler's vector types (clang_vector) rather than its default of a byte at a time:
# aligned vectors, so a read past the string's end stays within its page.
base_string_library = static_library(
  'base_string',
  user_libc_string_sources + files('mlibc/memchr.cpp') + (
    arch == 'x86_64' ? files('arch/x86_64/memcpy.cpp') : user_libc_memcpy_source
  ),
  cpp_args: user_flags + libc_flags + [
    '-std=gnu++23',
    '-ffreestanding',
    '-DLLVM_LIBC_FUNCTION_ATTR=[[gnu::visibility("default")]]',
    '-DLIBC_COPT_STRING_LENGTH_IMPL=clang_vector',
    '-DLIBC_COPT_FIND_FIRST_CHARACTER_IMPL=clang_vector',
    '-w',
  ],
  pic: true,
)

# The port. Compiled with the C library's flags, since it uses mlibc's internal headers; the arch
# directory and common-include are added for the system call stubs and interface.
#
# user-include is included too, the one thing programs also see: the C library heap comes from the
# same reservation base/memory.h uses, so malloc and desktop::base::allocate share one arena.
base_port_c_flags = mlibc_libc_c_flags + [
  '-I' + base_arch_dir,
  '-I' + src_root / 'common-include',
  '-I' + generated_include,
  '-I' + src_root / 'user-include',
]

# crt1.S is assembly, which Meson passes c_args; the rest is C++.
base_port_flags = base_port_c_flags + user_cxx_flags

# src/alloc is for the overlaid copies of alloc.c and alloc-aligned.c, which are written to the build
# directory and include their neighbors there. Profiling is off: upstream starts its profiler from
# the MIMALLOC_PROFILE environment variable, which MI_NO_GETENV keeps it from reading.
mimalloc_flags = [
  '-I' + mimalloc / 'include',
  '-I' + mimalloc / 'include' / 'mimalloc',
  '-I' + mimalloc / 'src' / 'alloc',
  '-DMI_BUILD_RELEASE=1',
  '-DMI_DEBUG=0',
  '-DMI_SECURE=0',
  '-DMI_GUARDED=0',
  '-DMI_PADDING=0',
  '-DMI_PROFILE=0',
  '-include',
  meson.current_source_dir() / 'mlibc' / 'mimalloc_config.h',
]

# GWP-ASan, from compiler-rt, built with the C library's flags since its platform layer here reaches
# the C library's internals; see library/guarded-allocation.md. The POSIX platform files are replaced
# by guarded.cpp, except for the mutex, which only needs pthreads. crash_handler.cpp is included for
# the double free report the allocator raises itself, and CrashReporter uses its diagnosis through
# this library.
gwp_asan = llvm_compiler_rt / 'lib'
gwp_asan_flags = ['-I' + gwp_asan]

gwp_asan_library = static_library(
  'gwp_asan',
  files(
    gwp_asan / 'gwp_asan/common.cpp',
    gwp_asan / 'gwp_asan/crash_handler.cpp',
    gwp_asan / 'gwp_asan/guarded_pool_allocator.cpp',
    gwp_asan / 'gwp_asan/platform_specific/mutex_posix.cpp',
    gwp_asan / 'gwp_asan/stack_trace_compressor.cpp',
  ),
  cpp_args: base_port_flags + gwp_asan_flags,
  pic: true,
)

# mimalloc's OS primitives, which are ours. Separate from the archive below, as library/cxxabi
# separates thread_atexit.cpp, so first_party_warning_flags applies to them but not to upstream's
# sources.
mimalloc_port_libraries = {}
foreach build, options : library_builds
  mimalloc_port_libraries += {
    build: static_library(
      options['prefix'] + 'mimalloc_port',
      files('mlibc/mimalloc_prim.c'),
      sources: [system_call_generated_headers],
      c_args: base_port_c_flags + mimalloc_flags + first_party_warning_flags + options['flags'],
      pic: true,
    ),
  }
endforeach

mimalloc_library = static_library(
  'mimalloc',
  mimalloc_sources,
  sources: [system_call_generated_headers],
  c_args: base_port_c_flags + mimalloc_flags,
  cpp_args: base_port_flags + mimalloc_flags,
  pic: true,
)

base_version_script = meson.current_source_dir() / 'base.map'

base_startup_libraries = {}
base_dynamic_libraries = {}
base_libraries = {}
base_shared_libraries = {}
foreach build, options : library_builds
  # thread_entry.S is here rather than in the startup archive with crt1.S because the Clone sysdep
  # takes its address, so it must be in the same library. Threads are created by the C library, not
  # the program.
  #
  # tlsdesc.S must be in libbase.so: calls to it are compiled into every object the loader binds, and
  # the loader fills in the pointer by finding it by name.
  base_port_library = static_library(
    options['prefix'] + 'base_port',
    files(
      'mlibc/collate.cpp',
      'mlibc/execinfo.cpp',
      'mlibc/guarded.cpp',
      'mlibc/ifaddrs.cpp',
      'mlibc/lookup.cpp',
      'mlibc/malloc.cpp',
      'mlibc/mimalloc_platform.cpp',
      'mlibc/nl_types.cpp',
      'mlibc/pty.cpp',
      'mlibc/spawn.cpp',
      'mlibc/syslog.cpp',
      'mlibc/sysdeps.cpp',
      'mlibc/temporary.cpp',
      'mlibc/thread.cpp',
      'mlibc/time.cpp',
      'mlibc/timeformat.cpp',
      'mlibc/tls.cpp',
      'mlibc/users.cpp',
      'mlibc/zone.cpp',
    ) + [base_arch_dir / 'thread_entry.S', base_arch_dir / 'tlsdesc.S'],
    # These use the system call interface, so its generated headers must exist first.
    sources: system_call_generated_headers,
    c_args: base_port_c_flags + first_party_warning_flags + options['flags'],
    # collate.cpp names ICU's functions as its version suffixes them, and sysdeps.cpp's uname gives
    # the system's version.
    cpp_args: base_port_flags + gwp_asan_flags + first_party_warning_flags + options['flags'] + [
      '-DDESKTOP_ICU_VERSION="' + icu_version + '"',
      desktop_version_flag,
    ],
    pic: true,
  )

  # Process startup, which belongs to the program image rather than the C library. _start is the entry
  # point and __mlibc_entry calls main, so neither can be in a shared object (a library referencing
  # main would only link into programs defining it).
  #
  # Programs link this and the C library does not contain it, as with crt1.o elsewhere. mlibc's rtld
  # group goes here too: built with MLIBC_STATIC_BUILD it is the startup path __dlapi_enter runs in
  # the program, and it recompiles some mlibc internals with its own flags, so a shared object taking
  # both it and the C library whole would contain duplicates.
  base_startup_library = static_library(
    options['prefix'] + 'base_startup',
    files('mlibc/entry.cpp') + [base_arch_dir / 'crt1.S'],
    sources: system_call_generated_headers,
    c_args: base_port_c_flags + first_party_warning_flags + options['flags'],
    cpp_args: base_port_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  # The equivalent for dynamically linked programs.
  #
  # It replaces both base_startup_library and mlibc's rtld: there is no in-process interpreter, since
  # the loader binds every relocation before the program runs. What remains must happen inside: the
  # thread control block, constructors, dl_iterate_phdr, and the calls the C library expects a dynamic
  # linker to answer.
  #
  # crt1.S is in both archives rather than its own: _start is a few instructions, and a program links
  # one archive or the other.
  base_dynamic_library = static_library(
    options['prefix'] + 'base_dynamic',
    files('mlibc/dynamic.cpp') + [base_arch_dir / 'crt1.S'],
    sources: system_call_generated_headers,
    c_args: base_port_c_flags + first_party_warning_flags + options['flags'],
    cpp_args: base_port_flags + first_party_warning_flags + options['flags'],
    pic: true,
  )

  base_library = static_library(
    options['prefix'] + 'base',
    files(
      'alarm.cpp',
      'clock.cpp',
      'faults.cpp',
      'files.cpp',
      'spawn.cpp',
      'log.cpp',
      'mapped.cpp',
      'memory.cpp',
      'process.cpp',
      'signal.cpp',
      'attention.cpp',
      'trace.cpp',
    ) + [system_call_stubs, base_arch_dir / 'copy.S'],
    # stubs.cpp is generated, so it is naturally ordered after its generator, but these three sources
    # include the generated headers without being generated from them. Without this edge Ninja could
    # compile them first, against stale headers from a previous configuration.
    sources: system_call_generated_headers,
    c_args: base_library_flags + first_party_warning_flags + options['flags'],
    cpp_args: base_library_flags + user_cxx_flags + first_party_warning_flags + options['flags'],
    link_whole: [
      base_port_library,
      compiler_rt_atomic_library,
      cxxabi_library,
      cxxabi_port_libraries[build],
      gwp_asan_library,
      mimalloc_library,
      mimalloc_port_libraries[build],
      mlibc_libc_library,
      mlibc_math_library,
      mlibc_regex_library,
      base_string_library,
    ],
    pic: true,
  )

  # libbase.so reuses the PIC archive objects. Startup code remains in executables.
  # This link permits unresolved mlibc loader hooks, supplied by the executable's
  # runtime support; see library/loader.md.

  base_shared_library = custom_target(
    options['prefix'] + 'libbase.so',
    output: [options['prefix'] + 'libbase.so', options['prefix'] + 'libbase.so.dbg'],
    input: [base_library, compiler_rt_library],
    depend_files: files('base.map'),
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
      'libbase.so',
      '--version-script',
      base_version_script,
      # The whole C library, since programs resolve against it regardless of what this link
      # references.
      '--whole-archive',
      '@INPUT0@',
      '--no-whole-archive',
      # Not whole: the link needs only the few builtins it references, not all 160.
      '@INPUT1@',
      '-z',
      'max-page-size=0x1000',
      '--eh-frame-hdr',
    ],
  )

  base_startup_libraries += {build: base_startup_library}
  base_dynamic_libraries += {build: base_dynamic_library}
  base_libraries += {build: base_library}
  base_shared_libraries += {build: base_shared_library}
endforeach
base_startup_library = base_startup_libraries['production']
base_dynamic_library = base_dynamic_libraries['production']
base_library = base_libraries['production']
base_shared_library = base_shared_libraries['production']

# The time zone rules local time is computed from, on the build machine against tzcode reading the
# same compiled zones; see services/time.md.
zone_test = executable(
  'zone-test',
  files('mlibc/zone.cpp', 'mlibc/zone_test.cpp'),
  native: true,
  link_with: tz_reference,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('time zones', zone_test, args: [tz_zoneinfo_directory], depends: tz_zoneinfo, timeout: 120)

# strftime() and strptime() over the C locale's names, and a made-up locale's, on the build machine.
timeformat_test = executable(
  'timeformat-test',
  files('mlibc/timeformat.cpp', 'mlibc/zone.cpp', 'mlibc/timeformat_test.cpp'),
  native: true,
  cpp_args: ['-std=gnu++23'] + first_party_warning_flags,
)
test('time formats', timeformat_test)

# The user name a user volume's label makes, and the user database's lines, on the build machine.
users_test = executable(
  'users-test',
  files('mlibc/users_test.cpp'),
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
  ] + first_party_warning_flags,
)
test('user names', users_test)
