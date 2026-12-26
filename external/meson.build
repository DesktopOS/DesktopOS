#############################################################
#   LLVM runtime libraries
#
#   libc++, libc++abi and libunwind are built directly from the llvm-project
#   submodule, unpatched: every option is set in the generated __config_site
#   below or with a -D from the root meson.build. If a source patch ever becomes
#   unavoidable, add it here as an explicit, commented step rather than editing
#   the submodule in place, since an in-place edit is invisible to `git status`
#   at the top level and is reverted by the next `git submodule update`.
#
#   libunwind's DWARF index lookup uses _LIBUNWIND_USE_DL_ITERATE_PHDR, which
#   src/config.h sets in its catch-all "ELF system with dl_iterate_phdr" branch,
#   the branch this target uses. The kernel provides dl_iterate_phdr in
#   kernel/runtime/interop.cpp.
#############################################################

fs = import('fs')

llvm = meson.current_source_dir() / 'llvm-project'

# An uninitialized submodule is an empty directory, and the error would otherwise be a flood of
# "file not found" from files() below.
#
# Not --depth 1: the pin is a release tag well behind main, which a shallow fetch cannot reach. The
# clone is large and slow.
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

# Two different include roots; mixing them up produces a flood of "file not found" from the
# generated headers.
#
# llvm_libc_include is the root llvm-libc's own sources compile against: they include
# "src/__support/...", "hdr/..." and "include/llvm-libc-types/...", relative to the libc directory.
# libc++ also finds the <shared/...> headers there.
#
# llvm_libc_headers_root is what consumers need. The generated public headers include
# "__llvm-libc-common.h" and "llvm-libc-macros/...", one level down in include/.
llvm_libc_include = llvm / 'libc'
llvm_libc_headers_root = llvm / 'libc' / 'include'

#############################################################
# __config_site
#
# libc++ cannot be configured with -D flags alone: <__config> includes
# <__config_site> unconditionally, several options are #cmakedefine01 booleans
# that must be 0 or 1 rather than absent, and __configuration/hardening.h fails
# if the hardening and assertion defaults are missing.
#
# Upstream's __config_site.in is the template rather than a hand-written header,
# so an option added upstream appears on the next submodule bump instead of
# being missed. Meson's 'cmake@' format handles #cmakedefine and
# #cmakedefine01, rendering unset values as 0 or /* #undef */ as CMake would.
#############################################################

libcxx_config = configuration_data()

# ABI version 1 with namespace __1, the stable configuration.
libcxx_config.set('_LIBCPP_ABI_VERSION', 1)
libcxx_config.set('_LIBCPP_ABI_NAMESPACE', '__1')
libcxx_config.set('_LIBCPP_ABI_FORCE_ITANIUM', 0)
libcxx_config.set('_LIBCPP_ABI_FORCE_MICROSOFT', 0)

# Threading, through the pthread API, which the kernel implements in kernel/runtime/pthread.cpp.
libcxx_config.set('_LIBCPP_HAS_THREADS', 1)
libcxx_config.set('_LIBCPP_HAS_MONOTONIC_CLOCK', 1)
libcxx_config.set('_LIBCPP_HAS_THREAD_API_PTHREAD', 1)
libcxx_config.set('_LIBCPP_HAS_THREAD_API_EXTERNAL', 0)
libcxx_config.set('_LIBCPP_HAS_THREAD_API_WIN32', 0)
libcxx_config.set('_LIBCPP_HAS_THREAD_API_C11', 0)

# C library. Off: the musl switch controls __mbstate_t.h, which expects musl's private
# <bits/alltypes.h>, and config_elast.h; llvm-libc's <wchar.h> provides mbstate_t through the normal
# __has_include_next path, and config_elast.h has an __LLVM_LIBC__ branch.
libcxx_config.set('_LIBCPP_HAS_MUSL_LIBC', 0)
libcxx_config.set('_LIBCPP_LIBC_PICOLIBC', 0)
libcxx_config.set('_LIBCPP_LIBC_NEWLIB', 0)
# The switch libc++ uses to identify the C library. It selects the locale backend
# (__locale_dir/support/llvm_libc.h, setlocale plus the no_locale fallbacks rather than the *_l
# functions a freestanding libc lacks), and handles mbstate_t, config_elast.h and the two llvm-libc
# pthread extensions common-include/libc/pthread.h provides.
libcxx_config.set('_LIBCPP_LIBC_LLVM_LIBC', 1)

# Features the kernel has nothing to back: no file system and no entropy source for
# std::random_device. Using either should be a compile error rather than a link failure.
libcxx_config.set('_LIBCPP_HAS_FILESYSTEM', 0)
libcxx_config.set('_LIBCPP_HAS_RANDOM_DEVICE', 0)
libcxx_config.set('_LIBCPP_HAS_TIME_ZONE_DATABASE', 0)

# Localization is enabled: kernel code uses the narrow stream and locale machinery from locale.cpp
# and ios.cpp, and kernel objects reference basic_istream<char>, std::locale and ios_base::init
# directly.
libcxx_config.set('_LIBCPP_HAS_LOCALIZATION', 1)
libcxx_config.set('_LIBCPP_HAS_UNICODE', 1)

# Wide characters are unused: no wchar_t, std::wstring or wide stream appears in the kernel. Only
# libc++'s own locale.cpp would need them, and its wide facets require a dozen *_l functions
# (iswspace_l, towupper_l, wcscoll_l, wcsxfrm_l, swprintf, ...) the C library would have to supply.
# Disabling them costs nothing.
libcxx_config.set('_LIBCPP_HAS_WIDE_CHARACTERS', 0)

libcxx_config.set('_LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS', 0)
libcxx_config.set('_LIBCPP_INSTRUMENTED_WITH_ASAN', 0)

# Serial is the only backend that needs no thread pool.
libcxx_config.set('_LIBCPP_PSTL_BACKEND_SERIAL', true)

# The fast hardening mode, as user space has: bounds checks on element access and the checks of
# valid input ranges, which cost a compare and a branch each. A failed check calls
# __libcpp_verbose_abort, which the kernel defines in kernel/kernel/interop.cpp to panic with the
# check's message, file and line.
libcxx_config.set('_LIBCPP_HARDENING_MODE_DEFAULT', '_LIBCPP_HARDENING_MODE_FAST')
libcxx_config.set('_LIBCPP_ASSERTION_SEMANTIC_DEFAULT', '_LIBCPP_ASSERTION_SEMANTIC_ENFORCE')

libcxx_config.set('_LIBCPP_ABI_DEFINES', '')
libcxx_config.set('_LIBCPP_EXTRA_SITE_DEFINES', '')

configure_file(
  input: 'llvm-project/libcxx/include/__config_site.in',
  output: '__config_site',
  configuration: libcxx_config,
  format: 'cmake@',
)

# <__assert> includes <__assertion_handler>, which is not in the source tree under that name: it is
# a vendor extension point, and upstream's CMake copies the file LIBCXX_ASSERTION_HANDLER_FILE names
# into the generated include directory (configure_file ... COPYONLY). This takes the stock LLVM one.
# With _LIBCPP_ASSERTION_SEMANTIC_DEFAULT set to ENFORCE above, a failed check calls
# _LIBCPP_VERBOSE_ABORT with its message.
configure_file(
  input: 'llvm-project/libcxx/vendor/llvm/default_assertion_handler.in',
  output: '__assertion_handler',
  copy: true,
)

