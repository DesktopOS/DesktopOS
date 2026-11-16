# Expat, the XML parser Skia's SVG renderer reads with and Previewer reads EPUB package files with,
# from the unmodified submodule: the sources upstream's CMake build compiles for a system with
# getentropy, with the configuration it would generate written down in expat_config.h. With
# XML_ENABLE_VISIBILITY, as upstream's build sets it, its API keeps default visibility and everything
# else is hidden. See README.md.
expat_root = src_root / 'external' / 'expat' / 'expat'
expat_version = '2.10.0'
expat_include = ['-I' + expat_root / 'lib']
expat_library = static_library(
  'expat',
  files(
    '../../external/expat/expat/lib/random_getentropy.c',
    '../../external/expat/expat/lib/xcs.c',
    '../../external/expat/expat/lib/xmlparse.c',
    '../../external/expat/expat/lib/xmlrole.c',
    '../../external/expat/expat/lib/xmltok.c',
  ),
  c_args: user_flags + user_include + expat_include + [
    '-I' + meson.current_source_dir(),
    '-DHAVE_EXPAT_CONFIG_H',
    '-O2',
    '-fvisibility=hidden',
    '-DXML_ENABLE_VISIBILITY=1',
  ],
  pic: true,
)
