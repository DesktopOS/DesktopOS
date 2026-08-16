#############################################################
#   Desktop RPC Library
#
#   The layer between a channel and an interface: the message a call is framed
#   as, the client that correlates a reply with the coroutine waiting for it,
#   and the server loop that hands each arriving message to a handler.
#
#   Separate from base-cpp because of what it depends on. base-cpp is the
#   coroutine executor and the wrappers over system calls, and reaches libc++
#   and libbase; this reaches Cap'n Proto as well, and nothing that only wants
#   an executor should have to carry an encoding with it.
#
#   Written once rather than generated per interface. What varies between two
#   interfaces is their ordinals and their handle fields, which
#   tools/capnpc-desktop.py emits; everything here is the same for both.
#############################################################

base_rpc_library_flags = user_flags + user_visibility_flags + user_include + capnp_include + capnp_defines + [
  '-fmacro-prefix-map=../library/=',
]

base_rpc_library = static_library(
  'base-rpc',
  files('message.cpp', 'client.cpp', 'server.cpp'),
  # The interface headers end with the generated calls.h, so it has to be
  # written before anything that reaches one of them compiles.
  sources: system_call_generated_headers,
  c_args: base_rpc_library_flags,
  cpp_args: base_rpc_library_flags + user_cxx_flags,
  pic: true,
)
