# Intel's media driver, the VA driver for an Intel GPU, and gmmlib, which it lays out surfaces
# with, each cross-compiled by its own CMake build against the SDK. The driver reaches the GPU
# through the Intel virtio layer library/mesa builds beside ANV, so it is built where ANV is, for
# the PC. See ports/media-driver/README.md.
media_driver_built = mesa_radv
if media_driver_built
  media_driver = custom_target(
    'media-driver',
    output: [
      'iHD_drv_video.so',
      'iHD_drv_video.so.dbg',
      'libigdgmm.so.12',
      'libigdgmm.so.12.dbg',
    ],
    input: [sdk_export, mesa_icds[11]],
    depend_files: files(
      '../../tools/media-driver-port.py',
      '../../tools/toolchain.py',
      '../../ports/media-driver/intel_virtio_desktop.h',
    ),
    command: [
      find_program(meson.project_source_root() / 'tools' / 'media-driver-port.py'),
      '--sdk',
      sdk_directory,
      '--stamp',
      '@INPUT0@',
      '--root',
      meson.project_source_root(),
      '--work',
      meson.current_build_dir() / 'work',
      '--intel-virtio',
      '@INPUT1@',
      '--objcopy',
      cross_tools['objcopy'],
      '--driver',
      '@OUTPUT0@',
      '--gmm',
      '@OUTPUT2@',
    ],
    console: true,
    build_by_default: true,
  )
endif
