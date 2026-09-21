#############################################################
#   LLVM runtime libraries
#
#   libc++, libc++abi and libunwind are consumed straight out of the
#   llvm-project submodule. Nothing is patched: every knob is set either in the
#   generated __config_site below or with a -D from the root meson.build. If a
#   genuine source patch ever becomes unavoidable, add it here as an explicit,
#   commented step rather than editing the submodule in place -- an in-place
#   edit is invisible to `git status` at the top level and will be silently
#   reverted by the next `git submodule update`.
#
#   The private copies these replaced were an LLVM 8 development snapshot from
#   2018 for libc++ and libc++abi, and a 2016 snapshot for libunwind. Only
#   libunwind had ever been patched, in two places, and neither patch survives:
#
#     assembly.h        undefined __USER_LABEL_PREFIX__ to empty. The clang
#                       -target x86_64-pc-elf used here already defines it
#                       empty, so this was a no-op by the time it was removed.
#     AddressSpace.hpp  deleted the __CloudABI__/__FreeBSD__/__linux__/
#                       __NetBSD__ gate around the <link.h> and DWARF-index
#                       block, to reach code the OS check was hiding from a
#                       bare "elf" triple. Upstream restructured that gate into
#                       _LIBUNWIND_USE_DL_ITERATE_PHDR, and src/config.h now
#                       sets it in the catch-all "assume an ELF system with a
#                       dl_iterate_phdr function" branch -- which is the branch
#                       this target lands in. The kernel supplies
#                       dl_iterate_phdr (see kernel/runtime/ElfExecutable.cpp),
#                       so this is correct rather than merely convenient.
#############################################################

fs = import('fs')

llvm = meson.current_source_dir() / 'llvm-project'

# A submodule that was never initialised produces an empty directory, and the
# resulting error is otherwise a wall of "file not found" from files() below.
#
# Not --depth 1: the pin is a release tag some way behind the tip of main, and
# a shallow fetch cannot reach it. This clone is large and slow.
if not fs.exists(llvm / 'libcxx' / 'include' / '__config')
  error(
    'The llvm-project submodule is empty.\n' + 'Populate it with:  git submodule update --init external/llvm-project',
  )
endif

libcxx_include = llvm / 'libcxx' / 'include'
libcxxabi_include = llvm / 'libcxxabi' / 'include'
libunwind_include = llvm / 'libunwind' / 'include'
libunwind_src = llvm / 'libunwind' / 'src'
libcxx_src = llvm / 'libcxx' / 'src'
libcxxabi_src = llvm / 'libcxxabi' / 'src'

# Two different include roots, and mixing them up produces a wall of
# "file not found" from the generated headers.
#
# llvm_libc_include is the root llvm-libc's own sources compile against: they
# spell their includes "src/__support/...", "hdr/..." and
# "include/llvm-libc-types/...", all relative to the libc directory itself. It
# is also where libc++ finds the <shared/...> headers it pulls in.
#
# llvm_libc_headers_root is what *consumers* need. The generated public headers
# include "__llvm-libc-common.h" and "llvm-libc-macros/...", which live one
# level down in include/.
llvm_libc_include = llvm / 'libc'
llvm_libc_headers_root = llvm / 'libc' / 'include'

#############################################################
# __config_site
#
# libc++ 8 could be configured entirely with -D on the command line. libc++ 22
# cannot: <__config> includes <__config_site> unconditionally, several knobs
# are #cmakedefine01 booleans that must be present as 0 or 1 rather than merely
# absent, and __configuration/hardening.h #errors outright if the hardening and
# assertion defaults are missing.
#
# Upstream's own __config_site.in is used as the template rather than a
# hand-written header, so that a knob added upstream appears here on the next
# submodule bump instead of being silently missed. Meson's 'cmake@' format
# understands both #cmakedefine and #cmakedefine01, and renders anything left
# unset as 0 or /* #undef */ exactly as CMake would.
#############################################################

libcxx_config = configuration_data()

# ABI. Version 1 with namespace __1 is the stable configuration and matches
# what the 2018 copy produced, so mangled names in existing kernel symbols and
# in Kernel.dbg do not move.
libcxx_config.set('_LIBCPP_ABI_VERSION', 1)
libcxx_config.set('_LIBCPP_ABI_NAMESPACE', '__1')
libcxx_config.set('_LIBCPP_ABI_FORCE_ITANIUM', 0)
libcxx_config.set('_LIBCPP_ABI_FORCE_MICROSOFT', 0)

# Threading. kernel/stdc is musl, including its pthread implementation, which
# is what libc++ drives through the pthread thread API.
libcxx_config.set('_LIBCPP_HAS_THREADS', 1)
libcxx_config.set('_LIBCPP_HAS_MONOTONIC_CLOCK', 1)
libcxx_config.set('_LIBCPP_HAS_THREAD_API_PTHREAD', 1)
libcxx_config.set('_LIBCPP_HAS_THREAD_API_EXTERNAL', 0)
libcxx_config.set('_LIBCPP_HAS_THREAD_API_WIN32', 0)
libcxx_config.set('_LIBCPP_HAS_THREAD_API_C11', 0)

# C library. Off since the move to llvm-libc: the only things this switch still
# controls in libc++ 22 are __mbstate_t.h, which reaches for musl's private
# <bits/alltypes.h>, and config_elast.h. Both have a better answer now --
# llvm-libc's <wchar.h> provides mbstate_t through the ordinary
# __has_include_next path, and config_elast.h has an explicit __LLVM_LIBC__
# branch. That macro comes from __llvm-libc-common.h, which every generated
# header includes, so libc++ identifies the C library on its own.
libcxx_config.set('_LIBCPP_HAS_MUSL_LIBC', 0)
libcxx_config.set('_LIBCPP_LIBC_PICOLIBC', 0)
libcxx_config.set('_LIBCPP_LIBC_NEWLIB', 0)
# On, which is the whole of how libc++ 23 identifies the C library underneath
# it. It picks the locale backend -- __locale_dir/support/llvm_libc.h, which
# is setlocale and the no_locale fallbacks rather than the *_l surface no
# freestanding libc has -- as well as mbstate_t, config_elast.h and the two
# llvm-libc pthread extensions that common-include/libc/pthread.h answers.
libcxx_config.set('_LIBCPP_LIBC_LLVM_LIBC', 1)

# Pieces a freestanding kernel has no backing for. There is no filesystem and
# no entropy source behind std::random_device; asking for either should be a
# compile error rather than a link-time surprise.
libcxx_config.set('_LIBCPP_HAS_FILESYSTEM', 0)
libcxx_config.set('_LIBCPP_HAS_RANDOM_DEVICE', 0)
libcxx_config.set('_LIBCPP_HAS_TIME_ZONE_DATABASE', 0)

# Localization is kept, because the 2018 configuration had it: locale.cpp and
# ios.cpp were both in the old source list, and kernel code uses the narrow
# stream and locale machinery they support -- kernel objects reference
# basic_istream<char>, std::locale and ios_base::init directly.
libcxx_config.set('_LIBCPP_HAS_LOCALIZATION', 1)
libcxx_config.set('_LIBCPP_HAS_UNICODE', 1)

# Wide characters, on the other hand, are used by nothing: there is not a single
# wchar_t, std::wstring or wide stream anywhere in kernel/ or drivers/. The only
# thing that wanted them was libc++'s own locale.cpp, whose wide facets pulled in
# a dozen *_l entry points (iswspace_l, towupper_l, wcscoll_l, wcsxfrm_l,
# swprintf, ...) that the C library then had to supply. Turning them off costs
# nothing here and removes that entire demand.
libcxx_config.set('_LIBCPP_HAS_WIDE_CHARACTERS', 0)

libcxx_config.set('_LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS', 0)
libcxx_config.set('_LIBCPP_INSTRUMENTED_WITH_ASAN', 0)

# Serial is the only backend that does not want a thread pool underneath it.
libcxx_config.set('_LIBCPP_PSTL_BACKEND_SERIAL', true)

# Hardening off, matching the old build: these checks are on the hot path of
# every container access, and a kernel that traps inside libc++ before the
# panic path is initialised reports nothing useful. Revisit once there is a
# working __libcpp_verbose_abort that can reach the serial console.
libcxx_config.set('_LIBCPP_HARDENING_MODE_DEFAULT', '_LIBCPP_HARDENING_MODE_NONE')
libcxx_config.set('_LIBCPP_ASSERTION_SEMANTIC_DEFAULT', '_LIBCPP_ASSERTION_SEMANTIC_IGNORE')

libcxx_config.set('_LIBCPP_ABI_DEFINES', '')

# std::unary_function was removed in C++17. libc++ 8 still defined it
# unconditionally, which is why common-include/json (cajun) compiled here for
# years: Object::Finder derives from it, purely for typedefs nothing reads.
# json is vendored, so the fix goes here rather than in its source.
#
# This is a deprecated escape hatch and upstream will eventually drop it. When
# that happens the choice is to patch cajun's two `: public std::unary_function`
# bases away or to replace the library; there is no third option, so do not
# treat this line as permanent.
libcxx_config.set(
  '_LIBCPP_EXTRA_SITE_DEFINES',
  '#define _LIBCPP_ENABLE_CXX17_REMOVED_UNARY_BINARY_FUNCTION',
)

configure_file(
  input: 'llvm-project/libcxx/include/__config_site.in',
  output: '__config_site',
  configuration: libcxx_config,
  format: 'cmake@',
)

