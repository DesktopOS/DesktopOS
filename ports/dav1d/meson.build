# The library from the unmodified submodule, configured as upstream's Meson build configures a
# release build for this machine: both bit depths, the assembly for the architecture, threads, and
# logging. Upstream's build probes the compiler and the C library; the answers are written down
# here instead. See README.md.
dav1d_root = src_root / 'external' / 'dav1d'
dav1d_version = '1.5.5'

dav1d_configuration = configuration_data()
dav1d_configuration.set10('CONFIG_8BPC', true)
dav1d_configuration.set10('CONFIG_16BPC', true)
dav1d_configuration.set10('CONFIG_LOG', true)
dav1d_configuration.set10('HAVE_ASM', true)
# What a release build sets: C versions of the DSP functions the assembly always replaces on the
# processors the build targets are left out.
dav1d_configuration.set10('TRIM_DSP_FUNCTIONS', true)
dav1d_configuration.set10('ENDIANNESS_BIG', false)
dav1d_configuration.set10('HAVE_C11_GENERIC', true)
dav1d_configuration.set10('HAVE_CLOCK_GETTIME', true)
dav1d_configuration.set10('HAVE_SIGACTION', true)
dav1d_configuration.set10('HAVE_POSIX_MEMALIGN', true)
dav1d_configuration.set10('HAVE_ALIGNED_ALLOC', true)
dav1d_configuration.set10('HAVE_MEMALIGN', false)
dav1d_configuration.set10('HAVE_SYS_TYPES_H', true)
dav1d_configuration.set10('HAVE_UNISTD_H', true)
dav1d_configuration.set10('HAVE_IO_H', false)
# getauxval reports AT_HWCAP in Linux's encoding, which src/arm/cpu.c reads for the dot product,
# matrix multiplication and SVE extensions. The kernel reports the first alone.
dav1d_configuration.set10('HAVE_GETAUXVAL', true)
dav1d_configuration.set10('HAVE_ELF_AUX_INFO', false)
dav1d_configuration.set10('HAVE_PTHREAD_NP_H', false)
dav1d_configuration.set10('HAVE_PTHREAD_GETAFFINITY_NP', false)
dav1d_configuration.set10('HAVE_PTHREAD_SETAFFINITY_NP', false)
dav1d_configuration.set10('HAVE_PTHREAD_SETNAME_NP', true)
dav1d_configuration.set10('HAVE_PTHREAD_SET_NAME_NP', false)
# Only glibc's minimum thread stack is looked up with dlsym, so the library needs no loader.
dav1d_configuration.set10('HAVE_DLSYM', false)
dav1d_configuration.set10('ARCH_AARCH64', arch == 'aarch64')
dav1d_configuration.set10('ARCH_ARM', false)
dav1d_configuration.set10('ARCH_X86', arch == 'x86_64')
dav1d_configuration.set10('ARCH_X86_64', arch == 'x86_64')
dav1d_configuration.set10('ARCH_X86_32', false)
foreach name : [
  'ARCH_PPC64LE',
  'ARCH_RISCV',
  'ARCH_RV32',
  'ARCH_RV64',
  'ARCH_LOONGARCH',
  'ARCH_LOONGARCH32',
  'ARCH_LOONGARCH64',
]
  dav1d_configuration.set10(name, false)
endforeach
# What upstream's probes find the integrated assembler accepts: position-independent code, the
# .arch and .arch_extension directives and every extension's instructions, but not .func.
dav1d_configuration.set10('HAVE_AS_FUNC', false)
dav1d_configuration.set10('HAVE_AS_ARCH_DIRECTIVE', arch == 'aarch64')
foreach name : ['DOTPROD', 'I8MM', 'SVE', 'SVE2']
  dav1d_configuration.set10('HAVE_AS_ARCHEXT_' + name + '_DIRECTIVE', arch == 'aarch64')
  dav1d_configuration.set10('HAVE_' + name, arch == 'aarch64')
endforeach
if arch == 'aarch64'
  dav1d_configuration.set('PIC', '3')
  dav1d_configuration.set('AS_ARCH_LEVEL', 'armv8.6-a+crc')
endif
dav1d_config = configure_file(output: 'config.h', configuration: dav1d_configuration)
configure_file(
  input: '../../external/dav1d/include/vcs_version.h.in',
  output: 'vcs_version.h',
  configuration: {'VCS_TAG': dav1d_version},
)

# The configured headers relative to the build directory, as toybox_include_flags in
# apps/meson.build explains, and upstream's include directories.
dav1d_build_include = '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root())
dav1d_include = ['-I' + dav1d_root / 'include']
dav1d_flags = user_flags + user_include + dav1d_include + [
  dav1d_build_include,
  '-I' + dav1d_root,
  '-I' + dav1d_root / 'include' / 'dav1d',
  '-std=c99',
  '-D_GNU_SOURCE',
  '-fvisibility=hidden',
  '-fomit-frame-pointer',
  '-ffast-math',
  '-Wno-unused-parameter',
  '-Wno-missing-field-initializers',
]
if arch == 'aarch64'
  dav1d_flags += '-fno-align-functions'
