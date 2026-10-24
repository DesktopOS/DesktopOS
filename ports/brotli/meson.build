# The three libraries upstream's CMake build makes from the unmodified submodule, each from its own
# directory: what both sides share (the static dictionary and transforms), the decoder and the
# encoder. See README.md.
brotli_root = src_root / 'external' / 'brotli'
brotli_version = '1.2.1'
brotli_include = ['-I' + brotli_root / 'c' / 'include']
# BROTLI_SHARED_COMPILATION gives the API macros default visibility; the rest is hidden. Each
# library also defines its own <NAME>_SHARED_COMPILATION, as upstream's CMake does.
brotli_flags = user_flags + user_include + brotli_include + ['-fvisibility=hidden', '-DBROTLI_SHARED_COMPILATION']
brotli_common_library = static_library(
  'brotlicommon',
  files(
    '../../external/brotli/c/common/constants.c',
    '../../external/brotli/c/common/context.c',
    '../../external/brotli/c/common/dictionary.c',
    '../../external/brotli/c/common/platform.c',
    '../../external/brotli/c/common/shared_dictionary.c',
    '../../external/brotli/c/common/transform.c',
  ),
  c_args: brotli_flags + ['-DBROTLICOMMON_SHARED_COMPILATION'],
  pic: true,
)
brotli_decoder_library = static_library(
  'brotlidec',
  files(
    '../../external/brotli/c/dec/bit_reader.c',
    '../../external/brotli/c/dec/decode.c',
    '../../external/brotli/c/dec/huffman.c',
    '../../external/brotli/c/dec/prefix.c',
    '../../external/brotli/c/dec/state.c',
    '../../external/brotli/c/dec/static_init.c',
  ),
  c_args: brotli_flags + ['-DBROTLIDEC_SHARED_COMPILATION'],
  pic: true,
)
brotli_encoder_library = static_library(
  'brotlienc',
  files(
    '../../external/brotli/c/enc/backward_references.c',
    '../../external/brotli/c/enc/backward_references_hq.c',
    '../../external/brotli/c/enc/bit_cost.c',
    '../../external/brotli/c/enc/block_splitter.c',
    '../../external/brotli/c/enc/brotli_bit_stream.c',
    '../../external/brotli/c/enc/cluster.c',
    '../../external/brotli/c/enc/command.c',
    '../../external/brotli/c/enc/compound_dictionary.c',
    '../../external/brotli/c/enc/compress_fragment.c',
    '../../external/brotli/c/enc/compress_fragment_two_pass.c',
    '../../external/brotli/c/enc/dictionary_hash.c',
    '../../external/brotli/c/enc/encode.c',
    '../../external/brotli/c/enc/encoder_dict.c',
    '../../external/brotli/c/enc/entropy_encode.c',
    '../../external/brotli/c/enc/fast_log.c',
    '../../external/brotli/c/enc/histogram.c',
    '../../external/brotli/c/enc/literal_cost.c',
    '../../external/brotli/c/enc/memory.c',
    '../../external/brotli/c/enc/metablock.c',
    '../../external/brotli/c/enc/static_dict.c',
    '../../external/brotli/c/enc/static_dict_lut.c',
    '../../external/brotli/c/enc/static_init.c',
    '../../external/brotli/c/enc/utf8_util.c',
  ),
  c_args: brotli_flags + ['-DBROTLIENC_SHARED_COMPILATION'],
  pic: true,
)
brotli_sdk_headers = []
foreach header : ['decode.h', 'encode.h', 'port.h', 'shared_dictionary.h', 'types.h']
  brotli_sdk_headers += 'brotli/' + header + '=' + brotli_root / 'c' / 'include' / 'brotli' / header
endforeach
