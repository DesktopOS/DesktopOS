# opusfile, which reads Opus from Ogg files over the ports of libogg and opus, from the unmodified
# submodule: the sources upstream's build compiles for libopusfile, without libopusurl, its HTTP
# streaming over OpenSSL. lrintf is mlibc's. Upstream's header gives its API default visibility;
# everything else is hidden. See README.md.
opusfile_root = src_root / 'external' / 'opusfile'
opusfile_version = '0.12'
opusfile_include = ['-I' + opusfile_root / 'include']
opusfile_library = static_library(
  'opusfile',
  files(
    '../../external/opusfile/src/info.c',
    '../../external/opusfile/src/internal.c',
    '../../external/opusfile/src/opusfile.c',
    '../../external/opusfile/src/stream.c',
  ),
  c_args: user_flags + user_include + opusfile_include + libogg_include + [
    '-I' + opus_root / 'include',
    '-O2',
    '-fvisibility=hidden',
    '-DOP_HAVE_LRINTF',
  ],
  pic: true,
)
