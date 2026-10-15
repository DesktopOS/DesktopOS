# Each set is a manifest and the SVGs it names, compiled by tools/mkicons.py into one bundle and a
# header of the names in it. The bundle is installed at /Desktop/Icons/<Set>.icons; the header is
# included as <icons/<set>.h>, which is why the build root is on the include path of whatever
# draws one. See README.md beside this file.
mkicons_tool = files('../tools/mkicons.py')

icon_sets = {
  'Apps': 'apps',
  'Controls': 'controls',
  'Cursors': 'cursors',
  'Window': 'window',
}

icon_bundles = {}
icon_headers = []
foreach name, stem : icon_sets
  compiled = custom_target(
    stem + '-icons',
    input: files(stem + '.json'),
    output: [name + '.icons', stem + '.h'],
    depfile: stem + '.d',
    command: [
      libc_python,
      mkicons_tool,
      '--manifest',
      '@INPUT@',
      '--output',
      '@OUTPUT0@',
      '--header',
      '@OUTPUT1@',
      '--depfile',
      '@DEPFILE@',
    ],
    depend_files: mkicons_tool,
    build_by_default: true,
  )
  icon_bundles += {name: compiled[0]}
  icon_headers += compiled[1]
endforeach

# The build root, where the compilers run: <icons/...> and the interface headers are generated
# there, and found relatively, as toybox_include_flags in apps/meson.build explains.
icon_include_flags = ['-I.']

# Where the compiled sets are on the build machine, for tests that draw the real artwork.
icon_native_flags = icon_include_flags + ['-DICON_DIRECTORY="' + meson.current_build_dir() + '/"']

test(
  'icon compiler',
  libc_python,
  args: files('../tools/mkicons_test.py'),
)

icons_test = executable(
  'icons-test',
  files('../library/drawing/icons_test.cpp'),
  sources: icon_headers,
  link_with: [drawing_host_library, skia_native_library],
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'common-include',
    '-I' + meson.project_source_root() / 'user-include',
  ] + icon_native_flags + skia_public_flags + first_party_warning_flags,
)
test('icon sets', icons_test)
