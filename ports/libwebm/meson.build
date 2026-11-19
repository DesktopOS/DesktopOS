# The WebM project's Matroska parser, mkvparser, from the unmodified submodule; its muxer, its WebVTT
# and WebM parsers and its tools are not built. The media engine reads Matroska and WebM files with
# it through a reader of its own, so mkvreader.cc, which reads with stdio, is not built either. See
# README.md.
libwebm_root = src_root / 'external' / 'libwebm'
libwebm_version = '1.0.0.32'
libwebm_include = ['-I' + libwebm_root]
libwebm_library = static_library(
  'webm',
  files('../../external/libwebm/mkvparser/mkvparser.cc'),
  cpp_args: user_flags + user_include + libwebm_include + user_cxx_flags + [
    '-O2',
    # Imported code, not cleaned up here.
    '-Wno-unused-parameter',
  ],
  pic: true,
)
