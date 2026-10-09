# RPC framing, reply correlation and server dispatch, shared by all schemas.
# Included in libbase-cpp.so and retained as an archive for the static Loader.
# tools/capnpc-desktop.py generates only schema-specific methods and handle fields.

base_rpc_library_flags = user_flags + user_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

base_rpc_library = static_library(
  'base-rpc',
  files('message.cpp', 'client.cpp', 'server.cpp'),
  # The interface headers end with their generated .calls.h, so it has to be
  # written before anything that reaches one of them compiles.
  sources: system_call_generated_headers,
  c_args: base_rpc_library_flags + first_party_warning_flags,
  cpp_args: base_rpc_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)
