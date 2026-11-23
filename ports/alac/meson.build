# Apple's ALAC decoder from the unmodified submodule: the decoder's sources alone, not the encoder or
# the conversion utility. Upstream decides byte order by naming the x86 targets little-endian and
# taking everything else as big-endian, so the build says so for both of the system's, which are
# little-endian. The media engine decodes Apple Lossless with it. See README.md.
alac_root = src_root / 'external' / 'alac' / 'codec'
alac_include = ['-I' + alac_root]
alac_flags = user_flags + user_include + alac_include + [
  '-DTARGET_RT_LITTLE_ENDIAN=1',
  '-O2',
  # Imported code, not cleaned up here.
  '-Wno-unused-parameter',
  '-Wno-unused-variable',
  '-Wno-unused-but-set-variable',
  '-Wno-unused-function',
]
alac_sources = files(
  '../../external/alac/codec/ALACBitUtilities.c',
  '../../external/alac/codec/ALACDecoder.cpp',
  '../../external/alac/codec/EndianPortable.c',
  '../../external/alac/codec/ag_dec.c',
  '../../external/alac/codec/dp_dec.c',
  '../../external/alac/codec/matrix_dec.c',
)
alac_library = static_library(
  'alac',
  alac_sources,
  c_args: alac_flags,
  cpp_args: alac_flags + user_cxx_flags,
  pic: true,
)
