# Compiler runtime builtins, compiled against freestanding compiler headers.
# Link only referenced members into each image; do not use --whole-archive.
# These supply compiler-emitted operations such as wide division and complex math.

# Use compiler freestanding headers without user_include to avoid pulling host SDK
# headers through mlibc. -fno-builtin prevents recursive calls to the builtins
# being implemented.
compiler_rt_flags = user_flags + [
  '-fno-builtin',
  '-w',
]

compiler_rt_library = static_library(
  'clang_rt.builtins',
  compiler_rt_sources,
  c_args: compiler_rt_flags,
  pic: true,
)
