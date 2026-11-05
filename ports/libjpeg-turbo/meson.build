# Explicit source selections follow the pinned upstream CMake build. The wrappers
# provide the 8/12/16-bit APIs without generating or patching upstream sources.
libjpeg_root = src_root / 'external' / 'libjpeg-turbo'
libjpeg_version = '3.2.1'
libjpeg_configuration = configuration_data()
libjpeg_configuration.set('JPEG_LIB_VERSION', 62)
libjpeg_configuration.set('VERSION', libjpeg_version)
libjpeg_configuration.set('LIBJPEG_TURBO_VERSION_NUMBER', 3002001)
libjpeg_configuration.set('C_ARITH_CODING_SUPPORTED', 1)
libjpeg_configuration.set('D_ARITH_CODING_SUPPORTED', 1)
libjpeg_configuration.set('WITH_SIMD', 1)
libjpeg_configuration.set('BUILD', libjpeg_version)
libjpeg_configuration.set('HIDDEN', '__attribute__((visibility("hidden")))')
libjpeg_configuration.set('INLINE', '__inline__ __attribute__((always_inline))')
libjpeg_configuration.set('THREAD_LOCAL', '_Thread_local')
libjpeg_configuration.set('CMAKE_PROJECT_NAME', 'libjpeg-turbo')
libjpeg_configuration.set('SIZE_T', 8)
libjpeg_configuration.set('HAVE_BUILTIN_CTZL', 1)
libjpeg_configuration.set('COPYRIGHT_YEAR', '1991-2026')
libjpeg_configuration.set('SIMD_ARCHITECTURE', arch == 'aarch64' ? 'ARM64' : 'X86_64')
libjpeg_config = configure_file(
  input: '../../external/libjpeg-turbo/src/jconfig.h.in',
  output: 'jconfig.h',
  configuration: libjpeg_configuration,
  format: 'cmake',
)
configure_file(
  input: '../../external/libjpeg-turbo/src/jconfigint.h.in',
  output: 'jconfigint.h',
  configuration: libjpeg_configuration,
  format: 'cmake',
)
configure_file(
  input: '../../external/libjpeg-turbo/src/jversion.h.in',
  output: 'jversion.h',
  configuration: libjpeg_configuration,
)
# The configured headers relative to the build directory, as toybox_include_flags in
# apps/meson.build explains.
libjpeg_include = [
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
  '-I' + libjpeg_root / 'src',
  '-I' + libjpeg_root / 'simd',
]
libjpeg_sources = files(
  '../../external/libjpeg-turbo/src/jcapimin.c',
  '../../external/libjpeg-turbo/src/wrapper/jcapistd-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jcapistd-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jcapistd-16.c',
  '../../external/libjpeg-turbo/src/wrapper/jccoefct-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jccoefct-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jccolor-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jccolor-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jccolor-16.c',
  '../../external/libjpeg-turbo/src/wrapper/jcdctmgr-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jcdctmgr-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jcdiffct-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jcdiffct-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jcdiffct-16.c',
  '../../external/libjpeg-turbo/src/jchuff.c',
  '../../external/libjpeg-turbo/src/jcicc.c',
  '../../external/libjpeg-turbo/src/jcinit.c',
  '../../external/libjpeg-turbo/src/jclhuff.c',
  '../../external/libjpeg-turbo/src/wrapper/jclossls-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jclossls-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jclossls-16.c',
  '../../external/libjpeg-turbo/src/wrapper/jcmainct-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jcmainct-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jcmainct-16.c',
  '../../external/libjpeg-turbo/src/jcmarker.c',
  '../../external/libjpeg-turbo/src/jcmaster.c',
  '../../external/libjpeg-turbo/src/jcomapi.c',
  '../../external/libjpeg-turbo/src/jcparam.c',
  '../../external/libjpeg-turbo/src/jcphuff.c',
  '../../external/libjpeg-turbo/src/wrapper/jcprepct-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jcprepct-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jcprepct-16.c',
  '../../external/libjpeg-turbo/src/wrapper/jcsample-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jcsample-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jcsample-16.c',
  '../../external/libjpeg-turbo/src/jctrans.c',
  '../../external/libjpeg-turbo/src/jdapimin.c',
  '../../external/libjpeg-turbo/src/wrapper/jdapistd-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jdapistd-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jdapistd-16.c',
  '../../external/libjpeg-turbo/src/jdatadst.c',
  '../../external/libjpeg-turbo/src/jdatasrc.c',
  '../../external/libjpeg-turbo/src/wrapper/jdcoefct-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jdcoefct-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jdcolor-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jdcolor-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jdcolor-16.c',
  '../../external/libjpeg-turbo/src/wrapper/jddctmgr-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jddctmgr-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jddiffct-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jddiffct-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jddiffct-16.c',
  '../../external/libjpeg-turbo/src/jdhuff.c',
  '../../external/libjpeg-turbo/src/jdicc.c',
  '../../external/libjpeg-turbo/src/jdinput.c',
  '../../external/libjpeg-turbo/src/jdlhuff.c',
  '../../external/libjpeg-turbo/src/wrapper/jdlossls-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jdlossls-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jdlossls-16.c',
  '../../external/libjpeg-turbo/src/wrapper/jdmainct-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jdmainct-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jdmainct-16.c',
  '../../external/libjpeg-turbo/src/jdmarker.c',
  '../../external/libjpeg-turbo/src/jdmaster.c',
  '../../external/libjpeg-turbo/src/wrapper/jdmerge-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jdmerge-12.c',
  '../../external/libjpeg-turbo/src/jdphuff.c',
  '../../external/libjpeg-turbo/src/wrapper/jdpostct-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jdpostct-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jdpostct-16.c',
  '../../external/libjpeg-turbo/src/wrapper/jdsample-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jdsample-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jdsample-16.c',
  '../../external/libjpeg-turbo/src/jdtrans.c',
  '../../external/libjpeg-turbo/src/jerror.c',
  '../../external/libjpeg-turbo/src/jfdctflt.c',
  '../../external/libjpeg-turbo/src/wrapper/jfdctfst-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jfdctfst-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jfdctint-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jfdctint-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jidctflt-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jidctflt-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jidctfst-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jidctfst-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jidctint-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jidctint-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jidctred-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jidctred-12.c',
  '../../external/libjpeg-turbo/src/jmemmgr.c',
  '../../external/libjpeg-turbo/src/jmemnobs.c',
  '../../external/libjpeg-turbo/src/jpeg_nbits.c',
  '../../external/libjpeg-turbo/src/wrapper/jquant1-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jquant1-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jquant2-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jquant2-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jutils-8.c',
  '../../external/libjpeg-turbo/src/wrapper/jutils-12.c',
  '../../external/libjpeg-turbo/src/wrapper/jutils-16.c',
  '../../external/libjpeg-turbo/src/jaricom.c',
  '../../external/libjpeg-turbo/src/jcarith.c',
  '../../external/libjpeg-turbo/src/jdarith.c',
)
libjpeg_simd_objects = []
libjpeg_sources += files('../../external/libjpeg-turbo/simd/jsimd.c')
if arch == 'aarch64'
  libjpeg_neon_configuration = configuration_data()
  libjpeg_neon_configuration.set('HAVE_VLD1_S16_X3', 1)
  libjpeg_neon_configuration.set('HAVE_VLD1_U16_X2', 1)
  libjpeg_neon_configuration.set('HAVE_VLD1Q_U8_X4', 1)
  configure_file(
    input: '../../external/libjpeg-turbo/simd/arm/neon-compat.h.in',
    output: 'neon-compat.h',
    configuration: libjpeg_neon_configuration,
    format: 'cmake',
  )
  libjpeg_sources += files(
    '../../external/libjpeg-turbo/simd/arm/jccolor-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jcgray-neon.c',
    '../../external/libjpeg-turbo/simd/arm/aarch64/jchuff-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jcphuff-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jcsample-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jdcolor-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jdmerge-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jdsample-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jfdctfst-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jfdctint-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jidctfst-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jidctint-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jidctred-neon.c',
    '../../external/libjpeg-turbo/simd/arm/jquanti-neon.c',
    '../../external/libjpeg-turbo/simd/arm/aarch64/jsimdcpu.c',
  )