# <__config_site> is included unqualified, so its directory, which contains only that file, goes on
# the include path.
libcxx_config_include = meson.current_build_dir()

# User space's configuration of the same library, which needs its own include directory. See the
# header comment there.
subdir('libcxx-user')

#############################################################
# Source lists
#
# The subset of libc++ both configurations share. The omitted translation units
# need a file system, random_device or the global iostream objects, none of
# which the kernel has; user space adds some back in libcxx_user_sources below.
# The kernel links with --whole-archive, so an unused translation unit is not
# free: every symbol it references must resolve.
#
# Paths are relative to this directory because Meson's files() cannot reach
# upward with '..', which is why these lists live here rather than in
# kernel/meson.build.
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
  # Ryu is the float-to-chars backend, in its own subdirectory; charconv.cpp needs it.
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

# What user space adds. The global stream objects are a main reason programs use libc++, and they
# need a C library with stdio, which mlibc provides and the kernel's freestanding llvm-libc build
# does not.
#
# The file system sources are included because user space enables _LIBCPP_HAS_FILESYSTEM and the
# kernel does not; see that switch in libcxx-user/meson.build for what it covers.
# int128_builtins.cpp is omitted: it is a compiler-rt builtin kept in libc++ for historical reasons,
# and library/compiler-rt supplies it.
#
# print.cpp and fstream.cpp are omitted because nothing outside _LIBCPP_WIN32API calls into them:
# on POSIX, <print> writes without asking whether the stream is a terminal, and <fstream> is
# entirely inline.
libcxx_user_sources = files(
  'llvm-project/libcxx/src/filesystem/directory_entry.cpp',
  'llvm-project/libcxx/src/filesystem/directory_iterator.cpp',
  'llvm-project/libcxx/src/filesystem/filesystem_clock.cpp',
  'llvm-project/libcxx/src/filesystem/filesystem_error.cpp',
  'llvm-project/libcxx/src/filesystem/operations.cpp',
  'llvm-project/libcxx/src/filesystem/path.cpp',
  'llvm-project/libcxx/src/iostream.cpp',
  'llvm-project/libcxx/src/random.cpp',
)

# cxa_noexception.cpp is the -fno-exceptions build of cxa_exception.cpp and excludes it.
#
# cxa_exception_storage.cpp is deliberately omitted: it stores the exception globals in a
# thread_local, and the kernel has no TLS runtime. kernel/runtime/cxa_exception_storage.cpp provides
# __cxa_get_globals and __cxa_get_globals_fast instead.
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

# Upstream's exception globals, usable in user space but not the kernel: they live in a
# thread_local, and mlibc allocates a thread control block and sets the thread pointer before main.
# The kernel uses kernel/runtime/cxa_exception_storage.cpp instead.
libcxxabi_user_sources = files('llvm-project/libcxxabi/src/cxa_exception_storage.cpp')

# Unwind-EHABI is ARM-only and Unwind-sjlj is for setjmp/longjmp exceptions; both compile to nothing
# on these targets.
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
#   The kernel's C library. The split follows llvm-libc's baremetal support:
#   llvm-libc supplies the pure computation (string, stdlib, ctype, locale,
#   strtod, printf, time), and the kernel supplies the parts that need an
#   operating system, in kernel/runtime/, listed in the "not taken" note below.
#
#   There is no upstream x86_64 baremetal configuration (libc/config/baremetal
#   covers arm, aarch64 and riscv only), so this does not use llvm-libc's CMake.
#   It compiles the sources directly, as the libc++ and libunwind sections above
#   do, and sets the few options CMake would supply (LIBC_NAMESPACE,
#   LIBC_COPT_PUBLIC_PACKAGING, LIBC_ERRNO_MODE). As an unsupported target
#   combination, it is more likely than the other libraries to break on a
#   submodule bump.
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
# The headers are generated rather than committed, so they cannot drift from
# the submodule.
#############################################################

# hdrgen needs PyYAML, which cannot simply be pip-installed into Homebrew's or a Linux
# distribution's Python (PEP 668, externally managed). The hdrgen_python option points at any
# interpreter with PyYAML, so the system interpreter need not be modified. For example:
#   python3 -m venv .venv && .venv/bin/pip install pyyaml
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
    ) + '" either was not found or lacks it.\n\n' + 'The system\'s python is externally managed (PEP 668), so the least invasive fix\n' + 'is a virtualenv:\n' + '    python3 -m venv .venv && .venv/bin/pip install pyyaml\n' + '    meson configure build -Dhdrgen_python=$PWD/.venv/bin/python3\n\n' + 'To use the system interpreter instead:\n' + '    python3 -m pip install --break-system-packages pyyaml',
  )
endif

hdrgen = files('llvm-project/libc/utils/hdrgen/main.py')

# Meson custom_target outputs cannot contain a path separator, so the <sys/...> headers are
# generated by a nested subdir; see libc-headers/. Three llvm-libc headers are deliberately omitted,
# since their types are defined only for Linux and #error elsewhere:
#
#   pthread.h   llvm-libc-types/__mutex_type.h and pthread_once_t.h both #error "not defined for the target
#               platform". The kernel provides <pthread.h> itself: common-include/libc/pthread.h.
#   threads.h   the same __mutex_type. Nothing includes it: libc++ only uses <threads.h> when
#               _LIBCPP_HAS_THREAD_API_C11 is set, which it is not.
#   signal.h    llvm-libc-types/sigset_t.h needs __NSIGSET_WORDS, a Linux macro. Only dead Boost branches include
#               it, so there is no replacement; a new call site should fail loudly rather than find a stub.
#
# Every other header in this list was verified to preprocess cleanly on its own with the kernel's
# flags, which is worth rechecking after a submodule bump.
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

# Generation happens one directory down, since a custom_target writes into its declaring
# meson.build's build directory and these headers need their own. Here, <string.h> and <stdio.h>
# would sit beside the generated __config_site, which is early on the include path, ahead of
# common-include/libc, so the headers there could not override them.
subdir('libc-headers')

#############################################################
# Sources
#
# One file per entry point, llvm-libc's own layout. Deliberately not taken, and
# supplied by the kernel instead:
#
#   pthread_*     llvm-libc's implementations are futex-based and Linux-only,
#                 and its portable fallback, LIBC_THREAD_MODE_SINGLE, makes
#                 every mutex a no-op, which is wrong on an SMP kernel with a
#                 preemptive scheduler. See kernel/runtime/pthread.cpp.
#   sched_yield   only exists as src/sched/linux/, a system call.
#   sysconf       likewise src/unistd/linux/.
#   getenv        reads LIBC_NAMESPACE::app, filled in by Linux startup code
#                 from the process stack. The kernel has no environment.
#   fflush        has only generic and GPU implementations, both needing the
#                 full __support/File machinery. Kernel output is unbuffered,
#                 so the kernel's is a no-op.
#
# nanosleep, abort, clock_gettime and __assert_fail are also the kernel's, in
# kernel/kernel/interop.cpp.
#
# The stdio entries below use the baremetal variants where they exist, which
# write through __llvm_libc_stdio_write; kernel/runtime/interop.cpp directs it
# to the console. The generic variants would pull in __support/File. stdout and
# stderr are among them: the streams are vendor cookies, and these two files
# define the FILE * for each.
#
# The *_modular.cpp files are not alternatives to the entry points but their
# other half. llvm-libc marks each printf-family declaration with clang's
# modular_format attribute, so a call the compiler sees uses no floating-point
# conversion becomes a call to __xxx_modular, the formatter without float code.
# Every entry point marked that way needs both halves or the link fails.
#
# Three baremetal files call vendor hooks the kernel implements:
# OSUtil/baremetal/io.cpp needs __llvm_libc_stdio_read/write and the three
# stream cookies (kernel/runtime/interop.cpp), OSUtil/baremetal/exit.cpp needs
# __llvm_libc_exit, and time/baremetal/timespec_get.cpp needs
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
  # What the compiler may make of a printf or fprintf call whose format it can read, since the
  # kernel is hosted (preproc_flags in the top-level meson.build).
  'llvm-project/libc/src/stdio/baremetal/fputc.cpp',
  'llvm-project/libc/src/stdio/baremetal/fputs.cpp',
  'llvm-project/libc/src/stdio/baremetal/fwrite.cpp',
  'llvm-project/libc/src/stdio/baremetal/printf.cpp',
  'llvm-project/libc/src/stdio/baremetal/printf_modular.cpp',
  'llvm-project/libc/src/stdio/baremetal/putchar.cpp',
  'llvm-project/libc/src/stdio/baremetal/puts.cpp',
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

