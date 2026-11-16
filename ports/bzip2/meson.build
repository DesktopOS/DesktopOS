# libbz2, the bzip2 compressor and decompressor, from the unmodified submodule: the seven sources
# upstream's Makefile builds the library from. Upstream marks nothing for export, and its own builds
# export every external name, as this one does. See README.md.
bzip2_root = src_root / 'external' / 'bzip2'
bzip2_version = '1.0.8'
bzip2_include = ['-I' + bzip2_root]
bzip2_library = static_library(
  'bz2',
  files(
    '../../external/bzip2/blocksort.c',
    '../../external/bzip2/bzlib.c',
    '../../external/bzip2/compress.c',
    '../../external/bzip2/crctable.c',
    '../../external/bzip2/decompress.c',
    '../../external/bzip2/huffman.c',
    '../../external/bzip2/randtable.c',
  ),
  c_args: user_flags + user_include + bzip2_include + ['-O2', '-D_FILE_OFFSET_BITS=64'],
  pic: true,
)
