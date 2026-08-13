#############################################################
#   Desktop Libraries
#
#   User mode libraries.
#############################################################

# The order is the dependency order. compiler-rt is the lowest and depends on
# nothing; cxxabi is folded into base, so it is built before it; cxx depends on
# base's shared object, and base-cpp on both.
subdir('compiler-rt')
subdir('cxxabi')
subdir('base')
subdir('cxx')
subdir('base-cpp')
