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

# Root of llvm-libc, for the handful of <shared/...> headers libc++ pulls in.
llvm_libc_include = llvm / 'libc'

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

# C library. This replaces the old -D_LIBCPP_HAS_MUSL_LIBC, which in libc++ 22
# is a 01 macro and would have been read as "defined, therefore 1" only by
# accident.
libcxx_config.set('_LIBCPP_HAS_MUSL_LIBC', 1)
libcxx_config.set('_LIBCPP_LIBC_PICOLIBC', 0)
libcxx_config.set('_LIBCPP_LIBC_NEWLIB', 0)

# Pieces a freestanding kernel has no backing for. There is no filesystem and
# no entropy source behind std::random_device; asking for either should be a
# compile error rather than a link-time surprise.
libcxx_config.set('_LIBCPP_HAS_FILESYSTEM', 0)
libcxx_config.set('_LIBCPP_HAS_RANDOM_DEVICE', 0)
libcxx_config.set('_LIBCPP_HAS_TIME_ZONE_DATABASE', 0)
libcxx_config.set('_LIBCPP_HAS_TERMINAL', 0)

# Kept, because the 2018 configuration had them: locale.cpp and ios.cpp were
# both in the old source list, and kernel code uses the narrow stream and
# locale machinery they support.
libcxx_config.set('_LIBCPP_HAS_LOCALIZATION', 1)
libcxx_config.set('_LIBCPP_HAS_UNICODE', 1)
libcxx_config.set('_LIBCPP_HAS_WIDE_CHARACTERS', 1)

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
# kernel/debug is the natural way to turn hardening on later.
configure_file(
  input: 'llvm-project/libcxx/vendor/llvm/default_assertion_handler.in',
  output: '__assertion_handler',
  copy: true,
)

# <__config_site> is included unqualified, so the directory holding the
# generated header goes on the include path ahead of nothing in particular --
# it is the only file there.
libcxx_config_include = meson.current_build_dir()

#############################################################
# Source lists
#
# Deliberately a subset. Upstream builds 45 libc++ translation units; the ones
# left out below either need a filesystem, a random_device, or the global
# iostream objects, none of which exist here. The kernel is linked with
# --whole-archive, so an unused translation unit is not free: every undefined
# symbol it names has to resolve.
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