# The C library's memory and string functions that the speed of everything copying, clearing,
# comparing or measuring memory rests on, which libbase takes from llvm-libc in place of mlibc's
# portable ones: those go a byte or a word at a time, where these choose for the architecture, with
# vector registers and overlapping loads and stores. memchr is library/base/mlibc/memchr.cpp, over
# llvm-libc's search, and x86-64's memcpy is library/base/arch/x86_64/memcpy.cpp, over its copy. See
# library/README.md#the-c-library.
user_libc_string_sources = files(
  'llvm-project/libc/src/string/memcmp.cpp',
  'llvm-project/libc/src/string/memmove.cpp',
  'llvm-project/libc/src/string/memset.cpp',
  'llvm-project/libc/src/string/strlen.cpp',
)
user_libc_memcpy_source = files('llvm-project/libc/src/string/memcpy.cpp')

#############################################################
# Compile flags
#
# LIBC_NAMESPACE and LIBC_COPT_PUBLIC_PACKAGING are what CMake would pass. The
# first is the internal namespace everything is defined in; the second makes
# LLVM_LIBC_FUNCTION emit the public C symbol as an alias. Without it, nothing
# in the archive has an external name and every kernel reference is unresolved.
#
# LIBC_ERRNO_MODE_SHARED is essential. A full build defaults to
# LIBC_ERRNO_MODE_THREAD_LOCAL, and the kernel has no TLS runtime (no PT_TLS, no
# FS_BASE), the same limitation the libc++abi exception globals face (see
# kernel/runtime/cxa_exception_storage.cpp). SHARED makes errno a single global
# int, which is not conforming under threads.
#############################################################

# LIBC_FULL_BUILD selects llvm-libc's own types over an assumed host libc's (hdr/types/FILE.h and
# the rest of hdr/ switch on it). Without it the sources use "overlay mode" and try to include a
# system <stdio.h>.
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
#   Header-only, used directly from the boost submodule.
#
#   The kernel defines intrusive_ptr_add_ref and intrusive_ptr_release, which
#   boost::intrusive_ptr finds by ADL, so those two names in desktop/object.h
#   are an interface with Boost rather than a style choice; see the naming
#   exceptions in .clang-tidy.
#
#   Boost is a superproject: there is no single include/ directory, and each
#   library is its own git submodule under libs/ with its own include root. Only
#   the libraries listed below are initialized, the closure tools/boostdep
#   computes for what is used (the kernel's boost::noncopyable, boost::intrusive
#   and boost::intrusive_ptr, and boost::json for manifests and settings):
#
#       git -C external/boost submodule update --init tools/boostdep
#       cd external/boost && for lib in core intrusive smart_ptr json; do
#           python3 tools/boostdep/depinst/depinst.py -X src -X test -u $lib
#       done
#
#   So a new #include <boost/...> will not resolve until the above is rerun for
#   its library and the result added to the list.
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
  # boost::json and its dependencies. Only the programs that read manifests or settings JSON compile
  # against these (see program_extra_flags in the top-level meson.build), but the include list is
  # shared, since which libraries are populated depends on the checkout, not the consumer.
  'charconv',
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

# -isystem rather than -I. Boost is header-only, so unlike other submodules it is compiled as part
# of first-party targets and would be held to their -Werror (first_party_warning_flags in the
# top-level meson.build), letting a compiler update fail the build over warnings in Boost's headers
# that nobody here can fix; clang 23 found two. -isystem states what these directories are rather
# than listing each diagnostic.
boost_include = []
boost_missing = []

foreach lib : boost_libs
  boost_include += '-isystem' + boost / 'libs' / lib / 'include'
  # An uninitialized submodule is an empty directory, and the error would otherwise be a flood of
  # "file not found" from the first kernel header including Boost.
  if not fs.exists(boost / 'libs' / lib / 'include' / 'boost')
    boost_missing += 'libs/' + lib
  endif
endforeach

# Boost.JSON writes numbers with Boost.Charconv's to_chars, whose compiled half has no header like
# Boost.JSON's src.hpp. The files that include src.hpp include its source, to_chars.cpp, too.
boost_include += '-isystem' + boost / 'libs' / 'charconv' / 'src'

if boost_missing.length() > 0
  error(
    'These Boost submodules are empty: ' + ' '.join(boost_missing) + '\n\n' + 'Populate them with:\n' + '    tools/submodules.py\n' + 'or only these:\n' + '    git -C external/boost submodule update --init --depth 1 ' + ' '.join(
      boost_missing,
    ),
  )
endif

#############################################################
#   ACPICA
#
#   Built from the acpica submodule into the Acpi service, alongside
#   services/acpi/acpi_os.cpp, its operating system layer. None of it is in the
#   kernel; see services/acpi/acpi.md.
#
#   acenv.h ends its chain of host configuration headers with "#error Unknown
#   target environment", and ACPICA has no hook for an unknown platform, so a
#   generated acenv.h below adds this system's header. See tools/patch-acenv.py.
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

# The patched acenv.h is force-included rather than placed ahead of the submodule's on the include
# path: a quoted #include resolves from the including file's directory first, so acpi.h always finds
# the acenv.h beside it, and no -I can override that. Being included first, with the same
# __ACENV_H__ guard, is the only way to replace it.
acpica_include = [
  '-I' + acpica / 'source' / 'include',
  # The generated acenv.h is not beside the headers it includes by bare name, so their directory
  # must be on the path: acgcc.h for its compiler branch, and everything the other branches name.
  '-I' + acpica / 'source' / 'include' / 'platform',
  # Where the generated acenv.h finds acdesktop.h.
  '-I' + src_root / 'common-include' / 'acpi',
  '-include',
  meson.current_build_dir() / 'acenv.h',
]

