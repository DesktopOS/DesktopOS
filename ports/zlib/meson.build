# Build the upstream POSIX implementation against mlibc. ZLIB_BUILD selects the
# configured <zconf.h> rather than the unconfigured header beside zlib.h.
zlib_root = src_root / 'external' / 'zlib'
zlib_zconf = configure_file(
  input: '../../external/zlib/zconf.h.in',
  output: 'zconf.h',
  command: [
    libc_python,
    '-c',
    # Meson runs this at every configure. Leaving an unchanged header alone keeps that from recompiling
    # everything that includes it.
    'import pathlib, sys; text = pathlib.Path(sys.argv[1]).read_text().replace("#if HAVE_UNISTD_H-0", "#if 1").replace("#if HAVE_STDARG_H-0", "#if 1"); out = pathlib.Path(sys.argv[2]); out.exists() and out.read_text() == text or out.write_text(text)',
    '@INPUT@',
    '@OUTPUT@',
  ],
)
# The configured headers relative to the build directory, as toybox_include_flags in
# apps/meson.build explains.
zlib_include = ['-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()), '-I' + zlib_root]
zlib_library = static_library(
  'zlib',
  files(
    '../../external/zlib/adler32.c',
    '../../external/zlib/compress.c',
    '../../external/zlib/crc32.c',
    '../../external/zlib/deflate.c',
    '../../external/zlib/gzclose.c',
    '../../external/zlib/gzlib.c',
    '../../external/zlib/gzread.c',
    '../../external/zlib/gzwrite.c',
    '../../external/zlib/infback.c',
    '../../external/zlib/inffast.c',
    '../../external/zlib/inflate.c',
    '../../external/zlib/inftrees.c',
    '../../external/zlib/trees.c',
    '../../external/zlib/uncompr.c',
    '../../external/zlib/zutil.c',
  ),
  c_args: user_flags + user_include + zlib_include + ['-DZLIB_BUILD', '-DHAVE_HIDDEN', '-DHAVE_VSNPRINTF'],
  pic: true,
)