endif

dav1d_sources = files(
  '../../external/dav1d/src/cdf.c',
  '../../external/dav1d/src/cpu.c',
  '../../external/dav1d/src/ctx.c',
  '../../external/dav1d/src/data.c',
  '../../external/dav1d/src/decode.c',
  '../../external/dav1d/src/dequant_tables.c',
  '../../external/dav1d/src/getbits.c',
  '../../external/dav1d/src/intra_edge.c',
  '../../external/dav1d/src/itx_1d.c',
  '../../external/dav1d/src/lf_mask.c',
  '../../external/dav1d/src/lib.c',
  '../../external/dav1d/src/log.c',
  '../../external/dav1d/src/mem.c',
  '../../external/dav1d/src/msac.c',
  '../../external/dav1d/src/obu.c',
  '../../external/dav1d/src/pal.c',
  '../../external/dav1d/src/picture.c',
  '../../external/dav1d/src/qm.c',
  '../../external/dav1d/src/ref.c',
  '../../external/dav1d/src/refmvs.c',
  '../../external/dav1d/src/scan.c',
  '../../external/dav1d/src/tables.c',
  '../../external/dav1d/src/thread_task.c',
  '../../external/dav1d/src/warpmv.c',
  '../../external/dav1d/src/wedge.c',
)
# Compiled once for each bit depth.
dav1d_template_sources = files(
  '../../external/dav1d/src/cdef_apply_tmpl.c',
  '../../external/dav1d/src/cdef_tmpl.c',
  '../../external/dav1d/src/fg_apply_tmpl.c',
  '../../external/dav1d/src/filmgrain_tmpl.c',
  '../../external/dav1d/src/ipred_prepare_tmpl.c',
  '../../external/dav1d/src/ipred_tmpl.c',
  '../../external/dav1d/src/itx_tmpl.c',
  '../../external/dav1d/src/lf_apply_tmpl.c',
  '../../external/dav1d/src/loopfilter_tmpl.c',
  '../../external/dav1d/src/looprestoration_tmpl.c',
  '../../external/dav1d/src/lr_apply_tmpl.c',
  '../../external/dav1d/src/mc_tmpl.c',
  '../../external/dav1d/src/recon_tmpl.c',
)

# The assembly for both bit depths, which picks what the processor has at run time. aarch64's is
# preprocessed and assembled by clang; x86-64's is NASM's.
dav1d_assembly_objects = []
if arch == 'aarch64'
  dav1d_sources += files(
    '../../external/dav1d/src/arm/cpu.c',
    '../../external/dav1d/src/arm/64/cdef.S',
    '../../external/dav1d/src/arm/64/cdef16.S',
    '../../external/dav1d/src/arm/64/filmgrain.S',
    '../../external/dav1d/src/arm/64/filmgrain16.S',
    '../../external/dav1d/src/arm/64/ipred.S',
    '../../external/dav1d/src/arm/64/ipred16.S',
    '../../external/dav1d/src/arm/64/itx.S',
    '../../external/dav1d/src/arm/64/itx16.S',
    '../../external/dav1d/src/arm/64/lf_mask.S',
    '../../external/dav1d/src/arm/64/loopfilter.S',
    '../../external/dav1d/src/arm/64/loopfilter16.S',
    '../../external/dav1d/src/arm/64/looprestoration.S',
    '../../external/dav1d/src/arm/64/looprestoration16.S',
    '../../external/dav1d/src/arm/64/looprestoration_common.S',
    '../../external/dav1d/src/arm/64/mc.S',
    '../../external/dav1d/src/arm/64/mc16.S',
    '../../external/dav1d/src/arm/64/mc16_sve.S',
    '../../external/dav1d/src/arm/64/mc_dotprod.S',
    '../../external/dav1d/src/arm/64/msac.S',
    '../../external/dav1d/src/arm/64/refmvs.S',
  )
