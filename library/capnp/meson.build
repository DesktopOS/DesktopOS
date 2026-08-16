#############################################################
#   Cap'n Proto
#
#   The serialization layer under this tree's RPC, and only that: capnp's own
#   RPC is neither built nor used. See the section in external/meson.build for
#   why, and tools/capnp-sources.py for what CAPNP_LITE leaves.
#
#   Two libraries because upstream is two: kj is the utility layer capnp is
#   written against -- arrays, strings, exceptions, a mutex -- and capnp is the
#   encoding on top of it. The split is upstream's rather than useful here, and
#   keeping it is what lets both source lists be scraped instead of merged by
#   hand.
#
#   No user_visibility_flags, for the reason mlibc does not get them: what a
#   program includes from here is upstream's headers, and hiding the definitions
#   they declare leaves the program with a declaration and no symbol.
#############################################################

# Assembled here rather than beside the source lists because user_include is not
# in scope while external/ is being read.
capnp_flags = user_flags + user_include + user_cxx_flags + capnp_include + capnp_defines + capnp_warning_flags

kj_library = static_library(
  'kj',
  kj_sources,
  cpp_args: capnp_flags,
  pic: true,
)

capnp_library = static_library(
  'capnp',
  capnp_sources,
  cpp_args: capnp_flags,
  pic: true,
)
