# PDFium, which Previewer draws PDF pages with, from the unmodified submodule: the targets of
# upstream's BUILD.gn files that its `pdfium` library is made of, with their source lists read by
# tools/pdfium-sources.py under the options that script names. Drawing is AGG's, there is no
# JavaScript engine and no XFA forms, and FreeType, libjpeg-turbo, libpng, zlib and ICU's common
# library are the system's. See README.md.
pdfium_root = src_root / 'external' / 'pdfium'
pdfium_sources = files(
  run_command(
    find_program('python3'),
    files('../../tools/pdfium-sources.py'),
    pdfium_root,
    'constants:constants',
    'core/fdrm:fdrm',
    'core/fpdfapi/cmaps:cmaps',
    'core/fpdfapi/edit:edit',
    'core/fpdfapi/font:font',
    'core/fpdfapi/page:page',
    'core/fpdfapi/parser:parser',
    'core/fpdfapi/render:render',
    'core/fpdfdoc:fpdfdoc',
    'core/fpdftext:fpdftext',
    'core/fxcodec:fxcodec',
    'core/fxcrt:fxcrt',
    'core/fxge:fxge',
    'fpdfsdk:fpdfsdk',
    'fpdfsdk/formfiller:formfiller',
    'fpdfsdk/pwl:pwl',
    'fxjs:fxjs',
    'third_party:fx_agg',
    check: true,
  ).stdout().strip().split('\n'),
)
pdfium_lcms_sources = files(
  run_command(
    find_program('python3'),
    files('../../tools/pdfium-sources.py'),
    pdfium_root,
    'third_party:fx_lcms2',
    check: true,
  ).stdout().strip().split('\n'),
)
pdfium_openjpeg_sources = files(
  run_command(
    find_program('python3'),
    files('../../tools/pdfium-sources.py'),
    pdfium_root,
    'third_party:fx_libopenjpeg',
    check: true,
  ).stdout().strip().split('\n'),
)

# What of Abseil PDFium uses: absl::Cleanup and absl::InlinedVector, which are headers alone, and
# absl::flat_hash_set, which needs the hash table's and the hash function's compiled parts and what
# they log and check with, and abseil.cc in place of the table sampler. Abseil is built here only
# for PDFium, inside libpdfium.so.
abseil_root = src_root / 'external' / 'abseil-cpp'
pdfium_abseil_sources = files(
  '../../external/abseil-cpp/absl/base/internal/raw_logging.cc',
  '../../external/abseil-cpp/absl/base/internal/hardening.cc',
  '../../external/abseil-cpp/absl/container/internal/raw_hash_set.cc',
  '../../external/abseil-cpp/absl/hash/internal/city.cc',
  '../../external/abseil-cpp/absl/hash/internal/hash.cc',
  'abseil.cc',
)

# Highway, the SIMD library PDFium's pixel compositing and stretching are written in, which picks
# the processor's best instructions at run time: the sources hwy.gni lists for its library. Built
# here only for PDFium, inside libpdfium.so.
highway_root = src_root / 'external' / 'highway'
pdfium_highway_sources = files(
  '../../external/highway/hwy/abort.cc',
  '../../external/highway/hwy/aligned_allocator.cc',
  '../../external/highway/hwy/per_target.cc',
  '../../external/highway/hwy/print.cc',
  '../../external/highway/hwy/targets.cc',
)

# The headers Chromium's build would provide, build/build_config.h answered for this system, and
# third_party/ names for the dependencies PDFium includes by their place in a Chromium checkout,
# each a link to the submodule; see include/.
pdfium_include = [
  '-I' + pdfium_root,
  '-I' + meson.current_source_dir() / 'include',
  '-I' + abseil_root,
  '-I' + highway_root,
  '-I' + pdfium_root / 'third_party' / 'lcms' / 'src' / 'include',
  '-I' + pdfium_root / 'third_party' / 'libopenjpeg',
]
pdfium_defines = [
  '-DFPDF_IMPLEMENTATION',
  # FPDF_EXPORT gives the API default visibility only in a component build.
  '-DCOMPONENT_BUILD',
  '-DPDF_ENABLE_FREETYPE',
  '-DPDF_USE_AGG',
  '-DOPJ_STATIC',
  '-DUSE_SYSTEM_ZLIB',
  '-DUSE_SYSTEM_LIBPNG',
  '-DUSE_SYSTEM_LIBJPEG',
  '-DUSE_SYSTEM_ICUUC',
  # FreeType's glyph name table, which a shared FreeType does not export, compiled into PDFium as
  # upstream's build does for a system FreeType.
  '-DDEFINE_PS_TABLES_DATA',
  '-DFT_CONFIG_OPTIONS_H=<ftoption.h>',
  '-DFT_CONFIG_MODULES_H=<ftmodule.h>',
]
pdfium_flags = user_flags + user_include + pdfium_include + pdfium_defines + harfbuzz_include + freetype_include + libjpeg_include + libpng_include + zlib_include + icu_public_flags + [
  '-fvisibility=hidden',
  '-O2',
  # Imported code, not cleaned up here.
  '-Wno-unused-parameter',
  '-Wno-missing-braces',
  '-Wno-implicit-int-float-conversion',
  '-fmacro-prefix-map=' + pdfium_root + '/=',
]
pdfium_library = static_library(
  'pdfium',
  pdfium_sources + pdfium_abseil_sources + pdfium_highway_sources,
  sources: [freetype_ftmodule_h],
  c_args: pdfium_flags,
  cpp_args: pdfium_flags + user_cxx_flags,
  pic: true,
)
pdfium_third_party_library = static_library(
  'pdfium-third-party',
  pdfium_lcms_sources + pdfium_openjpeg_sources,
  c_args: pdfium_flags,
  cpp_args: pdfium_flags + user_cxx_flags,
  pic: true,
)
pdfium_public_include = ['-I' + pdfium_root / 'public']
