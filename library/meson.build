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
# base-cpp gathers the others: libbase-cpp.so is its archive together with
# base-rpc, capnp, kj and the interfaces its clients speak, so all of those have
# to exist before it is read. What comes after it are the libraries built on top
# of it, which link against that object.
subdir('compiler-rt')
subdir('cxxabi')
subdir('base')
subdir('cxx')
subdir('capnp')
subdir('base-rpc')
subdir('base-cpp')
subdir('gpu')
subdir('vulkan')
subdir('settings')

# And the libraries above the base system, which link against it and against the
# interfaces they speak. A program names one of these in program_libraries.
subdir('window')
subdir('font')
subdir('skia')
subdir('drawing')
subdir('ui')
subdir('filesystem')
subdir('pci')
subdir('virtio')