else
  libjpeg_nasm = find_program('nasm')
  # Track NASM's textual includes as well as each assembled source.
  libjpeg_nasm_dependencies = files(
    '../../external/libjpeg-turbo/simd/nasm/jcolsamp.inc',
    '../../external/libjpeg-turbo/simd/nasm/jdct.inc',
    '../../external/libjpeg-turbo/simd/nasm/jsimdcfg.inc',
    '../../external/libjpeg-turbo/simd/nasm/jsimdext.inc',
    '../../external/libjpeg-turbo/simd/x86_64/jccolext-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jccolext-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jcgryext-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jcgryext-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdcolext-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdcolext-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdmrgext-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdmrgext-sse2.asm',
  )
  foreach source : files(
    '../../external/libjpeg-turbo/simd/x86_64/jsimdcpu.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jfdctflt-sse.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jccolor-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jcgray-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jchuff-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jcphuff-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jcsample-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdcolor-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdmerge-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdsample-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jfdctfst-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jfdctint-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jidctflt-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jidctfst-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jidctint-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jidctred-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jquantf-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jquanti-sse2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jccolor-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jcgray-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jcsample-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdcolor-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdmerge-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jdsample-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jfdctint-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jidctint-avx2.asm',
    '../../external/libjpeg-turbo/simd/x86_64/jquanti-avx2.asm',
  )
    libjpeg_simd_objects += custom_target(
      'jpeg-' + fs.stem(source),
      input: source,
      output: fs.stem(source) + '.o',
      depend_files: libjpeg_nasm_dependencies,
      command: [
        libjpeg_nasm,
        '-f',
        'elf64',
        '-DELF',
        '-D__x86_64__',
        '-DPIC',
        '-I' + libjpeg_root / 'simd' / 'nasm' + '/',
        '-I' + libjpeg_root / 'simd' / 'x86_64' + '/',
        '@INPUT@',
        '-o',
        '@OUTPUT@',
      ],
    )
  endforeach
