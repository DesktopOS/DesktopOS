#############################################################
#   Vendored LLVM runtime libraries
#
#   libc++ and libc++abi are consumed straight out of the llvm-project
#   submodule rather than from copies checked into this tree. The copies that
#   used to live in common-include/libcxx, kernel/libcxx and kernel/libcxxabi
#   were verified byte-for-byte identical to upstream at the pinned commit, so
#   removing them changed nothing about the produced objects.
#
#   Nothing here is patched. Every knob libc++ needs is set with -D from the
#   root meson.build, which is the supported way to configure it at this
#   vintage. If a genuine source patch ever becomes unavoidable, add it here as
#   an explicit, commented step rather than editing the submodule in place --
#   an in-place edit is invisible to `git status` at the top level and will be
#   silently reverted by the next `git submodule update`.
#
#   libunwind is deliberately NOT sourced from here yet. Its private copy in
#   kernel/unwind is two years older than these two (mid-2016 against
#   mid-2018) and carries the tree's only real local patches, so it moves in
#   its own commit rather than riding along with a no-op change.
#############################################################

fs = import('fs')

llvm = meson.current_source_dir() / 'llvm-project'

# A submodule that was never initialised produces an empty directory, and the
# resulting error is otherwise a wall of "file not found" from files() below.
if not fs.exists(llvm / 'libcxx' / 'include' / '__config')
  # Not --depth 1: the pinned commit is thousands of commits behind the tip of
  # main, and a shallow fetch cannot reach it. This clone is large and slow.
  error(
    'The llvm-project submodule is empty.\n' + 'Populate it with:  git submodule update --init external/llvm-project',
  )
endif

libcxx_include = llvm / 'libcxx' / 'include'
libcxxabi_include = llvm / 'libcxxabi' / 'include'

#############################################################
# Source lists
#
# These are the subsets the kernel actually links, transcribed from the old
# kernel/libcxx and kernel/libcxxabi directories -- which were themselves
# partial copies. Upstream ships more (charconv, filesystem, functional,
# iostream, random, variant, experimental/, support/win32, support/solaris for
# libc++; cxa_noexception for libc++abi); those were never built here and are
# still not.
#
# Paths are relative to this directory because Meson's files() refuses to
# escape upward with '..', which is the whole reason this file exists rather
# than the lists living in kernel/meson.build beside the sources they join.
#############################################################

libcxx_sources = files(
  'llvm-project/libcxx/src/algorithm.cpp',
  'llvm-project/libcxx/src/any.cpp',
  'llvm-project/libcxx/src/bind.cpp',
  'llvm-project/libcxx/src/chrono.cpp',
  'llvm-project/libcxx/src/condition_variable.cpp',
  'llvm-project/libcxx/src/debug.cpp',
  'llvm-project/libcxx/src/exception.cpp',
  'llvm-project/libcxx/src/future.cpp',
  'llvm-project/libcxx/src/hash.cpp',
  'llvm-project/libcxx/src/ios.cpp',
  'llvm-project/libcxx/src/locale.cpp',
  'llvm-project/libcxx/src/memory.cpp',
  'llvm-project/libcxx/src/mutex.cpp',
  'llvm-project/libcxx/src/new.cpp',
  'llvm-project/libcxx/src/optional.cpp',
  'llvm-project/libcxx/src/regex.cpp',
  'llvm-project/libcxx/src/shared_mutex.cpp',
  'llvm-project/libcxx/src/stdexcept.cpp',
  'llvm-project/libcxx/src/string.cpp',
  'llvm-project/libcxx/src/strstream.cpp',
  'llvm-project/libcxx/src/system_error.cpp',
  'llvm-project/libcxx/src/thread.cpp',
  'llvm-project/libcxx/src/typeinfo.cpp',
  'llvm-project/libcxx/src/utility.cpp',
  'llvm-project/libcxx/src/valarray.cpp',
  'llvm-project/libcxx/src/vector.cpp',
)

libcxxabi_sources = files(
  'llvm-project/libcxxabi/src/abort_message.cpp',
  'llvm-project/libcxxabi/src/cxa_aux_runtime.cpp',
  'llvm-project/libcxxabi/src/cxa_default_handlers.cpp',
  'llvm-project/libcxxabi/src/cxa_demangle.cpp',
  'llvm-project/libcxxabi/src/cxa_exception.cpp',
  'llvm-project/libcxxabi/src/cxa_exception_storage.cpp',
  'llvm-project/libcxxabi/src/cxa_guard.cpp',
  'llvm-project/libcxxabi/src/cxa_handlers.cpp',
  'llvm-project/libcxxabi/src/cxa_personality.cpp',
  'llvm-project/libcxxabi/src/cxa_thread_atexit.cpp',
  'llvm-project/libcxxabi/src/cxa_unexpected.cpp',
  'llvm-project/libcxxabi/src/cxa_vector.cpp',
  'llvm-project/libcxxabi/src/cxa_virtual.cpp',
  'llvm-project/libcxxabi/src/fallback_malloc.cpp',
  'llvm-project/libcxxabi/src/private_typeinfo.cpp',
  'llvm-project/libcxxabi/src/stdlib_exception.cpp',
  'llvm-project/libcxxabi/src/stdlib_new_delete.cpp',
  'llvm-project/libcxxabi/src/stdlib_stdexcept.cpp',
  'llvm-project/libcxxabi/src/stdlib_typeinfo.cpp',
)
