# The three libraries upstream's CMake build makes from the unmodified submodule: libvorbis, the
# codec, libvorbisfile, which reads Vorbis from Ogg files, and libvorbisenc, the encoder's modes,
# each from the sources upstream names for it. Upstream marks nothing for export, and its own builds
# export every external name, as these do. See README.md.
libvorbis_root = src_root / 'external' / 'libvorbis'
libvorbis_version = '1.3.7'
libvorbis_include = ['-I' + libvorbis_root / 'include']
libvorbis_flags = user_flags + user_include + libvorbis_include + libogg_include + [
  '-I' + libvorbis_root / 'lib',
  '-O2',
  # Imported code, not cleaned up here.
  '-Wno-unused-parameter',
  '-Wno-unused-variable',
  '-Wno-unused-but-set-variable',
]
libvorbis_library = static_library(
  'vorbis',
  files(
    '../../external/libvorbis/lib/analysis.c',
    '../../external/libvorbis/lib/bitrate.c',
    '../../external/libvorbis/lib/block.c',
    '../../external/libvorbis/lib/codebook.c',
    '../../external/libvorbis/lib/envelope.c',
    '../../external/libvorbis/lib/floor0.c',
    '../../external/libvorbis/lib/floor1.c',
    '../../external/libvorbis/lib/info.c',
    '../../external/libvorbis/lib/lookup.c',
    '../../external/libvorbis/lib/lpc.c',
    '../../external/libvorbis/lib/lsp.c',
    '../../external/libvorbis/lib/mapping0.c',
    '../../external/libvorbis/lib/mdct.c',
    '../../external/libvorbis/lib/psy.c',
    '../../external/libvorbis/lib/registry.c',
    '../../external/libvorbis/lib/res0.c',
    '../../external/libvorbis/lib/sharedbook.c',
    '../../external/libvorbis/lib/smallft.c',
    '../../external/libvorbis/lib/synthesis.c',
    '../../external/libvorbis/lib/window.c',
  ),
  c_args: libvorbis_flags,
  pic: true,
)
libvorbisfile_library = static_library(
  'vorbisfile',
  files('../../external/libvorbis/lib/vorbisfile.c'),
  c_args: libvorbis_flags,
  pic: true,
)
libvorbisenc_library = static_library(
  'vorbisenc',
  files('../../external/libvorbis/lib/vorbisenc.c'),
  c_args: libvorbis_flags,
  pic: true,
)