# <__assert> includes <__assertion_handler>, which does not exist in the source
# tree under that name: it is a vendor extension point, and upstream's CMake
# copies whichever file LIBCXX_ASSERTION_HANDLER_FILE names into the generated
# include directory verbatim (configure_file ... COPYONLY). Take the stock LLVM
# one. With _LIBCPP_ASSERTION_SEMANTIC_DEFAULT set to IGNORE above it expands
# to ((void)0), so this costs nothing; replacing it with a handler that reaches
# kernel/machine is the natural way to turn hardening on later.
configure_file(
  input: 'llvm-project/libcxx/vendor/llvm/default_assertion_handler.in',
  output: '__assertion_handler',
  copy: true,
)

# <__config_site> is included unqualified, so the directory holding the
# generated header goes on the include path ahead of nothing in particular --
# it is the only file there.
libcxx_config_include = meson.current_build_dir()

# User mode's, which is a different configuration of the same library and so
# needs an include directory of its own. See the header comment there.
subdir('libcxx-user')

#############################################################
# toml11
#
# User settings use toml11's ordered representation. It is header-only in this
# build, so the settings library owns the adapter rather than exporting TOML
# implementation details through its public API.
#############################################################

toml11 = meson.current_source_dir() / 'toml11'
if not fs.exists(toml11 / 'include' / 'toml.hpp')
  error(
    'The toml11 submodule is empty.\n' + 'Populate it with: git submodule update --init external/toml11',
  )
endif
toml_include = ['-isystem' + toml11 / 'include']

#############################################################
# Source lists
#
# Deliberately a subset, and the subset both configurations share. Upstream
# builds 45 libc++ translation units; the ones left out here either need a
# filesystem, a random_device, or the global iostream objects, none of which the
# kernel has. User mode has two of the three and adds them back in
# libcxx_user_sources below. The kernel is linked with --whole-archive, so an
# unused translation unit is not free: every undefined symbol it names has to
# resolve.
#
# Paths are relative to this directory because Meson's files() refuses to
# escape upward with '..', which is the whole reason this file exists rather
# than the lists living in kernel/meson.build beside the sources they join.
#############################################################

libcxx_sources = files(
  'llvm-project/libcxx/src/algorithm.cpp',
  'llvm-project/libcxx/src/any.cpp',
  'llvm-project/libcxx/src/atomic.cpp',
  'llvm-project/libcxx/src/barrier.cpp',
  'llvm-project/libcxx/src/bind.cpp',
  'llvm-project/libcxx/src/call_once.cpp',
  'llvm-project/libcxx/src/charconv.cpp',
  'llvm-project/libcxx/src/chrono.cpp',
  'llvm-project/libcxx/src/condition_variable.cpp',
  'llvm-project/libcxx/src/condition_variable_destructor.cpp',
  'llvm-project/libcxx/src/error_category.cpp',
  'llvm-project/libcxx/src/exception.cpp',
  'llvm-project/libcxx/src/expected.cpp',
  'llvm-project/libcxx/src/functional.cpp',
  'llvm-project/libcxx/src/future.cpp',
  'llvm-project/libcxx/src/hash.cpp',
  'llvm-project/libcxx/src/ios.cpp',
  'llvm-project/libcxx/src/ios.instantiations.cpp',
  'llvm-project/libcxx/src/locale.cpp',
  'llvm-project/libcxx/src/memory.cpp',
  'llvm-project/libcxx/src/memory_resource.cpp',
  'llvm-project/libcxx/src/mutex.cpp',
  'llvm-project/libcxx/src/mutex_destructor.cpp',
  'llvm-project/libcxx/src/new.cpp',
  'llvm-project/libcxx/src/new_handler.cpp',
  'llvm-project/libcxx/src/new_helpers.cpp',
  'llvm-project/libcxx/src/optional.cpp',
  'llvm-project/libcxx/src/ostream.cpp',
  'llvm-project/libcxx/src/random_shuffle.cpp',
  'llvm-project/libcxx/src/regex.cpp',
  # Ryu is the float-to-chars backend. It lives in its own subdirectory in
  # libc++ 22 and did not exist at all in the 2018 copy; without it, charconv.cpp
  # links to nothing.
  'llvm-project/libcxx/src/ryu/d2fixed.cpp',
  'llvm-project/libcxx/src/ryu/d2s.cpp',
  'llvm-project/libcxx/src/ryu/f2s.cpp',
  'llvm-project/libcxx/src/shared_mutex.cpp',
  'llvm-project/libcxx/src/stdexcept.cpp',
  'llvm-project/libcxx/src/string.cpp',
  'llvm-project/libcxx/src/strstream.cpp',
  'llvm-project/libcxx/src/system_error.cpp',
  'llvm-project/libcxx/src/thread.cpp',
  'llvm-project/libcxx/src/typeinfo.cpp',
  'llvm-project/libcxx/src/valarray.cpp',
  'llvm-project/libcxx/src/variant.cpp',
  'llvm-project/libcxx/src/vector.cpp',
  'llvm-project/libcxx/src/verbose_abort.cpp',
)

# What user mode adds. The global stream objects are the reason a program wants
# libc++ at all, and they need a C library with stdio behind them -- which mlibc
# is and the kernel's freestanding llvm-libc build is not asked to be.
#
# The filesystem sources go with them because user mode has _LIBCPP_HAS_FILESYSTEM
# on and the kernel does not; see the comment on that switch in
# libcxx-user/meson.build for what is and is not behind it. int128_builtins.cpp
# is left out of the directory: it is a compiler-rt builtin that lives here for
# historical reasons, and library/compiler-rt already supplies it.
#
# random.cpp and print.cpp stay out: random_device has no entropy source, and
# print needs a terminal to size. fstream.cpp is absent because it holds nothing
# outside _LIBCPP_WIN32API -- <fstream> itself is entirely inline.
libcxx_user_sources = files(
  'llvm-project/libcxx/src/filesystem/directory_entry.cpp',
  'llvm-project/libcxx/src/filesystem/directory_iterator.cpp',
  'llvm-project/libcxx/src/filesystem/filesystem_clock.cpp',
  'llvm-project/libcxx/src/filesystem/filesystem_error.cpp',
  'llvm-project/libcxx/src/filesystem/operations.cpp',
  'llvm-project/libcxx/src/filesystem/path.cpp',
  'llvm-project/libcxx/src/iostream.cpp',
)

# cxa_noexception.cpp is the -fno-exceptions build of cxa_exception.cpp and is
# mutually exclusive with it. cxa_unexpected.cpp, present in the 2018 copy, was
# removed upstream along with std::unexpected.
#
# cxa_exception_storage.cpp is absent on purpose: it would store the exception
# globals in a thread_local, and this kernel has no TLS runtime to back one.
# kernel/runtime/cxa_exception_storage.cpp provides __cxa_get_globals and
# __cxa_get_globals_fast instead, and explains itself at length.
libcxxabi_sources = files(
  'llvm-project/libcxxabi/src/abort_message.cpp',
  'llvm-project/libcxxabi/src/cxa_aux_runtime.cpp',
  'llvm-project/libcxxabi/src/cxa_default_handlers.cpp',
  'llvm-project/libcxxabi/src/cxa_demangle.cpp',
  'llvm-project/libcxxabi/src/cxa_exception.cpp',
  'llvm-project/libcxxabi/src/cxa_guard.cpp',
  'llvm-project/libcxxabi/src/cxa_handlers.cpp',
  'llvm-project/libcxxabi/src/cxa_personality.cpp',
  'llvm-project/libcxxabi/src/cxa_thread_atexit.cpp',
  'llvm-project/libcxxabi/src/cxa_vector.cpp',
  'llvm-project/libcxxabi/src/cxa_virtual.cpp',
  'llvm-project/libcxxabi/src/fallback_malloc.cpp',
  'llvm-project/libcxxabi/src/private_typeinfo.cpp',
  'llvm-project/libcxxabi/src/stdlib_exception.cpp',
  'llvm-project/libcxxabi/src/stdlib_new_delete.cpp',
  'llvm-project/libcxxabi/src/stdlib_stdexcept.cpp',
  'llvm-project/libcxxabi/src/stdlib_typeinfo.cpp',
)

# Upstream's exception globals, which user mode can use and the kernel cannot:
# they live in a thread_local, and mlibc allocates a thread control block and
# sets the thread pointer before main. The kernel substitutes
# kernel/runtime/cxa_exception_storage.cpp for exactly this reason.
libcxxabi_user_sources = files('llvm-project/libcxxabi/src/cxa_exception_storage.cpp')

# Unwind-EHABI is ARM-only and Unwind-sjlj is for setjmp/longjmp exceptions;
# both were in the old kernel source list and both compile to nothing on this
# target, so they are kept for parity rather than for effect.
libunwind_cpp_sources = files(
  'llvm-project/libunwind/src/Unwind-EHABI.cpp',
  'llvm-project/libunwind/src/libunwind.cpp',
)

libunwind_c_sources = files(
  'llvm-project/libunwind/src/Unwind-sjlj.c',
  'llvm-project/libunwind/src/UnwindLevel1-gcc-ext.c',
  'llvm-project/libunwind/src/UnwindLevel1.c',
)

libunwind_asm_sources = files(
  'llvm-project/libunwind/src/UnwindRegistersRestore.S',
  'llvm-project/libunwind/src/UnwindRegistersSave.S',
)

