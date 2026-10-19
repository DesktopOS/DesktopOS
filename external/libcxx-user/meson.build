#############################################################
#   libc++ site configuration for user mode
#
#   A second __config_site, separate from the kernel's. The two cannot be one
#   file: they are configured against different C libraries -- llvm-libc in ring
#   zero and mlibc in ring three -- and differ on exceptions, hardening and what
#   the platform can back.
#
#   It is a directory of its own because <__config_site> is included by that
#   name and nothing else, so each configuration needs an include directory
#   holding exactly one of them. This one is on user mode's include path and the
#   kernel's is on the kernel's; neither can reach the other.
#
#   Everything a consumer is compiled with has to match what libc++ itself was
#   compiled with. These are ABI switches, not preferences: a program that saw a
#   different __config_site than the library did agrees with it about names and
#   disagrees about layouts, which links and then misbehaves. That is the whole
#   reason this is a generated file on an include path rather than a list of -D
#   flags that a target could forget.
#############################################################

libcxx_user_config = configuration_data()

# Matching the kernel's, and upstream's default.
libcxx_user_config.set('_LIBCPP_ABI_VERSION', 1)
libcxx_user_config.set('_LIBCPP_ABI_NAMESPACE', '__1')
libcxx_user_config.set('_LIBCPP_ABI_FORCE_ITANIUM', 0)
libcxx_user_config.set('_LIBCPP_ABI_FORCE_MICROSOFT', 0)

# mlibc implements pthreads in full and they are linked into the base library,
# so libc++ drives them through the ordinary pthread thread API. Mutexes and
# condition variables work: they are futexes underneath, and the futex sysdeps
# are implemented. Spawning is the part that is not -- thread_create needs the
# PrepareStack and thread-clone sysdeps, which library/base/mlibc/sysdeps.cpp
# does not provide yet -- so std::thread compiles and links and fails at run
# time until those are written. <mutex> is what most of user space wants from
# this and it is sound today, which is why this is on rather than off.
libcxx_user_config.set('_LIBCPP_HAS_THREADS', 1)
libcxx_user_config.set('_LIBCPP_HAS_MONOTONIC_CLOCK', 1)
libcxx_user_config.set('_LIBCPP_HAS_THREAD_API_PTHREAD', 1)
libcxx_user_config.set('_LIBCPP_HAS_THREAD_API_EXTERNAL', 0)
libcxx_user_config.set('_LIBCPP_HAS_THREAD_API_WIN32', 0)
libcxx_user_config.set('_LIBCPP_HAS_THREAD_API_C11', 0)

# The C library is mlibc, which is none of the three libc++ knows by name.
# Nothing is lost by saying so: mbstate_t comes from mlibc's own <wchar.h>
# through the __has_include_next path in libcxx/include/__mbstate_t.h, which is
# why libc++'s include directory has to precede mlibc's rather than follow it.
#
# The one casualty is _LIBCPP_ELAST, which libcxx/src/include/config_elast.h
# leaves undefined for an unrecognised platform and warns about. It only affects
# how strerror reports an errno outside the range it knows, and this library is
# compiled -w, so the warning does not reach the build log.
libcxx_user_config.set('_LIBCPP_HAS_MUSL_LIBC', 0)
libcxx_user_config.set('_LIBCPP_LIBC_PICOLIBC', 0)
libcxx_user_config.set('_LIBCPP_LIBC_NEWLIB', 0)
libcxx_user_config.set('_LIBCPP_LIBC_LLVM_LIBC', 0)

# On. This switch is misleadingly named: besides <filesystem> it gates the whole
# body of <fstream>, so with it off a program has no std::ifstream or
# std::ofstream either.
#
# What stands behind it is library/base/mlibc/sysdeps.cpp over the file
# operations table in user-include/base/files.h, which reaches VFS. Measured
# rather than assumed, on aarch64 as of 2026-09-21: create_directory, exists,
# file_size, status, last_write_time both ways, copy_file, recursive copy,
# rename, resize_file, canonical, absolute, current_path, equivalent, space,
# both directory iterators and remove_all all work, as do the file streams.
#
# Two do not, and both fail loudly rather than silently. create_symlink and
# create_hard_link are ENOSYS: the Symlink and Link sysdeps are unimplemented
# because Directory in services/filesystem.capnp has no operation that makes
# either, though desktopfs stores and reads a symlink already.
# temp_directory_path is ENOTDIR, because the namespace has no /tmp and TMPDIR
# is set per launch rather than for the system.
#
# permissions() is the one that lies: Chmod ignores its mode and Stat invents
# st_mode from the read-only bit, so a change reports success and does nothing.
libcxx_user_config.set('_LIBCPP_HAS_FILESYSTEM', 1)

