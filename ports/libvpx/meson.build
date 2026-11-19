# VP8 and VP9 from the unmodified submodule, at the revision Chromium's DEPS pins, built as Chromium
# builds it: the sources and the configurations libvpx's own configure script wrote, which Chromium
# keeps (external/chromium/third_party/libvpx), for Linux on 64-bit ARM with high bit depth and on
# x86-64, the encoders with the decoders, since the function tables name both, and the SIMD code
# chosen at run time. tools/libvpx-sources.py reads the lists. See README.md.
libvpx_root = src_root / 'external' / 'libvpx'
libvpx_version = '1.17.0-63-gde61454cf'
libvpx_chromium = src_root / 'external' / 'chromium' / 'third_party' / 'libvpx'
libvpx_configuration = arch == 'aarch64' ? 'arm64-highbd' : 'x64'
libvpx_config_dir = libvpx_chromium / 'source' / 'config' / 'linux' / libvpx_configuration
libvpx_gni = libvpx_chromium / 'libvpx_srcs.gni'
libvpx_lists = arch == 'aarch64' ? 'libvpx_srcs_arm64_highbd' : 'libvpx_srcs_x86_64'

# The sources of a list in Chromium's libvpx_srcs.gni.
libvpx_sources_tool = files('../../tools/libvpx-sources.py')[0]
libvpx_list = {}
foreach suffix : arch == 'aarch64' ? [
  '',
  '_neon',
  '_neon_dotprod',
  '_neon_i8mm',
  '_sve',
  '_sve2',
] : ['', '_assembly', '_mmx', '_sse2', '_ssse3', '_sse4_1', '_avx', '_avx2']
  listed = run_command(
    find_program('python3'),
    libvpx_sources_tool,
    libvpx_gni,
    libvpx_lists + suffix,
    check: true,
  ).stdout().strip()
  sources = []
  foreach source : listed == '' ? [] : listed.split('\n')
    sources += '../../external/libvpx/' + source
  endforeach
  libvpx_list += {suffix: sources}
endforeach

libvpx_include = ['-I' + libvpx_root, '-I' + libvpx_config_dir]
libvpx_flags = user_flags + user_include + libvpx_include + [
  '-I' + libvpx_chromium / 'source' / 'config',
  '-O2',
  # Imported code, not cleaned up here, as Chromium's build quiets it.
  '-Wno-unused-function',
  '-Wno-unused-variable',
  '-Wno-unused-but-set-variable',
  '-Wno-parentheses-equality',
  '-Wno-sign-compare',
]

# What each group of SIMD code is compiled for, as Chromium's build compiles it.
libvpx_groups = arch == 'aarch64' ? {
  '_neon': [],
  '_neon_dotprod': ['-march=armv8.2-a+dotprod'],
  '_neon_i8mm': ['-march=armv8.2-a+i8mm'],
  '_sve': ['-march=armv8.2-a+dotprod+i8mm+sve'],
  '_sve2': ['-march=armv9-a+sve2'],
} : {
  '_mmx': ['-mmmx'],
  '_sse2': ['-msse2'],
  '_ssse3': ['-mssse3'],
  '_sse4_1': ['-msse4.1'],
  '_avx': ['-mavx'],
  '_avx2': ['-mavx2'],
}
libvpx_group_libraries = []
foreach suffix, flags : libvpx_groups
  if libvpx_list[suffix].length() > 0
    libvpx_group_libraries += static_library(
      'vpx' + suffix,
      files(libvpx_list[suffix]),
      c_args: libvpx_flags + flags,
      pic: true,
    )
  endif
endforeach

# CPU detection on aarch64 knows only how Linux reports the processor's extensions, AT_HWCAP and
# AT_HWCAP2 through getauxval, which this kernel reports in the same encoding (as dav1d relies on),
# so it is compiled as for Linux.
libvpx_main_sources = []
libvpx_detection = []
foreach source : libvpx_list['']
  if source.endswith('aarch64_cpudetect.c')
    libvpx_detection += source
  else
    libvpx_main_sources += source
  endif
endforeach
if libvpx_detection.length() > 0
  libvpx_group_libraries += static_library(
    'vpx-detect',
    files(libvpx_detection),
    c_args: libvpx_flags + ['-D__linux__'],
    pic: true,
  )
endif

libvpx_assembly_objects = []
if arch == 'x86_64'
  libvpx_nasm = find_program('nasm')
  foreach source : libvpx_list['_assembly']
    libvpx_assembly_objects += custom_target(
      'vpx-' + source.replace('../../external/libvpx/', '').replace('/', '-'),
      input: files(source),
      output: source.replace('../../external/libvpx/', '').replace('/', '-') + '.o',
      depfile: source.replace('../../external/libvpx/', '').replace('/', '-') + '.o.d',
      command: [
        libvpx_nasm,
        '-f',
        'elf64',
        '-DPIC',
        '-DCHROMIUM',
        '-I',
        libvpx_root + '/',
        '-I',
        libvpx_config_dir + '/',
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

libvpx_library = static_library(
  'vpx',
  files(libvpx_main_sources) + files(
    '../../external/chromium/third_party/libvpx/source/config/linux/' + libvpx_configuration + '/vpx_config.c',
  ),
  libvpx_assembly_objects,
  c_args: libvpx_flags,
  link_whole: libvpx_group_libraries,
  pic: true,
)
libvpx_exports = files('libvpx.map')[0]
