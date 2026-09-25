mesa_port_tool = find_program(meson.project_source_root() / 'tools' / 'mesa-port.py')
mesa_backend = files('../../ports/mesa/vn_renderer_desktop.c')

mesa_venus_icd = custom_target(
  'libvulkan_virtio.so',
  output: ['libvulkan_virtio.so', 'virtio_icd.json'],
  input: mesa_backend,
  depends: [
    gpu_shared_library,
    base_cpp_shared_library,
    cxx_shared_library,
    base_shared_library,
  ],
  build_by_default: true,
  command: [
    mesa_port_tool,
    '--root',
    meson.project_source_root(),
    '--root-build',
    meson.project_build_root(),
    '--work',
    meson.current_build_dir() / 'mesa-port',
    '--arch',
    arch,
    '--backend',
    '@INPUT@',
    '--output',
    '@OUTPUT0@',
    '--manifest',
    '@OUTPUT1@',
  ],
)
