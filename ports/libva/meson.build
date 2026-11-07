# libva, the VA-API core, from the unmodified submodule, and DesktopOS's display for it, which
# stands in for upstream's DRM, X11 and Wayland ones. See README.md.
libva_root = src_root / 'external' / 'libva'
libva_version = '2.24.1'
# The interface's version, which upstream's package reports and drivers are named for
# (__vaDriverInit_1_24), as distinct from the library's release.
libva_api_version = ['1', '24', '0']

subdir('va')

libva_include = [
  '-I' + fs.relative_to(meson.current_build_dir(), meson.global_build_root()),
  '-I' + libva_root,
  '-I' + libva_root / 'va',
]

# va_compat.c is left out: it gives programs linked against VA-API 0.32 their vaCreateSurfaces
# through a versioned symbol, and nothing here is versioned. Upstream's API carries no visibility
# marking and its internals are marked hidden, so the default visibility stays.
libva_library = static_library(
  'va',
  files(
    '../../external/libva/va/va.c',
    '../../external/libva/va/va_str.c',
    '../../external/libva/va/va_trace.c',
  ),
  sources: libva_version_header,
  # The C library has secure_getenv, which upstream's build looks for. Its trace names threads by
  # pthread_self where it has no system call for a thread's number, and warns that it does.
  c_args: user_flags + user_include + libva_include + [
    '-DVA_DRIVERS_PATH="/Desktop/Libraries"',
    '-DSYSCONFDIR="/etc"',
    '-DHAVE_SECURE_GETENV',
    '-Wno-#warnings',
  ],
  pic: true,
)

# The display, which exports vaGetDisplayDesktop alone.
libva_desktop_library = static_library(
  'va-desktop',
  files('va_desktop.c'),
  sources: libva_version_header,
  c_args: user_flags + user_include + libva_include + ['-fvisibility=hidden'],
  pic: true,
)

libva_sdk_headers = []
foreach header : [
  'va.h',
  'va_backend.h',
  'va_backend_prot.h',
  'va_backend_vpp.h',
  'va_compat.h',
  'va_dec_av1.h',
  'va_dec_hevc.h',
  'va_dec_jpeg.h',
  'va_dec_vp8.h',
  'va_dec_vp9.h',
  'va_dec_vvc.h',
  'va_drmcommon.h',
  'va_egl.h',
  'va_enc_av1.h',
  'va_enc_h264.h',
  'va_enc_hevc.h',
  'va_enc_jpeg.h',
  'va_enc_mpeg2.h',
  'va_enc_vp8.h',
  'va_enc_vp9.h',
  'va_fei.h',
  'va_fei_h264.h',
  'va_fei_hevc.h',
  'va_prot.h',
  'va_str.h',
  'va_tpi.h',
  'va_vpp.h',
]
  libva_sdk_headers += 'va/' + header + '=' + libva_root / 'va' / header
endforeach
libva_sdk_headers += 'va/va_version.h=' + libva_version_header.full_path()