#############################################################
#   llvm-libc
#
#   Replaces the vendored musl that used to live in kernel/stdc. That copy was
#   stock, unmodified musl -- it had never been adapted to run in ring 0, and it
#   showed: kernel/stdc/internal/syscall.c was a zero-byte stub added only to
#   satisfy the old wildcard build, and thread/__futex.c issued a real Linux
#   `syscall` instruction. Nothing ever trapped because nothing ever contended a
#   lock (musl's __lock returns immediately while libc.threads_minus_1 is 0), so
#   the whole threading layer worked by luck rather than by design.
#
#   The split here is the one llvm-libc's baremetal support is built around:
#   llvm-libc supplies the parts of the C library that are pure computation --
#   string, stdlib, ctype, locale, strtod, printf, time -- and the kernel
#   supplies the parts that need an OS underneath them. Those live in
#   kernel/runtime/ and are listed in the "deliberately not taken" note below.
#
#   There is no upstream x86_64 baremetal configuration: libc/config/baremetal
#   covers arm, aarch64 and riscv only. So this does not go through llvm-libc's
#   CMake at all. It compiles the sources directly, exactly as the libc++ and
#   libunwind sections above already do, and sets by hand the few knobs CMake
#   would otherwise have supplied (LIBC_NAMESPACE, LIBC_COPT_PUBLIC_PACKAGING,
#   LIBC_ERRNO_MODE). Being an unsupported target combination, a submodule bump
#   is more likely to break this than the other three libraries.
#############################################################

#############################################################
# Public headers
#
# llvm-libc does not ship its public headers as files; they are generated from
# YAML by libc/utils/hdrgen, which needs PyYAML.
#
# hdrgen can filter what a header declares down to a list of --entry-point
# names, which is how upstream keeps a header honest about what its build
# actually provides. That is deliberately NOT done here, and the reason is worth
# recording because the filtered version looks obviously better.
#
# libc++ imports C names with `using ::isprint _LIBCPP_USING_IF_EXISTS;`. That
# attribute does not silently skip a name that is missing -- it declares an
# unresolved placeholder for it. libc++ then declares its own std::isprint(
# _CharT, const locale&) overload, and the placeholder makes that a hard
# "declaration conflicts with target of using declaration already in scope".
# A sparse <ctype.h> therefore breaks <locale>, <cstdio> and <memory_resource>
# outright, and the same trap is waiting behind every other C name libc++ wraps.
#
# So the headers declare everything llvm-libc knows about, and libc_sources
# below decides what is actually compiled. Declaring costs nothing -- only the
# source list reaches the --whole-archive link -- and calling something that was
# declared but not built is an unresolved symbol at link time, which is a clear
# enough failure.
#
# Generating rather than committing the output is the point: a committed copy
# would recreate the vendored-and-drifting situation this replaces.
#############################################################

# PyYAML is a genuinely new build prerequisite, and on a Homebrew python it
# cannot simply be pip-installed: that interpreter is PEP 668 externally
# managed, and there is no python-pyyaml formula. Hence the hdrgen_python
# option -- point it at any interpreter that has PyYAML, for instance one from
#   python3 -m venv .venv && .venv/bin/pip install pyyaml
# rather than being forced to modify the system interpreter.
python_module = import('python')
libc_python = python_module.find_installation(
  get_option('hdrgen_python'),
  modules: ['yaml'],
  required: false,
)

if not libc_python.found()
  error(
    'llvm-libc\'s header generator (libc/utils/hdrgen) needs a python3 with PyYAML,\n' + 'and "' + get_option(
      'hdrgen_python',
    ) + '" either was not found or lacks it.\n\n' + 'Homebrew\'s python is externally managed (PEP 668) and has no pyyaml formula,\n' + 'so the least invasive fix is a virtualenv:\n' + '    python3 -m venv .venv && .venv/bin/pip install pyyaml\n' + '    meson configure build -Dhdrgen_python=$PWD/.venv/bin/python3\n\n' + 'To use the system interpreter instead:\n' + '    python3 -m pip install --break-system-packages pyyaml',
  )
endif

hdrgen = files('llvm-project/libc/utils/hdrgen/main.py')

# Meson custom_target outputs cannot contain a path separator, so the <sys/...>
# headers are generated by a nested subdir instead -- see libc-headers/.
# Three of llvm-libc's headers are deliberately absent, all for the same
# reason: their types are defined only for Linux and #error out on anything
# else. This is the sharpest edge of building an unsupported target.
#
#   pthread.h   llvm-libc-types/__mutex_type.h and pthread_once_t.h both
#               #error "not defined for the target platform". The kernel owns
#               <pthread.h> outright instead -- common-include/libc/pthread.h.
#   threads.h   same __mutex_type. Nothing includes it: libc++ only reaches
#               for <threads.h> under _LIBCPP_HAS_THREAD_API_C11, which is 0.
#   signal.h    llvm-libc-types/sigset_t.h wants __NSIGSET_WORDS, a Linux
#               macro. Nothing outside dead boost branches includes it, so
#               there is nothing to replace it with; a call site that appears
#               later should fail loudly rather than find a stub.
#
# Every other header in this list was verified to preprocess cleanly on its own
# against the kernel's real flags, which is worth re-checking after a bump.
libc_headers = [
  'assert',
  'complex',
  'ctype',
  'dirent',
  'dlfcn',
  'elf',
  'endian',
  'errno',
  'fcntl',
  'features',
  'fenv',
  'float',
  'inttypes',
  'limits',
  'link',
  'locale',
  'malloc',
  'math',
  'nl_types',
  'sched',
  'setjmp',
  'stdint',
  'stdio',
  'stdlib',
  'string',
  'strings',
  'time',
  'uchar',
  'unistd',
  'wchar',
  'wctype',
]

# The generation itself happens one directory down. That subdirectory exists
# for exactly one reason: a custom_target writes into the build directory of the
# meson.build that declares it, and these headers need a build directory of
# their own. Left here, <string.h> and <stdio.h> would land next to the
# generated __config_site -- which is on the include path early, ahead of
# common-include/libc, so the supplements there could never shadow anything.
subdir('libc-headers')

#############################################################
# Sources
#
# One file per entry point, which is llvm-libc's own layout. Deliberately NOT
# taken, and supplied by kernel/runtime/ instead:
#
#   pthread_*     llvm-libc's implementations are futex-based and Linux-only.
#                 Its portable fallback, LIBC_THREAD_MODE_SINGLE, makes every
#                 mutex a no-op that guards nothing -- weaker than the musl it
#                 replaces, and wrong here, because this kernel is genuinely SMP
#                 with a preemptive scheduler. The kernel's versions are plain
#                 atomic spin locks, which is what kernel/sync already uses.
#   sched_yield   only exists as src/sched/linux/, i.e. a syscall.
#   sysconf       likewise src/unistd/linux/.
#   getenv        llvm-libc's reads LIBC_NAMESPACE::app, the state its Linux
#                 startup code fills in from the process's stack. There is no
#                 environment here at all.
#
# nanosleep, abort, clock_gettime and __assert_fail are in the same category but
# already existed before this migration, in kernel/kernel/interop.cpp.
#   fflush        has generic and gpu implementations only, both of which want
#                 the full __support/File machinery. console::write goes straight
#                 to the framebuffer, so the kernel's is a no-op.
#
# The stdio entries below take the baremetal variants where they exist: those
# route through __llvm_libc_stdio_write, which kernel/io/interop.cpp points at
# the console -- the same destination the writev behind musl's stdio wrote to.
# The generic ones would pull in __support/File instead. stdout and stderr are
# among them: the streams are the vendor's cookies, and these two files are the
# FILE * that names each.
#
# The *_modular.cpp beside them are not alternatives to the entry points above
# but the other half of them. llvm-libc marks each printf-family declaration
# with clang's modular_format attribute, so a call the compiler can see uses no
# floating point conversion is emitted as a call to __xxx_modular -- the same
# formatter without the float code linked in. Every entry point the generated
# header marks that way needs both halves present or the link fails.
#
# Three baremetal files call vendor hooks that the kernel has to answer:
# OSUtil/baremetal/io.cpp wants __llvm_libc_stdio_read/write and the three
# stream cookies (kernel/io/interop.cpp), OSUtil/baremetal/exit.cpp wants
# __llvm_libc_exit, and time/baremetal/timespec_get.cpp wants
# __llvm_libc_timespec_get_utc (both in kernel/runtime/libc.cpp).
#############################################################

