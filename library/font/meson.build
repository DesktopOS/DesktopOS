#############################################################
#   Desktop Font Library
#
#   Text, from the bytes of a font file to coverage in somebody's buffer. Its
#   headers are in user-include/font.
#
#   A library rather than a service. What a service would share is one glyph
#   cache for the machine, and the expensive thing is not the cache: it is the
#   font file, and a read-only mapping of a file on the sealed system volume
#   already shares its page frames with every process that maps it. What is left
#   is a few hundred rasterized glyphs, tens of kilobytes, against a round trip
#   for every miss. services/windows.md also says pixels cross no channel, and
#   glyphs handed back over one would be the exception that makes it untrue.
#
#   It cannot live in libwindow.so, which is the other object a drawing program
#   links: the Compositor serves that interface rather than calling it, and the
#   Compositor is one of the two callers here.
#
#   Two archives, which is the split library/capnp makes and the program loop in
#   the top-level meson.build makes for a port: upstream's sources are compiled
#   without first_party_warning_flags, so a submodule bump cannot fail the build
#   over a warning nobody here can fix.
#############################################################

# -fvisibility=hidden reaches upstream here, where it does not reach mlibc, because the two are not
# in the same position: mlibc's public names are the C ABI libbase exists to provide, and FreeType's
# are an implementation this object is wrapped around. Nothing outside libfont.so calls FT_. What
# survives it is the API upstream annotates FT_EXPORT, which carries default visibility of its own;
# taking those out as well is a version script at the link and is not worth one yet.
freetype_flags = user_flags + ['-fvisibility=hidden'] + user_include + freetype_include + freetype_defines + freetype_warning_flags

# Upstream's. -Wall -Werror is deliberately not in this list; see the header.
freetype_library = static_library(
  'freetype',
  freetype_sources,
  # ftmodule.h is written by a target of its own and cannot be compiled against
  # before it exists. src/base/ftinit.c is the one that reads it.
  sources: [freetype_ftmodule_h],
  c_args: freetype_flags,
  pic: true,
)

font_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + freetype_include + freetype_defines + [
  '-fmacro-prefix-map=../library/=',
]

# Ours. face.cpp is the rasterizing half and catalog.cpp the half that opens a file; see the
# comment at the top of each for why they are not one object.
font_library = static_library(
  'font',
  files('face.cpp', 'catalog.cpp'),
  sources: system_call_generated_headers + [freetype_ftmodule_h],
  cpp_args: font_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

# --no-undefined against the two below it: a face is FreeType over a table and a vector, so this
# reaches libc++ for the containers and libbase for malloc, open and mmap. It speaks no interface
# and names no schema, which is what makes it the shortest link here.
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

# And nothing beside it. Every other library here absorbs the interfaces it speaks; this one speaks
# none, so a program linking it resolves no schema through it. The entry is still required -- the
# program loop reads this dictionary for every library named -- and an empty list is the honest
# answer rather than an omission.
user_library_schemas += {'font': []}

# The library's own native test. The two archives it links, and the flags that reach the installed
# fonts on the build machine, are assembled in the top-level meson.build: the compositor's frame
# tests link them too, and services/ is read before library/ is.
font_test = executable(
  'font-test',
  files('font_test.cpp'),
  link_with: [font_native_library, freetype_native_library],
  cpp_args: font_native_flags + first_party_warning_flags,
  native: true,
)
test('fonts', font_test)