# std::random_device reads /dev/urandom, libc++'s choice for a system it does not
# know, which PosixFs answers from the kernel's generator (services/files.md).
libcxx_user_config.set('_LIBCPP_HAS_RANDOM_DEVICE', 1)

# The time zone database is /Desktop/Data/Zoneinfo's tzdata.zi, and the current zone the Time
# service's (see external/meson.build's libcxx_tzdb_overlay). Upstream still calls the interface
# experimental, so a program declares it with -fexperimental-library.
libcxx_user_config.set('_LIBCPP_HAS_TIME_ZONE_DATABASE', 1)

# Localization is what the streams are built on, and a program having std::cout
# is most of the point of user mode having libc++ at all.
libcxx_user_config.set('_LIBCPP_HAS_LOCALIZATION', 1)
libcxx_user_config.set('_LIBCPP_HAS_UNICODE', 1)

# Wide characters are off for the reason they are off in the kernel: the only
# thing that wants them is libc++'s own locale.cpp, whose wide facets demand a
# dozen *_l entry points that the C library would then have to supply.
libcxx_user_config.set('_LIBCPP_HAS_WIDE_CHARACTERS', 0)

libcxx_user_config.set('_LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS', 0)
libcxx_user_config.set('_LIBCPP_INSTRUMENTED_WITH_ASAN', 0)

# Serial is the only backend that does not want a thread pool underneath it.
libcxx_user_config.set('_LIBCPP_PSTL_BACKEND_SERIAL', true)

# On, unlike the kernel's. The reason hardening is off in ring zero is that a
# trap inside libc++ before the panic path is up reports nothing; a program has
# no such window, has a working abort, and is the side where an out of range
# container access should stop rather than continue.
libcxx_user_config.set('_LIBCPP_HARDENING_MODE_DEFAULT', '_LIBCPP_HARDENING_MODE_FAST')
libcxx_user_config.set('_LIBCPP_ASSERTION_SEMANTIC_DEFAULT', '_LIBCPP_ASSERTION_SEMANTIC_ENFORCE')

libcxx_user_config.set('_LIBCPP_ABI_DEFINES', '')

# The kernel needs _LIBCPP_ENABLE_CXX17_REMOVED_UNARY_BINARY_FUNCTION here for
# vendored cajun. Nothing in user mode does.
#
# _LIBCPP_PROVIDES_DEFAULT_RUNE_TABLE says that libc++ supplies its own ctype
# table rather than borrowing the C library's masks. __config sets it for musl,
# Bionic, wasi, OpenBSD and llvm-libc; mlibc is not on that list and does not
# define __GLIBC__ either, so without this <__locale> stops at "unknown rune
# table for this platform". The kernel reaches the same branch by way of
# __LLVM_LIBC__, which user mode does not define.
#
# It is here rather than in library/cxx's compile flags because it is an ABI
# switch: it makes ctype_base::mask an unsigned long with libc++'s own bit
# values instead of an unsigned short with the C library's. A program that saw
# one and a libc++ that saw the other would agree about every name in <locale>
# and disagree about every value in it.
libcxx_user_config.set(
  '_LIBCPP_EXTRA_SITE_DEFINES',
  '#define _LIBCPP_PROVIDES_DEFAULT_RUNE_TABLE',
)

configure_file(
  input: '../llvm-project/libcxx/include/__config_site.in',
  output: '__config_site',
  configuration: libcxx_user_config,
  format: 'cmake@',
)

# <__assert> includes <__assertion_handler>, a vendor extension point that does
# not exist under that name in the source tree: upstream's CMake copies whichever
# file LIBCXX_ASSERTION_HANDLER_FILE names into the generated include directory.
# The stock one calls _LIBCPP_VERBOSE_ABORT, which libcxx/src/verbose_abort.cpp
# supplies and which reaches the C library's abort.
configure_file(
  input: '../llvm-project/libcxx/vendor/llvm/default_assertion_handler.in',
  output: '__assertion_handler',
  copy: true,
)

libcxx_user_config_include = meson.current_build_dir()

# One header that shadows a libc++ header of the same name, which is why it is a
# directory of its own and why that directory precedes libc++'s own. See the
# file for what it stands in for.
libcxx_user_override_include = meson.current_source_dir() / 'override'
