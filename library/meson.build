#############################################################
#   Desktop Libraries
#
#   User mode libraries.
#############################################################

# Dependency order. compiler-rt is lowest and depends on nothing; cxxabi is folded into base, so it
# is built first; cxx depends on base's shared object. capnp uses libc++ and the C library, and
# base-rpc uses both the executor and the encoding.
#
# libbase-cpp.so combines base-cpp's archive with base-rpc, capnp, kj and the interfaces its clients
# use, so all of those must be defined before it. The libraries after it link against it.
subdir('compiler-rt')
subdir('cxxabi')
subdir('base')
subdir('cxx')
subdir('zlib')
subdir('expat')
subdir('zstd')
subdir('brotli')
subdir('libwebp')
subdir('dav1d')
subdir('libavif')
subdir('opus')
subdir('libogg')
subdir('libvorbis')
subdir('opusfile')
subdir('libavc')
subdir('alac')
subdir('fdk-aac')
subdir('libhevc')
subdir('libvpx')
subdir('libwebm')
subdir('bzip2')
subdir('xz')
subdir('libarchive')
subdir('libpng')
subdir('libjpeg-turbo')
subdir('openssl')
subdir('curl')
subdir('sqlite')
subdir('capnp')
subdir('base-rpc')
subdir('base-cpp')
subdir('gpu')
subdir('vulkan')
subdir('libva')
subdir('settings')
subdir('applications')
subdir('media/extension')

# Libraries above the base system, which link against it and the interfaces they use. A program
# names these in program_libraries. The window library joins a program's single instance through
# the Open service's, so that one comes first.
subdir('open')
subdir('window')
subdir('description')
subdir('automation')
subdir('bar')
# The Vulkan drivers' window-system code presents into windows through libwindow.so.
subdir('mesa')
subdir('harfbuzz')
subdir('icu')
subdir('pdfium')
subdir('locale')
subdir('skia')
subdir('drawing')
subdir('ui')
subdir('filesystem')
subdir('pci')
subdir('virtio')

# What the disk utilities share, linked into each.
subdir('setup')
