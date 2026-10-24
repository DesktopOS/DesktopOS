# The library from the unmodified submodule, the sources upstream's build/meson/lib names: the
# compressor, the decompressor and the dictionary builder, with multithreaded compression and
# without the legacy format decoders. See README.md.
zstd_root = src_root / 'external' / 'zstd'
zstd_version = '1.5.7'
zstd_include = ['-I' + zstd_root / 'lib']
zstd_sources = files(
  '../../external/zstd/lib/common/entropy_common.c',
  '../../external/zstd/lib/common/error_private.c',
  '../../external/zstd/lib/common/fse_decompress.c',
  '../../external/zstd/lib/common/pool.c',
  '../../external/zstd/lib/common/threading.c',
  '../../external/zstd/lib/common/xxhash.c',
  '../../external/zstd/lib/common/zstd_common.c',
  '../../external/zstd/lib/compress/fse_compress.c',
  '../../external/zstd/lib/compress/hist.c',
  '../../external/zstd/lib/compress/huf_compress.c',
  '../../external/zstd/lib/compress/zstd_compress.c',
  '../../external/zstd/lib/compress/zstd_compress_literals.c',
  '../../external/zstd/lib/compress/zstd_compress_sequences.c',
  '../../external/zstd/lib/compress/zstd_compress_superblock.c',
  '../../external/zstd/lib/compress/zstd_double_fast.c',
  '../../external/zstd/lib/compress/zstd_fast.c',
  '../../external/zstd/lib/compress/zstd_lazy.c',
  '../../external/zstd/lib/compress/zstd_ldm.c',
  '../../external/zstd/lib/compress/zstd_opt.c',
  '../../external/zstd/lib/compress/zstd_preSplit.c',
  '../../external/zstd/lib/compress/zstdmt_compress.c',
  '../../external/zstd/lib/decompress/huf_decompress.c',
  '../../external/zstd/lib/decompress/zstd_ddict.c',
  '../../external/zstd/lib/decompress/zstd_decompress.c',
  '../../external/zstd/lib/decompress/zstd_decompress_block.c',
  '../../external/zstd/lib/dictBuilder/cover.c',
  '../../external/zstd/lib/dictBuilder/divsufsort.c',
  '../../external/zstd/lib/dictBuilder/fastcover.c',
  '../../external/zstd/lib/dictBuilder/zdict.c',
)
# Upstream's x86-64 Huffman decoding loops, which it picks at run time when the processor has BMI2.
zstd_flags = ['-DZSTD_MULTITHREAD', '-DZSTD_LEGACY_SUPPORT=0']
if arch == 'x86_64'
  zstd_sources += files('../../external/zstd/lib/decompress/huf_decompress_amd64.S')
else
  zstd_flags += '-DZSTD_DISABLE_ASM'
endif
# The public headers mark the API with default visibility; everything else stays inside.
zstd_library = static_library(
  'zstd',
  zstd_sources,
  c_args: user_flags + user_include + zstd_include + zstd_flags + ['-fvisibility=hidden'],
  pic: true,
)
zstd_sdk_headers = [
  'zstd.h=' + zstd_root / 'lib' / 'zstd.h',
  'zstd_errors.h=' + zstd_root / 'lib' / 'zstd_errors.h',
  'zdict.h=' + zstd_root / 'lib' / 'zdict.h',
]
