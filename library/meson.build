#############################################################
#   Desktop Libraries
#
#   User mode libraries.
#############################################################

# The order is the dependency order. compiler-rt is the lowest and depends on
# nothing; cxxabi is folded into base, so it is built before it; cxx depends on
# base's shared object, and base-cpp on both. capnp is written against libc++
# and the C library, and base-rpc is last: it is the only thing that reaches
# both the executor and the encoding.
subdir('compiler-rt')
subdir('cxxabi')
subdir('base')
subdir('cxx')
subdir('base-cpp')
subdir('capnp')
subdir('base-rpc')
