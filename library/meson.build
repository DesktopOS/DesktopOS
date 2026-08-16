#############################################################
#   Desktop Libraries
#
#   User mode libraries.
#############################################################

# The order is the dependency order. compiler-rt is the lowest and depends on
# nothing; cxxabi is folded into base, so it is built before it; cxx depends on
# base's shared object, and base-cpp on both. capnp is last: it is written
# against libc++ and the C library, and nothing below it depends on it.
subdir('compiler-rt')
subdir('cxxabi')
subdir('base')
subdir('cxx')
subdir('base-cpp')
subdir('capnp')
