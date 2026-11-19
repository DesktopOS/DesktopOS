# The media engine: user-include/media, compiled into Previewer, which alone parses media files,
# rather than shared. See README.md.
#
# media_reading_sources are the containers and drawing, which need nothing but the C++ library and
# are checked on the build machine; media_sources add the decoders, over libavcdec, libfdk-aac,
# libdav1d and libopus.
media_reading_sources = files('adts.cpp', 'container.cpp', 'draw.cpp', 'mp4.cpp')
media_sources = media_reading_sources + files('audio.cpp', 'video.cpp')
media_libraries = ['libavc', 'fdk-aac', 'dav1d', 'opus']
media_include = libavc_include + fdk_aac_include + dav1d_include + [
  '-I' + opus_root / 'include',
]

media_test = executable(
  'media-test',
  files('media_test.cpp') + media_reading_sources,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-DTEST_DATA="' + meson.project_source_root() / 'external/chromium/media/test/data' + '"',
  ] + first_party_warning_flags,
)
test('media containers', media_test)