libc_sources = files(
  'llvm-project/libc/src/ctype/isalnum.cpp',
  'llvm-project/libc/src/ctype/isalpha.cpp',
  'llvm-project/libc/src/ctype/isblank.cpp',
  'llvm-project/libc/src/ctype/iscntrl.cpp',
  'llvm-project/libc/src/ctype/isdigit.cpp',
  'llvm-project/libc/src/ctype/isgraph.cpp',
  'llvm-project/libc/src/ctype/islower.cpp',
  'llvm-project/libc/src/ctype/isprint.cpp',
  'llvm-project/libc/src/ctype/ispunct.cpp',
  'llvm-project/libc/src/ctype/isspace.cpp',
  'llvm-project/libc/src/ctype/isupper.cpp',
  'llvm-project/libc/src/ctype/isxdigit.cpp',
  'llvm-project/libc/src/ctype/tolower.cpp',
  'llvm-project/libc/src/ctype/tolower_l.cpp',
  'llvm-project/libc/src/ctype/toupper.cpp',
  'llvm-project/libc/src/ctype/toupper_l.cpp',
  'llvm-project/libc/src/errno/libc_errno.cpp',
  'llvm-project/libc/src/locale/freelocale.cpp',
  'llvm-project/libc/src/locale/locale.cpp',
  'llvm-project/libc/src/locale/localeconv.cpp',
  'llvm-project/libc/src/locale/newlocale.cpp',
  'llvm-project/libc/src/locale/setlocale.cpp',
  'llvm-project/libc/src/locale/uselocale.cpp',
  'llvm-project/libc/src/stdio/baremetal/fprintf.cpp',
  'llvm-project/libc/src/stdio/baremetal/printf.cpp',
  'llvm-project/libc/src/stdio/baremetal/printf_modular.cpp',
  'llvm-project/libc/src/stdio/baremetal/stderr.cpp',
  'llvm-project/libc/src/stdio/baremetal/stdout.cpp',
  'llvm-project/libc/src/stdio/baremetal/vfprintf.cpp',
  'llvm-project/libc/src/stdio/snprintf.cpp',
  'llvm-project/libc/src/stdio/snprintf_modular.cpp',
  'llvm-project/libc/src/stdio/sscanf.cpp',
  'llvm-project/libc/src/stdio/vasprintf.cpp',
  'llvm-project/libc/src/stdio/vasprintf_modular.cpp',
  'llvm-project/libc/src/stdio/vsnprintf.cpp',
  'llvm-project/libc/src/stdio/vsnprintf_modular.cpp',
  'llvm-project/libc/src/stdio/vsprintf.cpp',
  'llvm-project/libc/src/stdio/vsprintf_modular.cpp',
  'llvm-project/libc/src/stdlib/abs.cpp',
  'llvm-project/libc/src/stdlib/div.cpp',
  'llvm-project/libc/src/stdlib/labs.cpp',
  'llvm-project/libc/src/stdlib/ldiv.cpp',
  'llvm-project/libc/src/stdlib/llabs.cpp',
  'llvm-project/libc/src/stdlib/lldiv.cpp',
  'llvm-project/libc/src/stdlib/strtod.cpp',
  'llvm-project/libc/src/stdlib/strtod_l.cpp',
  'llvm-project/libc/src/stdlib/strtof.cpp',
  'llvm-project/libc/src/stdlib/strtof_l.cpp',
  'llvm-project/libc/src/stdlib/strtol.cpp',
  'llvm-project/libc/src/stdlib/strtold.cpp',
  'llvm-project/libc/src/stdlib/strtold_l.cpp',
  'llvm-project/libc/src/stdlib/strtoll.cpp',
  'llvm-project/libc/src/stdlib/strtoul.cpp',
  'llvm-project/libc/src/stdlib/strtoull.cpp',
  'llvm-project/libc/src/string/memchr.cpp',
  'llvm-project/libc/src/string/memcmp.cpp',
  'llvm-project/libc/src/string/memcpy.cpp',
  'llvm-project/libc/src/string/memmove.cpp',
  'llvm-project/libc/src/string/memset.cpp',
  'llvm-project/libc/src/string/strcat.cpp',
  'llvm-project/libc/src/string/strcmp.cpp',
  'llvm-project/libc/src/string/strcoll_l.cpp',
  'llvm-project/libc/src/string/strcpy.cpp',
  'llvm-project/libc/src/string/strerror_r.cpp',
  'llvm-project/libc/src/string/strlen.cpp',
  'llvm-project/libc/src/string/strncmp.cpp',
  'llvm-project/libc/src/string/strncpy.cpp',
  'llvm-project/libc/src/string/strxfrm_l.cpp',
  'llvm-project/libc/src/time/baremetal/timespec_get.cpp',
  'llvm-project/libc/src/time/mktime.cpp',
  'llvm-project/libc/src/time/strftime_l.cpp',
  'llvm-project/libc/src/time/time_utils.cpp',
  # Support code the above pull in that is not itself an entry point.
  'llvm-project/libc/src/__support/StringUtil/error_to_string.cpp',
  'llvm-project/libc/src/__support/OSUtil/baremetal/io.cpp',
  'llvm-project/libc/src/__support/OSUtil/baremetal/exit.cpp',
)

#############################################################
# Compile flags
#
# LIBC_NAMESPACE and LIBC_COPT_PUBLIC_PACKAGING are what CMake would pass. The
# first is the internal namespace everything is defined in; the second is what
# makes LLVM_LIBC_FUNCTION emit the public C symbol as an alias of it. Without
# the second, nothing in the archive has an external name and every reference
# from the kernel goes unresolved.
#
# LIBC_ERRNO_MODE_SHARED is the load-bearing one. The default for a full build
# is LIBC_ERRNO_MODE_THREAD_LOCAL, and this kernel has no TLS runtime -- no
# PT_TLS, no FS_BASE -- which is the same wall the libc++abi exception globals
# hit (see kernel/runtime/cxa_exception_storage.cpp). SHARED makes errno a
# single global int. That is not C-conforming under threads, and it is the
# honest description of what the musl build did in practice anyway.
#############################################################

# LIBC_FULL_BUILD selects llvm-libc's own types over an assumed host libc's --
# hdr/types/FILE.h and the rest of hdr/ switch on it. Without it the sources
# fall into "overlay mode" and try to include a system <stdio.h>.
libc_flags = [
  '-DLIBC_NAMESPACE=__llvm_libc',
  '-DLIBC_COPT_PUBLIC_PACKAGING',
  '-DLIBC_FULL_BUILD',
  '-DLIBC_ERRNO_MODE=LIBC_ERRNO_MODE_SHARED',
  '-I' + llvm_libc_include,
]

#############################################################
#   Boost
#
#   Header-only, consumed straight out of the boost submodule. The private copy
#   this replaced was Boost 1.61 (2016), unpacked as a single installed header
#   tree under common-include/boost.
#
#   It had been imported verbatim, but it did not stay that way: the tree-wide
#   camelCase rename reached into smart_ptr/intrusive_ptr.hpp and renamed the
#   two customization points it calls, so the kernel defined
#   intrusivePtrAddRef/intrusivePtrRelease. Upstream calls
#   intrusive_ptr_add_ref/intrusive_ptr_release and finds them by ADL, so those
#   two names in desktop/object.h are now an interface with Boost rather than a
#   style choice -- see the naming exceptions in .clang-tidy.
#
#   Boost is a superproject: there is no single include/ directory, and every
#   library is its own git submodule under libs/ with its own include root.
#   Only the libraries listed below are initialised. That is what
#   tools/boostdep computes as the closure of what is actually used -- the
#   kernel's boost::noncopyable, boost::intrusive and boost::intrusive_ptr, and
#   the Loader's boost::json:
#
#       git -C external/boost submodule update --init tools/boostdep
#       cd external/boost && for lib in core intrusive smart_ptr json; do
#           python3 tools/boostdep/depinst/depinst.py -X src -X test -u $lib
#       done
#
#   So a new #include <boost/...> does not simply resolve. Re-run the above for
#   the library it comes from and add whatever it pulls in to the list.
#############################################################

boost = meson.current_source_dir() / 'boost'

boost_libs = [
  'assert',
  'config',
  'core',
  'intrusive',
  'move',
  'smart_ptr',
  'throw_exception',
  # boost::json and what it reaches. Only the Loader compiles against these --
  # see program_extra_flags in the top-level meson.build -- but the include list is
  # one list, because which libraries are populated is a property of the
  # checkout rather than of who is compiling.
  'compat',
  'container',
  'container_hash',
  'describe',
  'endian',
  'headers',
  'json',
  'mp11',
  'predef',
  'system',
  'variant2',
  'winapi',
]

# -isystem rather than -I, which is what first_party_warning_flags in the top
# level meson.build is separated out for: boost is header only, so unlike every
# other submodule it is compiled as part of first party targets and is held to
# their -Werror. A compiler bump then fails the build over a warning inside
# boost's headers that nobody here can fix -- clang 23 alone found two. -isystem
# says what is true of these directories rather than naming each diagnostic they
# might produce.
boost_include = []
boost_missing = []

foreach lib : boost_libs
  boost_include += '-isystem' + boost / 'libs' / lib / 'include'
  # An uninitialised submodule is an empty directory, and the resulting error is
  # otherwise a wall of "file not found" from the first kernel header that
  # includes boost.
  if not fs.exists(boost / 'libs' / lib / 'include' / 'boost')
    boost_missing += 'libs/' + lib
  endif
endforeach

if boost_missing.length() > 0
  error(
    'These Boost submodules are empty: ' + ' '.join(boost_missing) + '\n\n' + 'Populate them with:\n' + '    git submodule update --init external/boost\n' + '    git -C external/boost submodule update --init ' + ' '.join(
      boost_missing,
    ),
  )
endif

#############################################################
#   ACPICA
#
#   Consumed straight out of the acpica submodule: the sources below build into
#   the Acpi service, alongside services/acpi/acpi_os.cpp, which is the operating
#   system layer for them. Nothing here is in the kernel -- see
#   services/acpi/acpi.md. The private copy this replaced was ACPICA 20160527,
#   split across common-include/acpi and drivers/Acpi/components.
#
#   That copy was verbatim upstream apart from one edit, which the generated
#   acenv.h below carries forward: acenv.h ends its chain of host configuration
#   headers with "#error Unknown target environment", and ACPICA has no hook for
#   a platform it does not ship a header for. See tools/patch-acenv.py.
#############################################################

acpica = meson.current_source_dir() / 'acpica'

if not fs.exists(acpica / 'source' / 'include' / 'acpi.h')
  error(
    'The acpica submodule is empty. Populate it with:\n' + '    git submodule update --init external/acpica',
  )
endif

acenv_tool = find_program(src_root / 'tools' / 'patch-acenv.py')

acpica_acenv = custom_target(
  'acenv.h',
  input: files('acpica/source/include/platform/acenv.h'),
  output: 'acenv.h',
  command: [acenv_tool, '@INPUT@', '@OUTPUT@'],
)

# The patched acenv.h is force-included rather than put on the include path
# ahead of the submodule's: a quoted #include is resolved from the including
# file's own directory first, so acpi.h always finds the acenv.h sitting beside
# it and no -I can shadow that. Arriving first, with the same __ACENV_H__
# guard, is the only way to substitute for it.
acpica_include = [
  '-I' + acpica / 'source' / 'include',
  # The generated acenv.h no longer sits beside the headers it includes by bare
  # name, so the directory it came from has to be on the path: acgcc.h for the
  # compiler branch of its chain, and everything the other branches name.
  '-I' + acpica / 'source' / 'include' / 'platform',
  # Where the generated acenv.h finds acdesktop.h.
  '-I' + src_root / 'common-include' / 'acpi',
  '-include',
  meson.current_build_dir() / 'acenv.h',
]

