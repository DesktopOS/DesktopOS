#############################################################
#   compiler-rt builtins
#
#   The runtime the compiler assumes exists. Clang lowers a handful of
#   operations into calls rather than instructions -- complex multiplication,
#   128-bit division, conversions to and from the x87 80-bit format -- and those
#   calls have to land somewhere. Nothing in this tree provided them, which
#   showed up as __muldc3, __mulsc3 and __mulxc3 undefined in libbase.so, from
#   mlibc's complex maths.
#
#   It is the lowest thing in user space: pure computation over integers and
#   floats, calling nothing and needing no header a C library would provide.
#   That is why user_include is deliberately absent below -- see the flags.
#
#   Linked into the images that need it rather than folded into libbase, and not
#   with --whole-archive, so a link takes the two or three members it refers to
#   instead of all hundred and sixty. That is how a compiler runtime is normally
#   consumed, and it keeps libbase.so from carrying conversions nothing calls.
#############################################################

# user_flags without user_include, and that is the whole point of the line.
#
# These sources are built against the compiler's own freestanding headers --
# <limits.h>, <stdint.h> -- and against nothing else. Putting the C library's
# headers on the path here does real damage: mlibc's <limits.h> reaches clang's,
# which reaches the host macOS SDK's, and the host's <arm/limits.h> leaves
# HAS_80_BIT_LONG_DOUBLE false, so every file dealing in x87 long double stops
# at "unknown type name 'xf_float'". Sixteen of them do.
#
# -fno-builtin so that the compiler does not recognise one of these as the
# function it is and replace its body with a call to itself. mlibc is compiled
# with it for the same reason.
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
