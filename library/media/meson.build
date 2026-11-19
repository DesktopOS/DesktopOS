# The media engine: user-include/media, compiled into Previewer, which alone parses media files,
# rather than shared. See README.md.
#
# media_reading_sources are the containers and drawing, which need nothing but the C++ library and
# are checked on the build machine; media_sources add the decoders, over libavcdec, libhevcdec,
# libvpx, libfdk-aac, libdav1d and libopus, with media_archives.
media_reading_sources = files('adts.cpp', 'container.cpp', 'draw.cpp', 'matroska.cpp', 'mp4.cpp')
media_sources = media_reading_sources + files('audio.cpp', 'video.cpp', 'vpx.cpp')
media_libraries = ['libavc', 'libhevc', 'libvpx', 'libwebm', 'fdk-aac', 'dav1d', 'opus', 'libvorbis']
media_include = fdk_aac_include + dav1d_include + libwebm_include + libvorbis_include + libogg_include + [
  '-I' + opus_root / 'include',
  '-I' + libvpx_root,
]

# The H.264 and HEVC decoders' wrappers, each compiled against its own library's headers alone,
# since the two define the same structures differently, and linked into the program whole.
media_ittiam_flags = user_flags + user_include + user_cxx_flags + user_visibility_flags + user_type_visibility_flags + first_party_warning_flags
media_archives = [
  static_library(
    'media-avc',
    files('avc.cpp'),
    cpp_args: media_ittiam_flags + libavc_include,
    pic: true,
  ),
  static_library(
    'media-hevc',
    files('hevc.cpp'),
    cpp_args: media_ittiam_flags + libhevc_include,
    pic: true,
  ),
]

# libwebm's parser on the build machine, compiled with its own warnings, as the port compiles it.
media_webm_native = static_library(
  'webm-native',
  files('../../external/libwebm/mkvparser/mkvparser.cc'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + libwebm_root, '-w'],
)
media_test = executable(
  'media-test',
  files('media_test.cpp') + media_reading_sources,
  link_with: media_webm_native,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + libwebm_root,
    '-DTEST_DATA="' + meson.project_source_root() / 'external/chromium/media/test/data' + '"',
  ] + first_party_warning_flags,
)
test('media containers', media_test)