# Everything under source/components except debugger/ and disassembler/ -- an
# interactive AML console the kernel does not expose, and a disassembler only
# iASL needs -- plus the two files that exist to serve them:
#
#   rsdump.c        resource descriptor dumps, called from the debugger only.
#   utresdecode.c   the strings those dumps print, compiled out entirely unless
#                   ACPI_DEBUG_OUTPUT, ACPI_DISASSEMBLER or ACPI_DEBUGGER is
#                   set. acdesktop.h sets none of the three.
#
# and utprint.c, which defines snprintf, vsnprintf and sprintf for hosts that
# have none. acdesktop.h sets ACPI_USE_SYSTEM_CLIBRARY, so those come from mlibc.
# A duplicate there is silently preferred rather than refused, which is a worse
# failure than a link error, so the file stays out.
# Nothing else needs the file: the AcpiUt* helpers it also defines are declared
# in acclib.h, which accommon.h includes only under
# #ifndef ACPI_USE_SYSTEM_CLIBRARY -- the same guard utclib.c wraps its entire
# module in, which is why that one can stay in the list below and compile to
# nothing.
#
# To regenerate after a submodule bump:
#   cd external/acpica/source/components && find . -name '*.c' | sort
acpica_sources = files(
  'acpica/source/components/dispatcher/dsargs.c',
  'acpica/source/components/dispatcher/dscontrol.c',
  'acpica/source/components/dispatcher/dsdebug.c',
  'acpica/source/components/dispatcher/dsfield.c',
  'acpica/source/components/dispatcher/dsinit.c',
  'acpica/source/components/dispatcher/dsmethod.c',
  'acpica/source/components/dispatcher/dsmthdat.c',
  'acpica/source/components/dispatcher/dsobject.c',
  'acpica/source/components/dispatcher/dsopcode.c',
  'acpica/source/components/dispatcher/dspkginit.c',
  'acpica/source/components/dispatcher/dsutils.c',
  'acpica/source/components/dispatcher/dswexec.c',
  'acpica/source/components/dispatcher/dswload.c',
  'acpica/source/components/dispatcher/dswload2.c',
  'acpica/source/components/dispatcher/dswscope.c',
  'acpica/source/components/dispatcher/dswstate.c',
  'acpica/source/components/events/evevent.c',
  'acpica/source/components/events/evglock.c',
  'acpica/source/components/events/evgpe.c',
  'acpica/source/components/events/evgpeblk.c',
  'acpica/source/components/events/evgpeinit.c',
  'acpica/source/components/events/evgpeutil.c',
  'acpica/source/components/events/evhandler.c',
  'acpica/source/components/events/evmisc.c',
  'acpica/source/components/events/evregion.c',
  'acpica/source/components/events/evrgnini.c',
  'acpica/source/components/events/evsci.c',
  'acpica/source/components/events/evxface.c',
  'acpica/source/components/events/evxfevnt.c',
  'acpica/source/components/events/evxfgpe.c',
  'acpica/source/components/events/evxfregn.c',
  'acpica/source/components/executer/exconcat.c',
  'acpica/source/components/executer/exconfig.c',
  'acpica/source/components/executer/exconvrt.c',
  'acpica/source/components/executer/excreate.c',
  'acpica/source/components/executer/exdebug.c',
  'acpica/source/components/executer/exdump.c',
  'acpica/source/components/executer/exfield.c',
  'acpica/source/components/executer/exfldio.c',
  'acpica/source/components/executer/exmisc.c',
  'acpica/source/components/executer/exmutex.c',
  'acpica/source/components/executer/exnames.c',
  'acpica/source/components/executer/exoparg1.c',
  'acpica/source/components/executer/exoparg2.c',
  'acpica/source/components/executer/exoparg3.c',
  'acpica/source/components/executer/exoparg6.c',
  'acpica/source/components/executer/exprep.c',
  'acpica/source/components/executer/exregion.c',
  'acpica/source/components/executer/exresnte.c',
  'acpica/source/components/executer/exresolv.c',
  'acpica/source/components/executer/exresop.c',
  'acpica/source/components/executer/exserial.c',
  'acpica/source/components/executer/exstore.c',
  'acpica/source/components/executer/exstoren.c',
  'acpica/source/components/executer/exstorob.c',
  'acpica/source/components/executer/exsystem.c',
  'acpica/source/components/executer/extrace.c',
  'acpica/source/components/executer/exutils.c',
  'acpica/source/components/hardware/hwacpi.c',
  'acpica/source/components/hardware/hwesleep.c',
  'acpica/source/components/hardware/hwgpe.c',
  'acpica/source/components/hardware/hwpci.c',
  'acpica/source/components/hardware/hwregs.c',
  'acpica/source/components/hardware/hwsleep.c',
  'acpica/source/components/hardware/hwtimer.c',
  'acpica/source/components/hardware/hwvalid.c',
  'acpica/source/components/hardware/hwxface.c',
  'acpica/source/components/hardware/hwxfsleep.c',
  'acpica/source/components/namespace/nsaccess.c',
  'acpica/source/components/namespace/nsalloc.c',
  'acpica/source/components/namespace/nsarguments.c',
  'acpica/source/components/namespace/nsconvert.c',
  'acpica/source/components/namespace/nsdump.c',
  'acpica/source/components/namespace/nsdumpdv.c',
  'acpica/source/components/namespace/nseval.c',
  'acpica/source/components/namespace/nsinit.c',
  'acpica/source/components/namespace/nsload.c',
  'acpica/source/components/namespace/nsnames.c',
  'acpica/source/components/namespace/nsobject.c',
  'acpica/source/components/namespace/nsparse.c',
  'acpica/source/components/namespace/nspredef.c',
  'acpica/source/components/namespace/nsprepkg.c',
  'acpica/source/components/namespace/nsrepair.c',
  'acpica/source/components/namespace/nsrepair2.c',
  'acpica/source/components/namespace/nssearch.c',
  'acpica/source/components/namespace/nsutils.c',
  'acpica/source/components/namespace/nswalk.c',
  'acpica/source/components/namespace/nsxfeval.c',
  'acpica/source/components/namespace/nsxfname.c',
  'acpica/source/components/namespace/nsxfobj.c',
  'acpica/source/components/parser/psargs.c',
  'acpica/source/components/parser/psloop.c',
  'acpica/source/components/parser/psobject.c',
  'acpica/source/components/parser/psopcode.c',
  'acpica/source/components/parser/psopinfo.c',
  'acpica/source/components/parser/psparse.c',
  'acpica/source/components/parser/psscope.c',
  'acpica/source/components/parser/pstree.c',
  'acpica/source/components/parser/psutils.c',
  'acpica/source/components/parser/pswalk.c',
  'acpica/source/components/parser/psxface.c',
  'acpica/source/components/resources/rsaddr.c',
  'acpica/source/components/resources/rscalc.c',
  'acpica/source/components/resources/rscreate.c',
  'acpica/source/components/resources/rsdumpinfo.c',
  'acpica/source/components/resources/rsinfo.c',
  'acpica/source/components/resources/rsio.c',
  'acpica/source/components/resources/rsirq.c',
  'acpica/source/components/resources/rslist.c',
  'acpica/source/components/resources/rsmemory.c',
  'acpica/source/components/resources/rsmisc.c',
  'acpica/source/components/resources/rsserial.c',
  'acpica/source/components/resources/rsutils.c',
  'acpica/source/components/resources/rsxface.c',
  'acpica/source/components/tables/tbdata.c',
  'acpica/source/components/tables/tbfadt.c',
  'acpica/source/components/tables/tbfind.c',
  'acpica/source/components/tables/tbinstal.c',
  'acpica/source/components/tables/tbprint.c',
  'acpica/source/components/tables/tbutils.c',
  'acpica/source/components/tables/tbxface.c',
  'acpica/source/components/tables/tbxfload.c',
  'acpica/source/components/tables/tbxfroot.c',
  'acpica/source/components/utilities/utaddress.c',
  'acpica/source/components/utilities/utalloc.c',
  'acpica/source/components/utilities/utascii.c',
  'acpica/source/components/utilities/utbuffer.c',
  'acpica/source/components/utilities/utcache.c',
  'acpica/source/components/utilities/utcksum.c',
  'acpica/source/components/utilities/utclib.c',
  'acpica/source/components/utilities/utcopy.c',
  'acpica/source/components/utilities/utdebug.c',
  'acpica/source/components/utilities/utdecode.c',
  'acpica/source/components/utilities/utdelete.c',
  'acpica/source/components/utilities/uterror.c',
  'acpica/source/components/utilities/uteval.c',
  'acpica/source/components/utilities/utexcep.c',
  'acpica/source/components/utilities/utglobal.c',
  'acpica/source/components/utilities/uthex.c',
  'acpica/source/components/utilities/utids.c',
  'acpica/source/components/utilities/utinit.c',
  'acpica/source/components/utilities/utlock.c',
  'acpica/source/components/utilities/utmath.c',
  'acpica/source/components/utilities/utmisc.c',
  'acpica/source/components/utilities/utmutex.c',
  'acpica/source/components/utilities/utnonansi.c',
  'acpica/source/components/utilities/utobject.c',
  'acpica/source/components/utilities/utosi.c',
  'acpica/source/components/utilities/utownerid.c',
  'acpica/source/components/utilities/utpredef.c',
  'acpica/source/components/utilities/utresrc.c',
  'acpica/source/components/utilities/utstate.c',
  'acpica/source/components/utilities/utstring.c',
  'acpica/source/components/utilities/utstrsuppt.c',
  'acpica/source/components/utilities/utstrtoul64.c',
  'acpica/source/components/utilities/uttrack.c',
  'acpica/source/components/utilities/utuuid.c',
  'acpica/source/components/utilities/utxface.c',
  'acpica/source/components/utilities/utxferror.c',
  'acpica/source/components/utilities/utxfinit.c',
  'acpica/source/components/utilities/utxfmutex.c',
)

