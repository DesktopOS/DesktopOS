#############################################################
#   Desktop Libraries
#
#   User mode libraries.
#############################################################

# The order is the dependency order. compiler-rt is the lowest and depends on
# nothing; cxxabi is folded into base, so it is built before it; cxx depends on
# base's shared object. capnp is written against libc++ and the C library, and
# base-rpc reaches both the executor and the encoding.
#
# base-cpp is last because it is the link that gathers the others: its archive is
# the executor alone, but libbase-cpp.so is that archive together with base-rpc,
# capnp and kj, so both have to exist before it is read.
subdir('compiler-rt')
subdir('cxxabi')
subdir('base')
subdir('cxx')
subdir('capnp')
subdir('base-rpc')
subdir('base-cpp')
