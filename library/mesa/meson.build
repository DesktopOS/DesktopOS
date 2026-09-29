mesa_port_tool = find_program(meson.project_source_root() / 'tools' / 'mesa-port.py')
mesa_ports = files(
  '../../ports/mesa/vn_renderer_desktop.c',
  '../../ports/mesa/vdrm_desktop.c',
  '../../ports/mesa/radv_desktop.c',
  '../../ports/mesa/futex_desktop.cpp',
  '../../ports/mesa/wsi_display_desktop.c',
)

# RADV is built for the PC alone, whose AMD GPU the amdgpu driver serves. It compiles its BVH and
# radix-sort shaders with the host's glslang.
mesa_radv = arch == 'x86_64'
mesa_outputs = ['libvulkan_virtio.so', 'virtio_icd.json', 'libvulkan_virtio.so.dbg']
mesa_radv_arguments = []
if mesa_radv
  if not find_program('glslangValidator', dirs: extra_bin_dirs, required: false).found()
    error(
      'Required host tool "glslangValidator" was not found on PATH.\n' + 'Install it with:  brew install glslang',
    )
  endif
  mesa_outputs += ['libvulkan_radeon.so', 'radeon_icd.json', 'libvulkan_radeon.so.dbg']
  mesa_radv_arguments = ['--radv-output', '@OUTPUT3@', '--radv-manifest', '@OUTPUT4@']
endif

mesa_icds = custom_target(
  'mesa-icds',
  output: mesa_outputs,
  input: mesa_ports,
  depends: [
    gpu_shared_library,
    base_cpp_shared_library,
    cxx_shared_library,
    base_shared_library,
    compiler_rt_library,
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
    '--ports',
    meson.project_source_root() / 'ports' / 'mesa',
    '--objcopy',
    cross_tools['objcopy'],
    '--output',
    '@OUTPUT0@',
    '--manifest',
    '@OUTPUT1@',
  ] + mesa_radv_arguments,
)