else
  dav1d_sources += files('../../external/dav1d/src/x86/cpu.c')
  dav1d_assembly_configuration = configuration_data()
  dav1d_assembly_configuration.set('private_prefix', 'dav1d')
  dav1d_assembly_configuration.set10('ARCH_X86_64', true)
  dav1d_assembly_configuration.set10('ARCH_X86_32', false)
  dav1d_assembly_configuration.set10('PIC', true)
  dav1d_assembly_configuration.set('STACK_ALIGNMENT', 16)
  # x86-64-v3 code may use AVX, so the SSE functions are encoded with VEX too.
  dav1d_assembly_configuration.set10('FORCE_VEX_ENCODING', true)
  dav1d_config_asm = configure_file(
    output: 'config.asm',
    output_format: 'nasm',
    configuration: dav1d_assembly_configuration,
  )
  dav1d_nasm = find_program('nasm')
  foreach source : files(
    '../../external/dav1d/src/x86/cdef16_avx2.asm',
    '../../external/dav1d/src/x86/cdef16_avx512.asm',
    '../../external/dav1d/src/x86/cdef16_sse.asm',
    '../../external/dav1d/src/x86/cdef_avx2.asm',
    '../../external/dav1d/src/x86/cdef_avx512.asm',
    '../../external/dav1d/src/x86/cdef_sse.asm',
    '../../external/dav1d/src/x86/cpuid.asm',
    '../../external/dav1d/src/x86/filmgrain16_avx2.asm',
    '../../external/dav1d/src/x86/filmgrain16_avx512.asm',
    '../../external/dav1d/src/x86/filmgrain16_sse.asm',
    '../../external/dav1d/src/x86/filmgrain_avx2.asm',
    '../../external/dav1d/src/x86/filmgrain_avx512.asm',
    '../../external/dav1d/src/x86/filmgrain_sse.asm',
    '../../external/dav1d/src/x86/ipred16_avx2.asm',
    '../../external/dav1d/src/x86/ipred16_avx512.asm',
    '../../external/dav1d/src/x86/ipred16_sse.asm',
    '../../external/dav1d/src/x86/ipred_avx2.asm',
    '../../external/dav1d/src/x86/ipred_avx512.asm',
    '../../external/dav1d/src/x86/ipred_sse.asm',
    '../../external/dav1d/src/x86/itx16_avx2.asm',
    '../../external/dav1d/src/x86/itx16_avx512.asm',
    '../../external/dav1d/src/x86/itx16_sse.asm',
    '../../external/dav1d/src/x86/itx_avx2.asm',
    '../../external/dav1d/src/x86/itx_avx512.asm',
    '../../external/dav1d/src/x86/itx_sse.asm',
    '../../external/dav1d/src/x86/lf_mask.asm',
    '../../external/dav1d/src/x86/loopfilter16_avx2.asm',
    '../../external/dav1d/src/x86/loopfilter16_avx512.asm',
    '../../external/dav1d/src/x86/loopfilter16_sse.asm',
    '../../external/dav1d/src/x86/loopfilter_avx2.asm',
    '../../external/dav1d/src/x86/loopfilter_avx512.asm',
    '../../external/dav1d/src/x86/loopfilter_sse.asm',
    '../../external/dav1d/src/x86/looprestoration16_avx2.asm',
    '../../external/dav1d/src/x86/looprestoration16_avx512.asm',
    '../../external/dav1d/src/x86/looprestoration16_sse.asm',
    '../../external/dav1d/src/x86/looprestoration_avx2.asm',
    '../../external/dav1d/src/x86/looprestoration_avx512.asm',
    '../../external/dav1d/src/x86/looprestoration_sse.asm',
    '../../external/dav1d/src/x86/mc16_avx2.asm',
    '../../external/dav1d/src/x86/mc16_avx512.asm',
    '../../external/dav1d/src/x86/mc16_sse.asm',
    '../../external/dav1d/src/x86/mc_avx2.asm',
    '../../external/dav1d/src/x86/mc_avx512.asm',
    '../../external/dav1d/src/x86/mc_sse.asm',
    '../../external/dav1d/src/x86/msac.asm',
    '../../external/dav1d/src/x86/pal.asm',
    '../../external/dav1d/src/x86/refmvs.asm',
  )
    dav1d_assembly_objects += custom_target(
      'dav1d-' + fs.stem(source),
      input: source,
      output: fs.stem(source) + '.o',
      depfile: fs.stem(source) + '.o.d',
      command: [
        dav1d_nasm,
        '-f',
        'elf64',
        '-I',
        dav1d_root / 'src' + '/',
        '-I',
        meson.current_build_dir() + '/',
        '-MQ',
        '@OUTPUT@',
        '-MF',
        '@DEPFILE@',
        '@INPUT@',
        '-o',
        '@OUTPUT@',
      ],
    )
  endforeach
endif

dav1d_bitdepth_libraries = []
foreach bitdepth : ['8', '16']
  dav1d_bitdepth_libraries += static_library(
    'dav1d-' + bitdepth,
    dav1d_template_sources,
    sources: dav1d_config,
    c_args: dav1d_flags + ['-DBITDEPTH=' + bitdepth],
    pic: true,
  )
endforeach
dav1d_library = static_library(
  'dav1d',
  dav1d_sources,
  dav1d_assembly_objects,
  sources: dav1d_config,
  c_args: dav1d_flags,
  link_whole: dav1d_bitdepth_libraries,
  pic: true,
)
dav1d_sdk_headers = []
foreach header : ['common.h', 'data.h', 'dav1d.h', 'headers.h', 'picture.h', 'version.h']
  dav1d_sdk_headers += 'dav1d/' + header + '=' + dav1d_root / 'include' / 'dav1d' / header
endforeach