# Everything under source/components except debugger/ and disassembler/ (an interactive AML console
# the kernel does not expose, and a disassembler only iASL needs), and the two files serving them:
#
#   rsdump.c        resource descriptor dumps, called only from the debugger.
#   utresdecode.c   the strings those dumps print, compiled out unless ACPI_DEBUG_OUTPUT, ACPI_DISASSEMBLER or
#                   ACPI_DEBUGGER is set. acdesktop.h sets none of them.
#
# Also utprint.c, which defines snprintf, vsnprintf and sprintf for hosts without them. acdesktop.h
# sets ACPI_USE_SYSTEM_CLIBRARY, so those come from mlibc, and a duplicate would be silently
# preferred rather than rejected, worse than a link error. Nothing else needs the file: the AcpiUt*
# helpers it also defines are declared in acclib.h, which accommon.h includes only under #ifndef
# ACPI_USE_SYSTEM_CLIBRARY, the same guard wrapping all of utclib.c, which is why that file can stay
# in the list and compile to nothing.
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
#   User space's C library, built from the mlibc submodule. The
#   kernel's C library is llvm-libc, and the two are separate: programs see
#   neither kernel_include nor common-include/libc.
#
#   Built here rather than with mlibc's own Meson, which is not possible: its
#   meson.build fails under meson.is_subproject(), so it cannot be a
#   subproject, and it links, which nothing in this tree can do (see the top of
#   cross/x86_64-elf.ini). Otherwise this reproduces what its build does with
#   -Ddefault_library=static.
#
#   The submodule is unpatched. The port lives in library/base/mlibc, laid out
#   as mlibc expects a sysdeps directory (abi-bits, an mlibc/sysdeps.hpp naming
#   the implemented tags, crt1, the entry point and the sysdeps), so it could
#   move into sysdeps/desktop and be upstreamed unchanged.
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
# Two headers mlibc generates from templates in its tree. Upstream's templates
# are used rather than hand-written headers, so an option added in a later
# release appears on the next submodule bump instead of being missed. Both use
# #mesondefine, hence format: 'meson'.
#############################################################

mlibc_conf = configuration_data()

# POSIX is the option group this port supports, matching what its sysdep_supported_options would
# say, plus epoll, which the port implements on watch sets (see services/files.md#watch-sets), and
# eventfd, a counter in the descriptor table (see services/files.md#event-counters). The
# others are source compatibility layers for other systems; the Linux one also requires Linux kernel
# headers, which are absent. tools/mlibc-sources.py and the include roots below must agree with
# these.
mlibc_conf.set10('__MLIBC_POSIX_OPTION', true)
mlibc_conf.set10('__MLIBC_LINUX_OPTION', false)
mlibc_conf.set10('__MLIBC_GLIBC_OPTION', false)
mlibc_conf.set10('__MLIBC_BSD_OPTION', false)
mlibc_conf.set10('__MLIBC_BSD_PROCDESC_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_EPOLL_OPTION', true)
mlibc_conf.set10('__MLIBC_LINUX_TIMERFD_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_SIGNALFD_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_EVENTFD_OPTION', true)
mlibc_conf.set10('__MLIBC_LINUX_REBOOT_OPTION', false)
mlibc_conf.set10('__MLIBC_LINUX_WRAPPERS_OPTION', false)

# Whether the port provides a <bits/syscall.h> naming system calls. It does not: the numbers are
# generated from common-include/base/system (see tools/syscalls.py), and the stubs using them stay
# inside the base library.
mlibc_conf.set10('__MLIBC_SYSDEP_HAS_BITS_SYSCALL_H', false)

configure_file(
  input: files('mlibc/mlibc-config.h.in'),
  output: 'mlibc-config.h',
  format: 'meson',
  configuration: mlibc_conf,
)

mlibc_internal_conf = configuration_data()
mlibc_internal_conf.set_quoted('MLIBC_SYSTEM_NAME', 'desktop')

# Static. mlibc's dynamic linker is not used, since the Loader places and binds every object, and
# MLIBC_STATIC_BUILD makes __dlapi_enter run the startup path in the program itself, which is how an
# image gets its thread control block and runs its .init_array.
mlibc_internal_conf.set10('MLIBC_STATIC_BUILD', true)

# Where the dynamic linker would look for shared objects. Unused, but required: the header declares
# an array sized by the count below.
mlibc_internal_conf.set_quoted('MLIBC_DEFAULT_LIBRARY_PATHS', '/lib')
mlibc_internal_conf.set('MLIBC_NUM_DEFAULT_LIBRARY_PATHS', 1)

# Both configure mlibc's own dynamic linker, which this system does not use: the Loader places and
# binds every object, before startup and after, and no program links mlibc's rtld. See
# library/loader.md.
mlibc_internal_conf.set10('MLIBC_MAP_DSO_SEGMENTS', false)
mlibc_internal_conf.set10('MLIBC_MMAP_ALLOCATE_DSO', false)

# Files mlibc reads whole, the locale archive among them, are mapped rather than copied into each
# process's heap, so every process shares their pages. See library/locale.md#the-c-library.
mlibc_internal_conf.set10('MLIBC_MAP_FILE_WINDOWS', true)

# The debug allocator uses a page per allocation surrounded by guard pages, far too costly for
# general use.
mlibc_internal_conf.set10('MLIBC_DEBUG_ALLOCATOR', false)

# ifuncs need a resolver run at load time from .rela.iplt, which nothing here processes.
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
# From libc_include_dirs in mlibc's meson.build, plus the directories the option
# subdirectories add. Order does not matter, since no two provide the same
# header; the port's directory must be included, since abi-bits and
# mlibc/sysdeps.hpp live there.
#############################################################

# The C headers, all a C library consumer needs. Programs and the libraries above them get this set;
# mlibc's own translation units get the larger one below.
mlibc_c_include = [
  '-I' + src_root / 'library' / 'base' / 'mlibc' / 'include',
  '-I' + mlibc / 'options' / 'internal' / 'include',
  '-I' + mlibc / 'options' / 'internal' / (mlibc_cpu + '-include'),
  '-I' + mlibc / 'options' / 'ansi' / 'include',
  '-I' + mlibc / 'options' / 'posix' / 'include',
  '-I' + mlibc / 'options' / 'elf' / 'include',
  '-I' + mlibc / 'options' / 'lsb' / 'include',
  '-I' + mlibc / 'options' / 'linux-epoll' / 'include',
  '-I' + mlibc / 'options' / 'linux-eventfd' / 'include',
  '-I' + mlibc / 'options' / 'rtld' / 'include',
  '-I' + mlibc / 'options' / 'rtld' / mlibc_cpu,
  '-I' + mlibc / 'options' / 'rtld' / 'generic',
  '-I' + mlibc / 'sysdeps' / 'generic-helpers' / 'include',
  '-I' + mimalloc / 'include',
  # mlibc-config.h and internal-config.h, generated above. Relative to the build directory, as
  # toybox_include_flags in apps/meson.build explains.
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
]

# frigg is mlibc's utility library: containers, allocators and the logging sink behind
# mlibc::infoLogger. libsmarter is its reference-counted pointer, used for locale objects. Both are
# header-only.
mlibc_include = mlibc_c_include
mlibc_include += ['-I' + meson.current_source_dir() / 'frigg' / 'include']
mlibc_include += ['-I' + meson.current_source_dir() / 'libsmarter' / 'include']

# Freestanding C++ headers. -nostdlibinc leaves clang's C headers (<stddef.h> and others) reachable,
# but not <type_traits>, <concepts> or <atomic>, which belong to a C++ standard library, and mlibc
# is compiled without one. mlibc uses the same set as a subproject when the compiler is not
# OS-specific.
#
# Only mlibc uses these. Everything above it uses libc++, whose <type_traits> would otherwise be
# shadowed by this one depending on -I order.
mlibc_include += ['-I' + meson.current_source_dir() / 'freestnd-cxx-hdrs' / mlibc_cpu / 'include']

#############################################################
# mlibc: sources
#
# Read from mlibc's build definition rather than copied, since the lists are
# hundreds of files long and change with every release. See
# tools/mlibc-sources.py for what it parses.
#############################################################

