# Cap'n Proto serialization and KJ utilities; Cap'n Proto RPC is not built.
# Keep upstream symbols visible for callers that include its headers. Source
# lists are read from upstream build definitions by tools/capnp-sources.py.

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