endif
libjpeg_library = static_library(
  'jpeg',
  libjpeg_sources,
  libjpeg_simd_objects,
  c_args: user_flags + user_include + libjpeg_include,
  pic: true,
)
# Upstream embeds a private JPEG implementation in TurboJPEG. Its export map
# prevents those symbols and the bundled PNG helper from interposing on libjpeg.
libturbojpeg_library = static_library(
  'turbojpeg',
  files(
    '../../external/libjpeg-turbo/src/turbojpeg.c',
    '../../external/libjpeg-turbo/src/transupp.c',
    '../../external/libjpeg-turbo/src/jdatadst-tj.c',
    '../../external/libjpeg-turbo/src/jdatasrc-tj.c',
    '../../external/libjpeg-turbo/src/rdbmp.c',
    '../../external/libjpeg-turbo/src/wrapper/rdpng-8.c',
    '../../external/libjpeg-turbo/src/wrapper/rdpng-12.c',
    '../../external/libjpeg-turbo/src/wrapper/rdpng-16.c',
    '../../external/libjpeg-turbo/src/wrapper/rdppm-8.c',
    '../../external/libjpeg-turbo/src/wrapper/rdppm-12.c',
    '../../external/libjpeg-turbo/src/wrapper/rdppm-16.c',
    '../../external/libjpeg-turbo/src/wrbmp.c',
    '../../external/libjpeg-turbo/src/wrapper/wrpng-8.c',
    '../../external/libjpeg-turbo/src/wrapper/wrpng-12.c',
    '../../external/libjpeg-turbo/src/wrapper/wrpng-16.c',
    '../../external/libjpeg-turbo/src/wrapper/wrppm-8.c',
    '../../external/libjpeg-turbo/src/wrapper/wrppm-12.c',
    '../../external/libjpeg-turbo/src/wrapper/wrppm-16.c',
    '../../external/libjpeg-turbo/src/spng/spng.c',
  ),
  c_args: user_flags + user_include + libjpeg_include + zlib_include + [
    '-I' + libjpeg_root / 'src' / 'spng',
    '-DBMP_SUPPORTED',
    '-DPNG_SUPPORTED',
    '-DSPNG_STATIC',
    '-DPPM_SUPPORTED',
  ],
  pic: true,
)