#############################################################
#   mlibc
#
#   User space's C library, consumed straight out of the mlibc submodule. The
#   kernel's C library is llvm-libc and is unrelated: the two never meet, and a
#   program sees neither kernel_include nor anything under common-include/libc.
#
#   Built from here rather than from mlibc's own Meson, for two reasons that
#   are both hard stops rather than preferences. Its meson.build errors out on
#   meson.is_subproject(), so it cannot be a subproject; and it links, which
#   nothing in this tree can do (see the comment at the top of
#   cross/x86_64-elf.ini). What it does with -Ddefault_library=static is
#   otherwise exactly what happens below, so this is a transcription of its
#   build rather than a reinterpretation of it.
#
#   The submodule is never patched. The port lives in library/base/mlibc, in
#   the shape mlibc expects of a sysdeps directory -- abi-bits, an
#   mlibc/sysdeps.hpp naming the implemented tags, crt1, the entry point and
#   the sysdeps themselves -- so that it could be moved into sysdeps/desktop
#   and upstreamed without being rewritten.
#############################################################

mlibc = meson.current_source_dir() / 'mlibc'
mimalloc = meson.current_source_dir() / 'mimalloc'

foreach name, probe : {
  'mlibc': mlibc / 'options' / 'ansi' / 'meson.build',
  'mimalloc': mimalloc / 'include' / 'mimalloc.h',
  'frigg': meson.current_source_dir() / 'frigg' / 'include' / 'frg' / 'list.hpp',
  'freestnd-cxx-hdrs': meson.current_source_dir() / 'freestnd-cxx-hdrs' / arch / 'include' / 'type_traits',
  'libsmarter': meson.current_source_dir() / 'libsmarter' / 'include' / 'smarter.hpp',
}
  if not fs.exists(probe)
    error(
      'The ' + name + ' submodule is empty. Populate it with:\n' + '    git submodule update --init external/' + name,
    )
  endif
endforeach

mlibc_cpu = host_machine.cpu_family()

#############################################################
# mlibc: generated configuration
#
# Two headers that mlibc generates from templates in its own tree. Upstream's
# templates are used rather than hand-written headers, so that an option added
# in a later release appears here on the next submodule bump instead of being
# silently missed. Both use #mesondefine, hence format: 'meson'.
#############################################################

mlibc_conf = configuration_data()

# POSIX is the only option group this port supports, and is what its
# sysdep_supported_options equivalent would say. The rest are source
# compatibility surfaces for other systems: the Linux one additionally requires
# a set of Linux kernel headers, which do not exist here.
mlibc_conf.set10('__MLIBC_POSIX_OPTION', true)
mlibc_conf.set10('__MLIBC_LINUX_OPTION', false)
mlibc_conf.set10('__MLIBC_GLIBC_OPTION', false)
mlibc_conf.set10('__MLIBC_BSD_OPTION', false)
mlibc_conf.set10('__MLIBC_BSD_PROCDESC_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_EPOLL_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_TIMERFD_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_SIGNALFD_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_EVENTFD_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_REBOOT_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_WRAPPERS_OPTION', false)

# Whether the port ships a <bits/syscall.h> naming the system calls. This one
# does not: common-include/desktop/syscall.h is the shared definition, and the
# stubs that use it stay inside the base library.
mlibc_conf.set10('__MLIBC_SYSDEP_HAS_BITS_SYSCALL_H', false)

configure_file(
  input: files('mlibc/mlibc-config.h.in'),
  output: 'mlibc-config.h',
  format: 'meson',
  configuration: mlibc_conf,
)

mlibc_internal_conf = configuration_data()
mlibc_internal_conf.set_quoted('MLIBC_SYSTEM_NAME', 'desktop')

# Static only. The kernel's loader rejects anything but ET_EXEC and ignores
# PT_INTERP, so there is nothing to be gained from a shared build yet -- and
# MLIBC_STATIC_BUILD is what makes __dlapi_enter run the dynamic linker's
# start-up path in the program itself, which is how a static image gets its
# thread control block and its .init_array run.
mlibc_internal_conf.set10('MLIBC_STATIC_BUILD', true)

# Where the dynamic linker would look for shared objects. Unused in a static
# build, but the value has to be present: the header declares an array sized by
# the count below.
mlibc_internal_conf.set_quoted('MLIBC_DEFAULT_LIBRARY_PATHS', '/lib')
mlibc_internal_conf.set('MLIBC_NUM_DEFAULT_LIBRARY_PATHS', 1)

# All three configure mlibc's own dynamic linker, which this system does not use:
# the Loader places and binds every object, before start-up and after it, and
# nothing in this tree links mlibc's rtld into a program that has one. See
# library/loader.md.
mlibc_internal_conf.set10('MLIBC_MAP_DSO_SEGMENTS', false)
mlibc_internal_conf.set10('MLIBC_MMAP_ALLOCATE_DSO', false)
mlibc_internal_conf.set10('MLIBC_MAP_FILE_WINDOWS', false)

# The debug allocator takes a page per allocation and puts guard pages around
# it, which the bump allocator behind kSystemCallAllocate cannot sustain.
mlibc_internal_conf.set10('MLIBC_DEBUG_ALLOCATOR', false)

# ifuncs need a resolver run at load time from .rela.iplt, which nothing here
# processes.
mlibc_internal_conf.set10('MLIBC_IFUNCS_SUPPORTED', false)

configure_file(
  input: files('mlibc/internal-config.h.in'),
  output: 'internal-config.h',
  format: 'meson',
  configuration: mlibc_internal_conf,
)

#############################################################
# mlibc: include roots
#
# Transcribed from libc_include_dirs in mlibc's own meson.build, plus the
# directories the option subdirectories add to it. The order does not matter --
# no two of them claim the same header -- except that the port's own directory
# has to be reachable, since that is where abi-bits and mlibc/sysdeps.hpp live.
#############################################################

# The C headers, which is all a consumer of the C library needs. Programs and
# the libraries above them get this set; mlibc's own translation units get the
# larger one below.
mlibc_c_include = [
  '-I' + src_root / 'library' / 'base' / 'mlibc' / 'include',
  '-I' + mlibc / 'options' / 'internal' / 'include',
  '-I' + mlibc / 'options' / 'internal' / (mlibc_cpu + '-include'),
  '-I' + mlibc / 'options' / 'ansi' / 'include',
  '-I' + mlibc / 'options' / 'posix' / 'include',
  '-I' + mlibc / 'options' / 'elf' / 'include',
  '-I' + mlibc / 'options' / 'lsb' / 'include',
  '-I' + mlibc / 'options' / 'rtld' / 'include',
  '-I' + mlibc / 'options' / 'rtld' / mlibc_cpu,
  '-I' + mlibc / 'options' / 'rtld' / 'generic',
  '-I' + mlibc / 'sysdeps' / 'generic-helpers' / 'include',
  '-I' + mimalloc / 'include',
  # mlibc-config.h and internal-config.h, generated above.
  '-I' + meson.current_build_dir(),
]

# frigg is mlibc's own utility library -- containers, allocators and the
# logging sink behind mlibc::infoLogger. libsmarter is its reference counted
# pointer, which the locale objects are held by. Both are header only.
mlibc_include = mlibc_c_include
mlibc_include += ['-I' + meson.current_source_dir() / 'frigg' / 'include']
mlibc_include += ['-I' + meson.current_source_dir() / 'libsmarter' / 'include']

# Freestanding C++ headers. -nostdlibinc leaves clang's own C headers
# reachable, which covers <stddef.h> and friends, but not <type_traits>,
# <concepts> or <atomic>: those belong to a C++ standard library, and mlibc is
# compiled without one. This is the same set mlibc pulls in as a subproject when
# the compiler is not already an OS specific one.
#
# It stops at mlibc. Everything above it gets libc++, whose own <type_traits>
# would otherwise be shadowed by this one depending on the order of two -I
# flags -- which is not a way to choose a standard library.
mlibc_include += ['-I' + meson.current_source_dir() / 'freestnd-cxx-hdrs' / mlibc_cpu / 'include']

#############################################################
# mlibc: sources
#
# Read out of mlibc's own build definition rather than transcribed: the lists
# run to four hundred files and change with every release. See the docstring in
# tools/mlibc-sources.py for what it does and does not parse.
#############################################################

#############################################################
# compiler-rt: the builtins
#
# The runtime the compiler assumes exists. Clang lowers some operations into
# calls rather than instructions, and those calls have to land somewhere; until
# this was built, they landed nowhere and __muldc3, __mulsc3 and __mulxc3 were
# undefined in libbase.so.
#
# Read out of upstream's CMakeLists for the reason mlibc's lists are read out of
# its meson.build. See the docstring in tools/compiler-rt-sources.py.
#############################################################

compiler_rt_builtins = llvm / 'compiler-rt' / 'lib' / 'builtins'

compiler_rt_found = run_command(
  find_program(src_root / 'tools' / 'compiler-rt-sources.py'),
  '--root',
  compiler_rt_builtins,
  '--cpu',
  host_machine.cpu_family(),
  check: true,
)

compiler_rt_paths = []
foreach path : compiler_rt_found.stdout().strip().split('\n')
  compiler_rt_paths += compiler_rt_builtins / path
endforeach

compiler_rt_sources = files(compiler_rt_paths)

mlibc_sources_tool = find_program(src_root / 'tools' / 'mlibc-sources.py')
mlibc_overlay_tool = find_program(src_root / 'tools' / 'mlibc-overlay.py')

