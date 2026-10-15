libpng_root = src_root / 'external' / 'libpng'
# Upstream's portable configuration enables the normal APIs, including stdio,
# setjmp, progressive decoding and the simplified API. Keep it tied to the pin.
libpng_config = configure_file(
  input: '../../external/libpng/scripts/pnglibconf.h.prebuilt',
  output: 'pnglibconf.h',
  copy: true,
)
# The configured headers relative to the build directory, as toybox_include_flags in
# apps/meson.build explains.
libpng_include = ['-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()), '-I' + libpng_root]
libpng_sources = files(
  '../../external/libpng/png.c',
  '../../external/libpng/pngerror.c',
  '../../external/libpng/pngget.c',
  '../../external/libpng/pngmem.c',
  '../../external/libpng/pngpread.c',
  '../../external/libpng/pngread.c',
  '../../external/libpng/pngrio.c',
  '../../external/libpng/pngrtran.c',
  '../../external/libpng/pngrutil.c',
  '../../external/libpng/pngset.c',
  '../../external/libpng/pngtrans.c',
  '../../external/libpng/pngwio.c',
  '../../external/libpng/pngwrite.c',
  '../../external/libpng/pngwtran.c',
  '../../external/libpng/pngwutil.c',
)
if arch == 'aarch64'
  libpng_sources += files(
    '../../external/libpng/arm/arm_init.c',
    '../../external/libpng/arm/filter_neon_intrinsics.c',
    '../../external/libpng/arm/palette_neon_intrinsics.c',
  )
  libpng_arch_flags = ['-DPNG_ARM_NEON_OPT=2']
else
  libpng_sources += files(
    '../../external/libpng/intel/intel_init.c',
    '../../external/libpng/intel/filter_sse2_intrinsics.c',
  )
  libpng_arch_flags = ['-DPNG_INTEL_SSE_OPT=1']
endif
libpng_library = static_library(
  'png',
  libpng_sources,
  c_args: user_flags + user_include + zlib_include + libpng_include + libpng_arch_flags + [
    '-fvisibility=hidden',
    '-DPNG_IMPEXP=__attribute__((visibility("default")))',
  ],
  pic: true,
)
