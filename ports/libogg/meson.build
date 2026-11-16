# libogg, the Ogg container Vorbis and Opus files are in, from the unmodified submodule: the two
# sources upstream's CMake build compiles, with the types header it would generate from its template
# written down in include/ogg/config_types.h, which is searched first. See README.md.
libogg_root = src_root / 'external' / 'libogg'
libogg_version = '1.3.6'
libogg_include = ['-I' + meson.current_source_dir() / 'include', '-I' + libogg_root / 'include']
libogg_library = static_library(
  'ogg',
  files('../../external/libogg/src/bitwise.c', '../../external/libogg/src/framing.c'),
  c_args: user_flags + user_include + libogg_include + ['-O2'],
  pic: true,
)