mlibc_stdlib_overlay = custom_target(
  'mlibc-stdlib-overlay',
  input: mlibc / 'options' / 'ansi' / 'generic' / 'stdlib.cpp',
  output: 'mlibc-stdlib.cpp',
  command: [mlibc_overlay_tool, 'stdlib', '@INPUT@', '@OUTPUT@'],
)

mlibc_unistd_overlay = custom_target(
  'mlibc-unistd-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'unistd.cpp',
  output: 'mlibc-unistd.cpp',
  command: [mlibc_overlay_tool, 'unistd', '@INPUT@', '@OUTPUT@'],
)

mlibc_rtld_main_overlay = custom_target(
  'mlibc-rtld-main-overlay',
  input: mlibc / 'options' / 'rtld' / 'generic' / 'main.cpp',
  output: 'mlibc-rtld-main.cpp',
  command: [mlibc_overlay_tool, 'rtld-main', '@INPUT@', '@OUTPUT@'],
)

mimalloc_prim_overlay = custom_target(
  'mimalloc-prim-overlay',
  input: mimalloc / 'include' / 'mimalloc' / 'prim.h',
  output: 'mimalloc-prim.h',
  command: [mlibc_overlay_tool, 'mimalloc-prim', '@INPUT@', '@OUTPUT@'],
)

mimalloc_alloc_overlay = custom_target(
  'mimalloc-alloc-overlay',
  input: mimalloc / 'src' / 'alloc.c',
  output: 'mimalloc-alloc.c',
  command: [mlibc_overlay_tool, 'mimalloc-alloc', '@INPUT@', '@OUTPUT@'],
)

mimalloc_alloc_aligned_overlay = custom_target(
  'mimalloc-alloc-aligned-overlay',
  input: mimalloc / 'src' / 'alloc-aligned.c',
  output: 'mimalloc-alloc-aligned.c',
  command: [mlibc_overlay_tool, 'mimalloc-alloc-aligned', '@INPUT@', '@OUTPUT@'],
)

mlibc_source_groups = {}

foreach group : ['libc', 'rtld', 'math', 'regex']
  found = run_command(
    mlibc_sources_tool,
    '--root',
    mlibc,
    '--group',
    group,
    '--cpu',
    mlibc_cpu,
    check: true,
  )

  sources = []
  foreach path : found.stdout().strip().split('\n')
    # options/internal/gcc-extra/cxxabi.cpp is nothing but placeholder operator
    # deletes, which abort: mlibc never writes a delete expression and only
    # needs the symbols to exist for the deleting destructors its own cxxabi
    # emits. libc++abi is in the same library as mlibc and defines the real
    # ones, so mlibc's reference resolves without leaving libbase and there is
    # nothing for a placeholder to stand in for.
    #
    # guard-abi.cpp goes with it. Its whole contribution is __cxa_pure_virtual,
    # which libc++abi's cxa_virtual.cpp also defines and defines better -- it
    # reports through abort_message rather than failing an assertion -- and two
    # definitions of it in one library is a duplicate symbol. The static guards
    # the file is named for are libc++abi's cxa_guard.cpp now.
    if path == 'options/internal/generic/allocator.cpp'
      sources += files(src_root / 'library' / 'base' / 'mlibc' / 'allocator.cpp')
    elif path == 'options/ansi/generic/stdlib.cpp'
      sources += mlibc_stdlib_overlay
    elif path == 'options/posix/generic/unistd.cpp'
      sources += mlibc_unistd_overlay
    elif path == 'options/rtld/generic/main.cpp'
      sources += mlibc_rtld_main_overlay
    elif path != 'options/internal/gcc-extra/cxxabi.cpp' and path != 'options/internal/gcc/guard-abi.cpp'
      sources += files(mlibc / path)
    endif
  endforeach

  mlibc_source_groups += {group: sources}
endforeach

mimalloc_sources = [
  mimalloc_alloc_overlay,
  mimalloc_alloc_aligned_overlay,
] + files(
  'mimalloc/src/alloc-posix.c',
  'mimalloc/src/arena.c',
  'mimalloc/src/arena-meta.c',
  'mimalloc/src/bitmap.c',
  'mimalloc/src/heap.c',
  'mimalloc/src/init.c',
  'mimalloc/src/libc.c',
  'mimalloc/src/options.c',
  'mimalloc/src/os.c',
  'mimalloc/src/page.c',
  'mimalloc/src/page-map.c',
  'mimalloc/src/random.c',
  'mimalloc/src/stats.c',
  'mimalloc/src/theap.c',
  'mimalloc/src/threadlocal.c',
)

#############################################################
# mlibc: compiler flags
#
# Transcribed from mlibc_c_args, libc_cpp_args and ld_cpp_args in mlibc's own
# meson.build. The two C++ groups differ in more than tidiness and must not be
# merged: MLIBC_BUILDING_RTLD gates whole blocks of sysdep-tags.hpp, so a libc
# built with it set links and then behaves as though it were the dynamic
# linker.
#
# These build on user_flags, so mlibc gets the same target, architecture
# and freestanding settings as everything else in ring three, and is position
# independent for the reason the libraries above it are.
#############################################################

# -fno-builtin so that mlibc's own memcpy is not compiled into a call to
# itself. -D__MLIBC_BUILDING_MLIBC opens the internal declarations its public
# headers hide from programs.
#
# _GNU_SOURCE is not here but on the two groups below that need it, and it is
# not a choice about which interfaces this system offers -- it is applied to
# mlibc's own sources and not to programs, so a program still sees the plain
# POSIX surface. mlibc depends on it internally: bits/nl_item.h defines the
# unprefixed CURRENCY_SYMBOL, MON_DECIMAL_POINT and their kind only under
# _GNU_SOURCE, and options/internal/generic/locale-defaults.cpp uses those
# spellings. Upstream never has to ask for it because g++ defines it implicitly
# everywhere and its ports are built with a cross g++; clang defines it only for
# GNU targets, and this one is x86_64-pc-elf.
#
# The musl group is the exception, and is why this is per group rather than
# shared: every one of those files opens by defining _GNU_SOURCE itself, so
# defining it on the command line as well is sixteen -Wmacro-redefined warnings
# for a macro that would be set either way.
mlibc_common_flags = user_flags + mlibc_include + [
  '-D__MLIBC_BUILDING_MLIBC',
  '-fno-builtin',
  '-fmacro-prefix-map=' + mlibc + '/=',
]

# The suppressions, in lists of their own rather than beside the defines above,
# so that every group below can end with them.
#
# -Wall switches back on each -Wno- that precedes it, and the C++ groups here
# end in user_cxx_flags, which carries one. A suppression written into the group
# itself is therefore a suppression that does not happen -- unused-function,
# vla-cxx-extension and extern-c-compat below were named here and reported by
# the compiler anyway.
mlibc_common_warning_flags = ['-Wno-unused-function']

# clang treats a call through a mismatched function pointer type as UB worth
# trapping, which mlibc's dispatch tables trip over; and it warns about the
# variable length arrays in C++ that mlibc uses deliberately.
if meson.get_compiler('c').get_id() == 'clang'
  mlibc_common_flags += ['-fno-sanitize=function']
  mlibc_common_warning_flags += ['-Wno-vla-cxx-extension']
endif

# Each group comes in two forms because each group contains both languages: the
# libc group is mostly C++ but the complex maths in options/ansi/generic is C,
# and the rtld group ends in an assembly file. Meson applies c_args to C and to
# assembly and cpp_args to C++, and passing -std=gnu++23 to a C file is an error
# rather than something the driver ignores.
#
# -fno-stack-protector because the canary lives in the thread control block,
# which these sources are what allocates: the C library cannot read through a
# thread pointer it has not set up yet.
#
# Each group is built in three pieces for the reason above: what both forms
# share, then the C++ dialect for the form that needs it, then the suppressions
# last so that nothing after them puts a warning back.
#
# -Wno-unused-template is options/posix/generic/strings.cpp's ffs_generic, the
# fallback for a target whose __builtin_ffs cannot be used -- RISC-V, where the
# builtin calls back into ffs. Neither architecture here is that, so the file
# takes the builtin and nothing instantiates the template.
#
# -Wno-unused-but-set-global is syslog.cpp's log_options, which openlog() assigns
# and nothing reads: the variable that is actually consulted is log_opt, declared
# four lines below it. Upstream's file says it is largely taken from musl, and
# the pair came across with it.
mlibc_libc_warning_flags = mlibc_common_warning_flags + [
  '-Wno-unknown-pragmas',
  '-Wno-unused-template',
  '-Wno-unused-but-set-global',
]

mlibc_libc_base_flags = mlibc_common_flags + [
  '-DFRG_HAVE_LIBC',
  '-D_GNU_SOURCE',
  '-fno-stack-protector',
]

mlibc_libc_c_flags = mlibc_libc_base_flags + mlibc_libc_warning_flags
mlibc_libc_flags = mlibc_libc_base_flags + user_cxx_flags + mlibc_libc_warning_flags

mlibc_rtld_warning_flags = mlibc_common_warning_flags + [
  '-Wno-extern-c-compat',
  '-Wno-unknown-pragmas',
]

mlibc_rtld_base_flags = mlibc_common_flags + [
  '-DMLIBC_BUILDING_RTLD',
  '-D_GNU_SOURCE',
  '-fvisibility=hidden',
  '-fvisibility-inlines-hidden',
  '-fno-stack-protector',
]

mlibc_rtld_c_flags = mlibc_rtld_base_flags + mlibc_rtld_warning_flags
mlibc_rtld_flags = mlibc_rtld_base_flags + user_cxx_flags + mlibc_rtld_warning_flags