#############################################################
# compiler-rt: the builtins
#
# The runtime the compiler assumes exists: clang lowers some operations to
# calls, such as __muldc3, __mulsc3 and __mulxc3, which these define.
#
# Read from upstream's CMakeLists, as mlibc's lists are read from its
# meson.build. See tools/compiler-rt-sources.py.
#############################################################

llvm_compiler_rt = llvm / 'compiler-rt'
compiler_rt_builtins = llvm_compiler_rt / 'lib' / 'builtins'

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
# Each overlay depends on the script too, which Meson does not track as a program, so changing an
# overlay remakes what it changes.
mlibc_overlay_script = files(src_root / 'tools' / 'mlibc-overlay.py')

mlibc_stdlib_overlay = custom_target(
  'mlibc-stdlib-overlay',
  input: mlibc / 'options' / 'ansi' / 'generic' / 'stdlib.cpp',
  output: 'mlibc-stdlib.cpp',
  command: [mlibc_overlay_tool, 'stdlib', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_unistd_overlay = custom_target(
  'mlibc-unistd-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'unistd.cpp',
  output: 'mlibc-unistd.cpp',
  command: [mlibc_overlay_tool, 'unistd', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_uio_overlay = custom_target(
  'mlibc-uio-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'sys-uio.cpp',
  output: 'mlibc-sys-uio.cpp',
  command: [mlibc_overlay_tool, 'uio', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_posix_stdlib_overlay = custom_target(
  'mlibc-posix-stdlib-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'posix_stdlib.cpp',
  output: 'mlibc-posix_stdlib.cpp',
  command: [mlibc_overlay_tool, 'posix-stdlib', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_internal_stdlib_overlay = custom_target(
  'mlibc-internal-stdlib-overlay',
  input: mlibc / 'options' / 'internal' / 'generic' / 'stdlib.cpp',
  output: 'mlibc-internal-stdlib.cpp',
  command: [mlibc_overlay_tool, 'internal-stdlib', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_posix_signal_overlay = custom_target(
  'mlibc-posix-signal-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'posix_signal.cpp',
  output: 'mlibc-posix_signal.cpp',
  command: [mlibc_overlay_tool, 'posix-signal', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_netdb_overlay = custom_target(
  'mlibc-netdb-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'netdb.cpp',
  output: 'mlibc-netdb.cpp',
  command: [mlibc_overlay_tool, 'netdb', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_pwd_overlay = custom_target(
  'mlibc-pwd-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'pwd.cpp',
  output: 'mlibc-pwd.cpp',
  command: [mlibc_overlay_tool, 'pwd', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_grp_overlay = custom_target(
  'mlibc-grp-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'grp.cpp',
  output: 'mlibc-grp.cpp',
  command: [mlibc_overlay_tool, 'grp', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_pthread_overlay = custom_target(
  'mlibc-pthread-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'pthread.cpp',
  output: 'mlibc-pthread.cpp',
  command: [mlibc_overlay_tool, 'pthread', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_threads_overlay = custom_target(
  'mlibc-threads-overlay',
  input: mlibc / 'options' / 'internal' / 'generic' / 'threads.cpp',
  output: 'mlibc-threads.cpp',
  command: [mlibc_overlay_tool, 'threads', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_spawn_overlay = custom_target(
  'mlibc-spawn-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'spawn.cpp',
  output: 'mlibc-spawn.cpp',
  command: [mlibc_overlay_tool, 'spawn', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

# The C locale is UTF-8, with wide classes, case mappings and widths over all of Unicode from the
# pinned ICU's character database (library/text.md). The tables are generated rather than checked in,
# so an ICU update moves every table to its Unicode version at once.
icu = meson.current_source_dir() / 'icu'

if not fs.exists(icu / 'source' / 'data' / 'unidata' / 'ppucd.txt')
  error(
    'The icu submodule is empty.\n' + 'Populate it with:  git submodule update --init external/icu',
  )
endif

unicode_tables_tool = find_program(src_root / 'tools' / 'unicode-tables.py')
icu_ppucd = files(icu / 'source' / 'data' / 'unidata' / 'ppucd.txt')

mlibc_unicode_h = custom_target(
  'mlibc-unicode-h',
  input: icu_ppucd,
  output: 'mlibc-unicode.h',
  command: [unicode_tables_tool, 'mlibc', '@INPUT@', '@OUTPUT@'],
)

mlibc_locale_defaults_overlay = custom_target(
  'mlibc-locale-defaults-overlay',
  input: mlibc / 'options' / 'internal' / 'generic' / 'locale-defaults.cpp',
  output: 'mlibc-locale-defaults.cpp',
  command: [mlibc_overlay_tool, 'locale-defaults', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_locale_overlay = custom_target(
  'mlibc-locale-overlay',
  input: mlibc / 'options' / 'internal' / 'generic' / 'locale.cpp',
  output: 'mlibc-locale.cpp',
  command: [mlibc_overlay_tool, 'locale', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

# setlocale(category, "") with LANG unset takes the system's locale; see
# library/locale.md#the-c-library.
mlibc_setlocale_overlay = custom_target(
  'mlibc-setlocale-overlay',
  input: mlibc / 'options' / 'ansi' / 'generic' / 'locale.cpp',
  output: 'mlibc-setlocale.cpp',
  command: [mlibc_overlay_tool, 'setlocale', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

# strcoll and its kin, renamed for library/base/mlibc/collate.cpp.
mlibc_string_overlay = custom_target(
  'mlibc-string-overlay',
  input: mlibc / 'options' / 'ansi' / 'generic' / 'string.cpp',
  output: 'mlibc-string.cpp',
  command: [mlibc_overlay_tool, 'string', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_posix_string_overlay = custom_target(
  'mlibc-posix-string-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'posix_string.cpp',
  output: 'mlibc-posix-string.cpp',
  command: [mlibc_overlay_tool, 'posix-string', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

# fseek() without setting the error indicator when it fails.
mlibc_file_io_overlay = custom_target(
  'mlibc-file-io-overlay',
  input: mlibc / 'options' / 'ansi' / 'generic' / 'file-io.cpp',
  output: 'mlibc-file-io.cpp',
  command: [mlibc_overlay_tool, 'file-io', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_posix_file_io_overlay = custom_target(
  'mlibc-posix-file-io-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'posix-file-io.cpp',
  output: 'mlibc-posix-file-io.cpp',
  command: [mlibc_overlay_tool, 'posix-file-io', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_internal_ctype_overlay = custom_target(
  'mlibc-internal-ctype-overlay',
  input: mlibc / 'options' / 'internal' / 'generic' / 'ctype.cpp',
  output: 'mlibc-internal-ctype.cpp',
  command: [mlibc_overlay_tool, 'internal-ctype', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_posix_ctype_overlay = custom_target(
  'mlibc-posix-ctype-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'posix_ctype.cpp',
  output: 'mlibc-posix-ctype.cpp',
  command: [mlibc_overlay_tool, 'posix-ctype', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_getopt_overlay = custom_target(
  'mlibc-getopt-overlay',
  input: mlibc / 'options' / 'internal' / 'generic' / 'getopt.cpp',
  output: 'mlibc-getopt.cpp',
  command: [mlibc_overlay_tool, 'getopt', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mlibc_wchar_overlay = custom_target(
  'mlibc-wchar-overlay',
  input: mlibc / 'options' / 'posix' / 'generic' / 'wchar.cpp',
  output: 'mlibc-wchar.cpp',
  command: [mlibc_overlay_tool, 'wchar', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

# libc++'s time zone database, which upstream builds into its experimental library, so a program
# sees it only with -fexperimental-library. Built into libc++.so here, from the installed zones and
# with the system's zone as the Time service publishes it; see services/time.md.
libcxx_tzdb_overlay = custom_target(
  'libcxx-tzdb-overlay',
  input: 'llvm-project/libcxx/src/experimental/tzdb.cpp',
  output: 'libcxx-tzdb.cpp',
  command: [mlibc_overlay_tool, 'libcxx-tzdb', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)
libcxx_user_sources += [libcxx_tzdb_overlay] + files(
  'llvm-project/libcxx/src/experimental/chrono_exception.cpp',
  'llvm-project/libcxx/src/experimental/time_zone.cpp',
  'llvm-project/libcxx/src/experimental/tzdb_list.cpp',
)

mlibc_rtld_main_overlay = custom_target(
  'mlibc-rtld-main-overlay',
  input: mlibc / 'options' / 'rtld' / 'generic' / 'main.cpp',
  output: 'mlibc-rtld-main.cpp',
  command: [mlibc_overlay_tool, 'rtld-main', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mimalloc_alloc_overlay = custom_target(
  'mimalloc-alloc-overlay',
  input: mimalloc / 'src' / 'alloc' / 'alloc.c',
  output: 'mimalloc-alloc.c',
  command: [mlibc_overlay_tool, 'mimalloc-alloc', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
)

mimalloc_alloc_aligned_overlay = custom_target(
  'mimalloc-alloc-aligned-overlay',
  input: mimalloc / 'src' / 'alloc' / 'alloc-aligned.c',
  output: 'mimalloc-alloc-aligned.c',
  command: [mlibc_overlay_tool, 'mimalloc-alloc-aligned', '@INPUT@', '@OUTPUT@'],
  depend_files: mlibc_overlay_script,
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
    # options/internal/gcc-extra/cxxabi.cpp contains only placeholder operator deletes that abort:
    # mlibc never uses a delete expression and only needs the symbols for the deleting destructors
    # its cxxabi emits. libc++abi, in the same library, defines the real ones, so mlibc's references
    # resolve within libbase without placeholders.
    #
    # guard-abi.cpp is excluded too. It only contributes __cxa_pure_virtual, which libc++abi's
    # cxa_virtual.cpp also defines, better (it reports through abort_message rather than failing an
    # assertion), and two definitions in one library would be a duplicate symbol. The static guards
    # the file is named for come from libc++abi's cxa_guard.cpp.
    #
    # lookup.cpp is replaced by library/base/mlibc/lookup.cpp, which libbase_port builds: host name
    # lookups go to the network service's resolver. Both time.cpp files are replaced by
    # library/base/mlibc/time.cpp, for local time from services/time.md's zones and for writing and
    # reading times with library/base/mlibc/timeformat.cpp. syslog.cpp is replaced by
    # library/base/mlibc/syslog.cpp, which writes to the Logger rather than a daemon on /dev/log.
    if path == 'options/internal/generic/allocator.cpp'
      sources += files(src_root / 'library' / 'base' / 'mlibc' / 'allocator.cpp')
    elif path == 'options/posix/generic/netdb.cpp'
      sources += mlibc_netdb_overlay
    elif path == 'options/ansi/generic/stdlib.cpp'
      sources += mlibc_stdlib_overlay
    elif path == 'options/posix/generic/unistd.cpp'
      sources += mlibc_unistd_overlay
    elif path == 'options/posix/generic/sys-uio.cpp'
      sources += mlibc_uio_overlay
    elif path == 'options/posix/generic/posix_stdlib.cpp'
      sources += mlibc_posix_stdlib_overlay
    elif path == 'options/internal/generic/stdlib.cpp'
      sources += mlibc_internal_stdlib_overlay
    elif path == 'options/posix/generic/posix_signal.cpp'
      sources += mlibc_posix_signal_overlay
    elif path == 'options/posix/generic/pwd.cpp'
      sources += mlibc_pwd_overlay
    elif path == 'options/posix/generic/grp.cpp'
      sources += mlibc_grp_overlay
    elif path == 'options/posix/generic/spawn.cpp'
      sources += mlibc_spawn_overlay
    elif path == 'options/posix/generic/pthread.cpp'
      sources += mlibc_pthread_overlay
    elif path == 'options/internal/generic/threads.cpp'
      sources += mlibc_threads_overlay
    elif path == 'options/rtld/generic/main.cpp'
      sources += mlibc_rtld_main_overlay
    elif path == 'options/internal/generic/locale-defaults.cpp'
      sources += [mlibc_locale_defaults_overlay, mlibc_unicode_h]
    elif path == 'options/internal/generic/locale.cpp'
      sources += mlibc_locale_overlay
    elif path == 'options/posix/generic/wchar.cpp'
      sources += mlibc_wchar_overlay
    elif path == 'options/ansi/generic/locale.cpp'
      sources += mlibc_setlocale_overlay
    elif path == 'options/ansi/generic/string.cpp'
      sources += mlibc_string_overlay
    elif path == 'options/posix/generic/posix_string.cpp'
      sources += mlibc_posix_string_overlay
    elif path == 'options/ansi/generic/file-io.cpp'
      sources += mlibc_file_io_overlay
    elif path == 'options/posix/generic/posix-file-io.cpp'
      sources += mlibc_posix_file_io_overlay
    elif path == 'options/internal/generic/ctype.cpp'
      sources += mlibc_internal_ctype_overlay
    elif path == 'options/posix/generic/posix_ctype.cpp'
      sources += mlibc_posix_ctype_overlay
    elif path == 'options/internal/generic/getopt.cpp'
      sources += mlibc_getopt_overlay
    elif path == 'options/internal/generic/essential.cpp' and group == 'libc'
      # memcpy, memmove, memset and strlen, which libbase takes from llvm-libc instead
      # (user_libc_string_sources). The dynamic linker's group keeps them, for the Loader.
    elif path not in [
      'options/internal/gcc-extra/cxxabi.cpp',
      'options/internal/gcc/guard-abi.cpp',
      'options/posix/generic/lookup.cpp',
      'options/ansi/generic/time.cpp',
      'options/posix/generic/time.cpp',
      'options/posix/generic/syslog.cpp',
    ]
      sources += files(mlibc / path)
    endif
  endforeach

  mlibc_source_groups += {group: sources}
endforeach

# getopt_long and getopt_long_only, from mlibc's glibc option, which is otherwise not built. They are
# getopt's own parser in its long modes, and most programs with long options call them; their header
# is library/base/mlibc/include/getopt.h.
mlibc_source_groups += {
  'libc': mlibc_source_groups['libc'] + files(mlibc / 'options' / 'glibc' / 'generic' / 'getopt.cpp'),
}

mimalloc_sources = [
  mimalloc_alloc_overlay,
  mimalloc_alloc_aligned_overlay,
] + files(
  'mimalloc/src/alloc/alloc-generic.c',
  'mimalloc/src/alloc/alloc-posix.c',
  'mimalloc/src/alloc/page.c',
  'mimalloc/src/alloc/page-queue.c',
  'mimalloc/src/arena/arena.c',
  'mimalloc/src/arena/arena-alloc.c',
  'mimalloc/src/arena/arena-page.c',
  'mimalloc/src/arena/arena-page-alloc.c',
  'mimalloc/src/arena/arena-heap.c',
  'mimalloc/src/arena/bitmap.c',
  'mimalloc/src/arena/bitmap-chunk.c',
  'mimalloc/src/heap/heap.c',
  'mimalloc/src/heap/page-map.c',
  'mimalloc/src/heap/process.c',
  'mimalloc/src/heap/subproc.c',
  'mimalloc/src/heap/theap.c',
  'mimalloc/src/prim/os.c',
  'mimalloc/src/prim/prim-tls.c',
  'mimalloc/src/profile/pprof.c',
  'mimalloc/src/profile/pprof-os.c',
  'mimalloc/src/profile/pprof-write.c',
  'mimalloc/src/profile/sample-guarded.c',
  'mimalloc/src/profile/sample-profile.c',
  'mimalloc/src/profile/usdt.c',
  'mimalloc/src/util/libc.c',
  'mimalloc/src/util/memid.c',
  'mimalloc/src/util/options.c',
  'mimalloc/src/util/random.c',
  'mimalloc/src/util/stats.c',
  'mimalloc/src/util/threadlocal.c',
)

#############################################################
# mlibc: compiler flags
#
# From mlibc_c_args, libc_cpp_args and ld_cpp_args in mlibc's meson.build. The
# two C++ groups must not be merged: MLIBC_BUILDING_RTLD gates whole blocks of
# sysdep-tags.hpp, so a libc built with it set links but behaves as though it
# were the dynamic linker.
#
# These build on user_flags, so mlibc gets the same target and architecture as
# the rest of user space, and is position-independent like the libraries above
# it. Unlike the rest, mlibc is freestanding, as upstream builds it.
#############################################################

# -fno-builtin so mlibc's memcpy is not compiled into a call to itself, and -ffreestanding since
# mlibc is compiled without a C++ standard library, against the freestanding C++ headers above, which
# offer only what a freestanding implementation has. -D__MLIBC_BUILDING_MLIBC exposes the internal
# declarations its public headers hide from programs.
#
# _GNU_SOURCE is set only on the two groups below that need it, and only for mlibc's own sources, so
# programs still see the plain POSIX surface. mlibc depends on it internally: bits/nl_item.h defines
# the unprefixed CURRENCY_SYMBOL, MON_DECIMAL_POINT and related names only under _GNU_SOURCE, and
# options/internal/generic/locale-defaults.cpp uses them. Upstream never needs to request it, since
# g++ defines it everywhere and its ports use a cross g++; clang defines it only for GNU targets,
# which these are not.
#
# The musl group is the exception, and why this is per group: each of those files defines
# _GNU_SOURCE itself, so defining it on the command line too would produce sixteen -Wmacro-redefined
# warnings.
mlibc_common_flags = user_flags + mlibc_include + [
  '-D__MLIBC_BUILDING_MLIBC',
  '-ffreestanding',
  '-fno-builtin',
  '-fmacro-prefix-map=' + mlibc + '/=',
]

# The suppressions, in separate lists so every group below can end with them.
#
# -Wall re-enables any preceding -Wno- option, and the C++ groups here end in user_cxx_flags, which
# includes -Wall. A suppression placed earlier in a group would have no effect; unused-function,
# vla-cxx-extension and extern-c-compat were once listed there and reported anyway.
mlibc_common_warning_flags = ['-Wno-unused-function']

# clang treats calls through mismatched function pointer types as undefined behavior worth trapping,
# which mlibc's dispatch tables trigger; and it warns about the variable-length arrays mlibc uses
# deliberately in C++.
if meson.get_compiler('c').get_id() == 'clang'
  mlibc_common_flags += ['-fno-sanitize=function']
  mlibc_common_warning_flags += ['-Wno-vla-cxx-extension']
endif

# Each group has two forms because each contains both languages: the libc group is mostly C++ but
# options/ansi/generic's complex math is C, and the rtld group includes an assembly file. Meson
# applies c_args to C and assembly and cpp_args to C++, and passing -std=gnu++23 to a C file is an
# error.
#
# The rtld group is compiled with -fno-stack-protector, as upstream compiles it. In the Loader, the
# one static program, it is the startup path that seeds the canary (initStackGuard), so its frames
# are on the stack while the canary changes and would fail their checks. The other groups keep
# user_flags' -fstack-protector-strong: their functions return before the canary changes or are
# entered after.
#
# Each group is assembled in three parts: shared flags, the C++ dialect for the C++ form, and the
# suppressions last so nothing later re-enables a warning.
#
# -Wno-unused-template is for ffs_generic in options/posix/generic/strings.cpp, the fallback for
# targets whose __builtin_ffs calls back into ffs (RISC-V). Neither architecture here is one, so
# nothing instantiates the template.
mlibc_libc_warning_flags = mlibc_common_warning_flags + [
  '-Wno-unknown-pragmas',
  '-Wno-unused-template',
]

mlibc_libc_base_flags = mlibc_common_flags + [
  '-DFRG_HAVE_LIBC',
  '-D_GNU_SOURCE',
]

mlibc_libc_c_flags = mlibc_libc_base_flags + mlibc_libc_warning_flags
mlibc_libc_flags = mlibc_libc_base_flags + user_cxx_flags + mlibc_libc_warning_flags + [
  # GWP-ASan's headers, which library/base/mlibc/allocator.cpp includes.
  '-I' + llvm_compiler_rt / 'lib',
]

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
mlibc_rtld_flags = mlibc_rtld_base_flags + user_cxx_flags + mlibc_rtld_warning_flags + [
  # Likewise; the Loader's static build compiles the allocator too.
  '-I' + llvm_compiler_rt / 'lib',
]

# musl's math and regex routines are C, so they get none of user_cxx_flags. Upstream disables the
# same warnings for them; they are imported code and will not be cleaned up here.
mlibc_musl_flags = mlibc_common_flags + mlibc_common_warning_flags + [
  '-Wno-unused',
  '-Wno-implicit',
  '-Wno-parentheses',
  '-Wno-sign-compare',
  '-Wno-attributes',
  '-Wno-unknown-pragmas',
  '-Wno-implicit-fallthrough',
  '-Wno-unused-parameter',
]

# x86_64 has a hand-written strcmp, and options/ansi/x86_64/meson.build tells the generic code to
# use it. The define must reach every translation unit, since a header tests it.
#
# It is x86_64-specific: options/ansi/ has only an x86_64 directory, so on other architectures this
# would promise a symbol nothing defines.
if arch == 'x86_64'
  mlibc_libc_c_flags += ['-DMLIBC_ARCH_HAS_STRCMP=1']
  mlibc_libc_flags += ['-DMLIBC_ARCH_HAS_STRCMP=1']
  mlibc_rtld_c_flags += ['-DMLIBC_ARCH_HAS_STRCMP=1']
  mlibc_rtld_flags += ['-DMLIBC_ARCH_HAS_STRCMP=1']
endif

#############################################################
#   Cap'n Proto
#
#   The serialization layer beneath this tree's RPC. Only serialization: capnp's
#   own RPC is not built, since its capabilities are user-space export/import
#   tables, while this system's capabilities are kernel handles. Two capability
#   systems would give two answers to who may do something, with only one
#   enforced.
#
#   Built here rather than with upstream's CMake for the same reason as mlibc:
#   every target in this tree is a static_library and every link a
#   custom_target, so a dependency that links cannot be used directly (see the
#   top of cross/x86_64-elf.ini). The host `capnp` compiler is the one
#   tools/toolchain.py built from this submodule, or else one installed on the
#   machine, and tools/check-capnp.py requires its version to match.
#
#   The profile is CAPNP_LITE: no RPC, dynamic API or schema loader, and on the
#   kj side no file system or parser. tools/capnp-sources.py lists what remains
#   and what else it excludes.
#############################################################

capnproto = meson.current_source_dir() / 'capnproto'

if not fs.exists(capnproto / 'c++' / 'src' / 'capnp' / 'layout.c++')
  error(
    'The capnproto submodule is empty.\n' + 'Populate it with:  git submodule update --init external/capnproto',
  )
endif

capnp_src = capnproto / 'c++' / 'src'

# The schemas are compiled by a host tool, and its output is compiled against the runtime below.
# They are one library split across a version boundary nothing else checks, so their versions are
# compared before either is used.
capnp_tool = find_program(
  src_root / 'build' / 'toolchain' / 'capnp' / 'bin' / 'capnp',
  'capnp',
  required: false,
)
# What it generates C++ with, which it would look for on PATH alone.
capnp_cxx_tool = find_program(
  src_root / 'build' / 'toolchain' / 'capnp' / 'bin' / 'capnpc-c++',
  'capnpc-c++',
  required: false,
)

capnp_check = run_command(
  find_program(src_root / 'tools' / 'check-capnp.py'),
  '--tool',
  capnp_tool.found() ? capnp_tool.full_path() : 'capnp',
  '--root',
  capnproto,
  check: false,
)

# Not check: true, which would only report that the command failed; the script's own output is the
# useful part.
if capnp_check.returncode() != 0
  error('\n' + capnp_check.stderr().strip())
endif

message(capnp_check.stdout().strip())

# The interface describer runs on the host and reads capnp's CodeGeneratorRequest, which needs
# pycapnp. Gated like llvm-libc's header generator is on PyYAML, for the same reason: the system's
# Python is externally managed, so the fix is a virtualenv rather than a pip install.
rpc_python = python_module.find_installation(
  get_option('rpc_python'),
  modules: ['capnp'],
  required: false,
)

if not rpc_python.found()
  error(
    'Describing an RPC interface needs a python3 with pycapnp,\n' + 'and "' + get_option(
      'rpc_python',
    ) + '" either was not found or lacks it.\n\n' + 'The system\'s python is externally managed (PEP 668), so the least invasive fix\n' + 'is a virtualenv:\n' + '    python3 -m venv .venv && .venv/bin/pip install pycapnp\n' + '    meson configure build -Drpc_python=$PWD/.venv/bin/python3',
  )
endif

# files() rather than find_program, as for llvm-libc's hdrgen: find_program would choose its own
# interpreter, while the point of the option above is to use the one with pycapnp.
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

# The version the generated code names, which it refuses to compile against any other. Moving the pin
# rewrites this header, and the host compiler has to have moved with it (check-capnp.py), so every
# schema depends on it to be compiled again by the new one.
capnp_version_header = files(capnp_src / 'capnp' / 'common.h')

# CAPNP_LITE is read by upstream's headers and by the code capnp compile generates, so it must reach
# every translation unit using either, including consumers of generated code. It is therefore
# distributed with capnp_include rather than set only on these targets.
capnp_defines = ['-DCAPNP_LITE=1']

# Imported code, not cleaned up here. The remaining build flags are assembled in
# library/capnp/meson.build, since user_include is not yet defined when this directory is read.
#
# -Wno-nontrivial-memcall is for kj/encoding.c++'s coerceTo, which moves a kj::Array to an array of
# a same-sized element type by copying the object's bytes and zeroing the source so its destructor
# does nothing: a hand-written move of a type with a destructor, exactly what the warning targets.
# Upstream suppresses the GCC form of it with a pragma guarded by !__clang__, so clang reports it
# here.
capnp_warning_flags = [
  '-Wno-unused-parameter',
  '-Wno-deprecated-declarations',
  '-Wno-nontrivial-memcall',
  '-fmacro-prefix-map=' + capnproto + '/=',
]

#############################################################
#   FreeType
#
#   The rasterizer beneath Skia's FreeType typeface (ports/skia/README.md#text):
#   a face is opened over a mapped .ttf or .otf, and glyphs are hinted and drawn.
#
#   Configured by two files in ports/freetype, without patches:
#
#     modules.cfg   which modules are compiled and registered: upstream's
#                   configuration file, trimmed to the two outline formats in
#                   current use. tools/freetype-sources.py reads it for the
#                   source list and upstream's parse_modules_cfg.py for
#                   ftmodule.h, so both come from one decision.
#     ftoption.h    how those modules behave. It includes the stock header and
#                   undefines three options rather than copying it.
#
#   Both are applied through upstream's -D hooks, so the submodule is compiled
#   unmodified.
#
#   Source lists only. Build flags are assembled in the top-level meson.build,
#   since user_include is not yet defined here.
#############################################################

freetype = meson.current_source_dir() / 'freetype'

if not fs.exists(freetype / 'src' / 'base' / 'ftbase.c')
  error(
    'The freetype submodule is empty.\n' + 'Populate it with:  git submodule update --init external/freetype',
  )
endif

freetype_port = src_root / 'ports' / 'freetype'
freetype_modules_cfg = files(freetype_port / 'modules.cfg')

# Upstream's script: it generates ftmodule.h below and is used by tools/freetype-sources.py above.
# It is not executable, so it runs with the interpreter that generates llvm-libc's headers.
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

# The module table, generated by upstream's script from the same modules.cfg the sources came from.
# src/base/ftinit.c walks it, so a module compiled above but missing here is unreachable.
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

# -I on the port comes first so <ftoption.h> and <ftmodule.h> resolve there. Upstream's copies are
# under freetype/config/ and included by full path, so they do not collide.
freetype_include = [
  '-I' + freetype_port,
  # ftmodule.h, relative to the build directory, as toybox_include_flags in apps/meson.build explains.
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
  '-I' + freetype / 'include',
]

# FT2_BUILD_LIBRARY exposes the internal headers to the library's own translation units. The other
# two are upstream's hooks for configuration living outside its tree; see the port files for each.
freetype_defines = [
  '-DFT2_BUILD_LIBRARY',
  '-DFT_CONFIG_OPTIONS_H=<ftoption.h>',
  '-DFT_CONFIG_MODULES_H=<ftmodule.h>',
]

# Imported code, not cleaned up here.
freetype_warning_flags = [
  '-Wno-unused-parameter',
  '-fmacro-prefix-map=' + freetype + '/=',
]

# GoogleTest and GoogleMock on the build machine, for host tests of imported code written against
# them: Bluetooth's Sapphire stack (drivers/bluetooth/sapphire) and Chromium's video decoders
# (library/media/chromium).
googletest_root = src_root / 'external' / 'googletest'
googletest_flags = [
  '-I' + googletest_root / 'googletest' / 'include',
  '-I' + googletest_root / 'googlemock' / 'include',
]
googletest_native_library = static_library(
  'googletest-native',
  files(
    googletest_root / 'googletest' / 'src' / 'gtest-all.cc',
    googletest_root / 'googlemock' / 'src' / 'gmock-all.cc',
  ),
  cpp_args: ['-std=gnu++23'] + googletest_flags + [
    '-I' + googletest_root / 'googletest',
    '-I' + googletest_root / 'googlemock',
  ],
  native: true,
  # The directories here, such as mlibc's, are not headers for the build machine.
  implicit_include_directories: false,
  build_by_default: false,
)
googletest_main = files(googletest_root / 'googletest' / 'src' / 'gtest_main.cc')
