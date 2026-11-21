# Compiler runtime builtins, compiled against freestanding compiler headers.
# Link only referenced members into each image; do not use --whole-archive.
# These supply compiler-emitted operations such as wide division and complex math.

# Compiler freestanding headers, without user_include, to avoid pulling host SDK
# headers through mlibc: freestanding, as upstream builds the builtins, so they
# depend on no C library. -fno-builtin prevents recursive calls to the builtins
# being implemented.
compiler_rt_flags = user_flags + [
  '-ffreestanding',
  '-fno-builtin',
  '-w',
]

compiler_rt_library = static_library(
  'clang_rt.builtins',
  compiler_rt_sources,
  c_args: compiler_rt_flags,
  pic: true,
)

# The atomic operations clang calls out to for objects too large to be lock-free, such as
# std::atomic_ref of a struct: __atomic_load, __atomic_store and the rest. They guard such objects
# with a table of locks that must exist once in a process, so libbase.so holds them (linked whole
# in library/base/meson.build) rather than every image that uses them, as glibc systems load
# libatomic.so. Upstream leaves atomic.c out of the builtins for the same reason
# (COMPILER_RT_EXCLUDE_ATOMIC_BUILTIN).
compiler_rt_atomic_library = static_library(
  'clang_rt.atomic',
  llvm / 'compiler-rt' / 'lib' / 'builtins' / 'atomic.c',
  c_args: compiler_rt_flags,
  pic: true,
)
