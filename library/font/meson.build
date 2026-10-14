# Font mapping and FreeType rasterization; public headers are in user-include/font.
# Keep first-party and upstream archives separate for warning policy. Font mappings
# share file-cache pages; glyph caches are local. See library/font/README.md.

font_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + freetype_include + freetype_defines + [
  '-fmacro-prefix-map=../library/=',
]

# Ours. face.cpp rasterizes and catalog.cpp opens files; see the comment at the top of each for why
# they are separate.
font_library = static_library(
  'font',
  files('face.cpp', 'catalog.cpp'),
  sources: system_call_generated_headers + [freetype_ftmodule_h],
  cpp_args: font_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

# --no-undefined against the two libraries below: this uses libc++ for containers and libbase for
# malloc, open and mmap. It uses no RPC interface, so it links no schema.
font_shared_library = custom_target(
  'libfont.so',
  output: ['libfont.so', 'libfont.so.dbg'],
  input: [
    font_library,
    freetype_library,
    cxx_shared_library[0],
    base_shared_library[0],
  ],
  build_by_default: true,
  command: [
    link_tool,
    '--ld',
    cross_tools['ld'],
    '--objcopy',
    cross_tools['objcopy'],
    '--output',
    '@OUTPUT0@',
    '--debug-output',
    '@OUTPUT1@',
    '--style',
    'shared',
    '--',
    '-shared',
    '-soname',
    'libfont.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '@INPUT3@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'font': font_shared_library[0]}

# No schemas. Every other library here absorbs the interfaces it uses; this one uses none. The entry
# is still required, since the program loop reads this dictionary for every library named.
user_library_schemas += {'font': []}

# The library's native test. The two archives it links and the flags locating the installed fonts on
# the build machine are defined in the top-level meson.build, because the compositor's frame tests
# link them too and services/ is read before library/.
font_test = executable(
  'font-test',
  files('font_test.cpp'),
  link_with: [font_native_library, freetype_native_library],
  cpp_args: font_native_flags + first_party_warning_flags,
  native: true,
)
test('fonts', font_test)
