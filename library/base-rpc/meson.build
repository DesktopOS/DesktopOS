#############################################################
#   Desktop RPC Library
#
#   The layer between a channel and an interface: the message a call is framed
#   as, the client that correlates a reply with the coroutine waiting for it,
#   and the server loop that hands each arriving message to a handler.
#
#   An archive and nothing else: libbase-cpp.so is where this ends up, linked
#   into it whole along with capnp and kj. A directory of its own because the
#   sources are ours and the two beside it are upstream's, not because the three
#   are separable at run time.
#
#   The archive survives for the Loader, which is statically linked and has to
#   be -- it is what the kernel starts and what relocates everything else, so it
#   cannot reach a shared object without first being able to load one. It takes
#   the parts of this it reaches. Every other program reaches the same code
#   through libbase-cpp.so.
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
  c_args: base_rpc_library_flags + first_party_warning_flags,
  cpp_args: base_rpc_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)