# musl's math and regex routines are C rather than C++, so they get none of
# user_cxx_flags. Upstream turns off the same warnings on them; they are
# imported code and are not going to be tidied here.
mlibc_musl_flags = mlibc_common_flags + ['-fno-stack-protector'] + mlibc_common_warning_flags + [
  '-Wno-unused',
  '-Wno-implicit',
  '-Wno-parentheses',
  '-Wno-sign-compare',
  '-Wno-attributes',
  '-Wno-unknown-pragmas',
  '-Wno-implicit-fallthrough',
  '-Wno-unused-parameter',
]

# x86_64 has a hand-written strcmp, and options/ansi/x86_64/meson.build tells
# the generic code to defer to it. The define has to reach every translation
# unit rather than just that one, because it is tested in a header.
#
# Architecture specific, and not merely redundant elsewhere: options/ansi/ has
# an x86_64 directory and no other, so on any other architecture this would
# promise a symbol that nothing defines.
if arch == 'x86_64'
  mlibc_libc_c_flags += ['-DMLIBC_ARCH_HAS_STRCMP=1']
  mlibc_libc_flags += ['-DMLIBC_ARCH_HAS_STRCMP=1']
  mlibc_rtld_c_flags += ['-DMLIBC_ARCH_HAS_STRCMP=1']
  mlibc_rtld_flags += ['-DMLIBC_ARCH_HAS_STRCMP=1']
endif

#############################################################
#   Cap'n Proto
#
#   The serialization layer under this tree's RPC. Only that: capnp's own RPC
#   is not built and not used, because its capabilities are userspace
#   export/import tables and the kernel's handles are what this system means by
#   a capability. Two of them would be two answers to who may do a thing, and
#   only one of them is enforced.
#
#   Built here rather than from upstream's CMake for the reason mlibc is built
#   here rather than from its own Meson: everything in this tree is a
#   static_library and every link is a custom_target, so a dependency that
#   links cannot be one (see the comment at the top of cross/x86_64-elf.ini).
#   The host `capnp` compiler is a separate matter and comes from Homebrew;
#   tools/check-toolchain.py pins its version to the tag below.
#
#   CAPNP_LITE is the profile: no RPC, no dynamic API, no schema loader, and on
#   the kj side no filesystem and no parser. tools/capnp-sources.py explains
#   what that leaves and what it drops on top.
#############################################################

capnproto = meson.current_source_dir() / 'capnproto'

if not fs.exists(capnproto / 'c++' / 'src' / 'capnp' / 'layout.c++')
  error(
    'The capnproto submodule is empty.\n' + 'Populate it with:  git submodule update --init external/capnproto',
  )
endif

capnp_src = capnproto / 'c++' / 'src'

# The schemas here are compiled by a tool that runs on the host, and the code it
# emits is compiled against the runtime below. The two are one library split
# across a version boundary nothing else guards, so they are checked to be the
# same version before either is used.
capnp_tool = find_program('capnp', required: false)

capnp_check = run_command(
  find_program(src_root / 'tools' / 'check-capnp.py'),
  '--tool',
  capnp_tool.found() ? capnp_tool.full_path() : 'capnp',
  '--root',
  capnproto,
  check: false,
)

# Not check: true, which reports only that the command failed. What this script
# has to say is the whole point of running it.
if capnp_check.returncode() != 0
  error('\n' + capnp_check.stderr().strip())
endif

message(capnp_check.stdout().strip())

# The interface describer runs on the host and reads capnp's own CodeGeneratorRequest, which needs
# pycapnp. Gated the way llvm-libc's header generator is gated on PyYAML, and for the same reason:
# Homebrew's python is externally managed, so the fix is a virtualenv rather than a pip install.
rpc_python = python_module.find_installation(
  get_option('rpc_python'),
  modules: ['capnp'],
  required: false,
)

if not rpc_python.found()
  error(
    'Describing an RPC interface needs a python3 with pycapnp,\n' + 'and "' + get_option(
      'rpc_python',
    ) + '" either was not found or lacks it.\n\n' + 'Homebrew\'s python is externally managed (PEP 668), so the least invasive fix\n' + 'is a virtualenv:\n' + '    python3 -m venv .venv && .venv/bin/pip install pycapnp\n' + '    meson configure build -Drpc_python=$PWD/.venv/bin/python3',
  )
endif

# files rather than find_program, the way llvm-libc's hdrgen is named: find_program would bind an
# interpreter of its own choosing, and the whole point of the option above is that the interpreter
# is the one with pycapnp in it.
rpc_describe_tool = files(src_root / 'tools' / 'capnpc-desktop.py')

capnp_sources_tool = find_program(src_root / 'tools' / 'capnp-sources.py')

capnp_source_groups = {}

foreach group : ['kj', 'capnp']
  found = run_command(
    capnp_sources_tool,
    '--root',
    capnproto,
    '--group',
    group,
    check: true,
  )

  paths = []
  foreach path : found.stdout().strip().split('\n')
    paths += capnp_src / group / path
  endforeach

  capnp_source_groups += {group: files(paths)}
endforeach

kj_sources = capnp_source_groups['kj']
capnp_sources = capnp_source_groups['capnp']

capnp_include = ['-I' + capnp_src]

# CAPNP_LITE is read by upstream's headers and by the code capnp compile emits,
# so it has to reach every translation unit that touches either -- consumers of
# the generated code as much as the library itself. It is handed out with
# capnp_include for that reason rather than being set on the targets alone.
capnp_defines = ['-DCAPNP_LITE=1']

# Imported code, and not going to be tidied here. The rest of what these are
# built with is assembled in library/capnp/meson.build, because user_include is
# not in scope until after this directory has been read.
#
# -Wno-nontrivial-memcall is kj/encoding.c++'s coerceTo, which moves a kj::Array
# to an array of a same-sized element type by copying the object's own bytes and
# then zeroing the source so its destructor does nothing. It is a hand-rolled
# move over a type that has a destructor, which is exactly what the warning is
# for; upstream knows, and suppresses the GCC spelling of it in the file with a
# pragma guarded by !__clang__, so clang is left to report it here.
capnp_warning_flags = [
  '-Wno-unused-parameter',
  '-Wno-deprecated-declarations',
  '-Wno-nontrivial-memcall',
  '-fmacro-prefix-map=' + capnproto + '/=',
]

#############################################################
#   FreeType
#
#   The rasterizer under library/font: a face is opened over the bytes of a
#   .ttf or .otf, a glyph is hinted and drawn, and what comes back is eight-bit
#   coverage. Nothing above it draws its own outlines.
#
#   Configured from two files in ports/freetype and no patch:
#
#     modules.cfg   which modules are compiled and registered. Upstream's own
#                   configuration file, trimmed to the two outline formats
#                   anybody still ships. tools/freetype-sources.py reads it for
#                   the source list and upstream's parse_modules_cfg.py reads it
#                   for ftmodule.h, so the table and the list are one decision.
#     ftoption.h    how those modules behave. It includes the stock header and
#                   undefines three things, rather than being a copy that drifts.
#
#   Both are reached with the -D hooks upstream provides for exactly this, so
#   the submodule is compiled as it was cloned.
#
#   Source lists only. What these are built with is assembled in
#   library/font/meson.build, because user_include is not in scope here.
#############################################################

freetype = meson.current_source_dir() / 'freetype'

if not fs.exists(freetype / 'src' / 'base' / 'ftbase.c')
  error(
    'The freetype submodule is empty.\n' + 'Populate it with:  git submodule update --init external/freetype',
  )
endif

freetype_port = src_root / 'ports' / 'freetype'
freetype_modules_cfg = files(freetype_port / 'modules.cfg')

# Upstream's, not this tree's: the same script writes ftmodule.h below and backs
# tools/freetype-sources.py above. Named without an executable bit of its own,
# so the interpreter is the one that already generates llvm-libc's headers.
freetype_modules_tool = [
  libc_python.full_path(),
  files(freetype / 'builds' / 'meson' / 'parse_modules_cfg.py'),
]

freetype_found = run_command(
  find_program(src_root / 'tools' / 'freetype-sources.py'),
  '--root',
  freetype,
  '--config',
  freetype_port / 'modules.cfg',
  check: true,
)

freetype_paths = []
foreach path : freetype_found.stdout().strip().split('\n')
  freetype_paths += freetype / path
endforeach

freetype_sources = files(freetype_paths)

# The module table, written by upstream's generator out of the same modules.cfg
# the sources came from. src/base/ftinit.c walks it, so a module compiled above
# and missing here is a module nothing can reach.
freetype_ftmodule_h = custom_target(
  'ftmodule.h',
  output: 'ftmodule.h',
  input: freetype_modules_cfg,
  command: [
    freetype_modules_tool,
    '--format=ftmodule.h',
    '@INPUT@',
    '--output',
    '@OUTPUT@',
  ],
)

# -I on the port comes first so <ftoption.h> and <ftmodule.h> resolve there.
# Upstream's own copies sit under freetype/config/ and are reached by their full
# path, so the two never collide.
freetype_include = [
  '-I' + freetype_port,
  '-I' + meson.current_build_dir(),
  '-I' + freetype / 'include',
]

# FT2_BUILD_LIBRARY opens the internal headers to the library's own translation
# units. The other two are upstream's hooks for a configuration that lives
# outside the tree it is configuring; see the port files for what each says.
freetype_defines = [
  '-DFT2_BUILD_LIBRARY',
  '-DFT_CONFIG_OPTIONS_H=<ftoption.h>',
  '-DFT_CONFIG_MODULES_H=<ftmodule.h>',
]

# Imported code, and not going to be tidied here.
freetype_warning_flags = [
  '-Wno-unused-parameter',
  '-fmacro-prefix-map=' + freetype + '/=',
]
