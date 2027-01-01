mesa_port_tool = find_program(meson.project_source_root() / 'tools' / 'mesa-port.py')
mesa_ports = files(
  '../../ports/mesa/vn_renderer_desktop.c',
  '../../ports/mesa/vdrm_desktop.c',
  '../../ports/mesa/radv_desktop.c',
  '../../ports/mesa/xe_virtio_desktop.c',
  '../../ports/mesa/anv_desktop.c',
  '../../ports/mesa/hk_desktop.c',
  '../../ports/mesa/futex_desktop.cpp',
  '../../ports/mesa/wsi_display_desktop.c',
  '../../ports/mesa/wsi_window_desktop.c',
  '../../ports/mesa/ac_rtld_none.c',
)
# What the port patches in, and the DesktopOS headers the replaced backends include, which the
# script's own build does not track.
mesa_port_depends = files(
  '../../tools/mesa-port.py',
  '../../tools/license_notices.py',
  '../../user-include/gpu/native.h',
  '../../user-include/gpu/xe_native.h',
  '../../user-include/vulkan/vk_icd_desktop.h',
  '../../user-include/vulkan/vulkan_desktop.h',
  '../../user-include/window/surface.h',
  '../../user-include/va/va_desktop.h',
)

# RADV and radeonsi's VA driver are built for the PC alone, whose AMD GPU the amdgpu driver serves,
# and ANV with them, whose Intel GPU the intelgpu driver serves, with the Intel virtio layer on its
# own for Intel's media driver (library/media-driver). RADV compiles its BVH and
# radix-sort shaders with the host's glslang; ANV compiles its internal OpenCL shaders with Mesa's
# own tools, which the script builds for the host against its own LLVM and SPIRV-LLVM-Translator,
# from Homebrew or the Linux distribution. The VA driver is compiled against the headers of the
# system's libva, whose version header ports/libva generates.
mesa_radv = arch == 'x86_64'
mesa_outputs = ['libvulkan_virtio.so', 'virtio_icd.json', 'libvulkan_virtio.so.dbg']
mesa_driver_arguments = []
if mesa_radv
  if not find_program('glslangValidator', dirs: extra_bin_dirs, required: false).found()
    error(
      'Required host tool "glslangValidator" was not found on PATH.\n' + 'Install it with:  ' + install_command + (
        build_machine.system() == 'darwin' ? 'glslang' : 'glslang-tools'
      ),
    )
  endif
  mesa_outputs += ['libvulkan_radeon.so', 'radeon_icd.json', 'libvulkan_radeon.so.dbg']
  mesa_outputs += ['radeonsi_drv_video.so', 'radeonsi_drv_video.so.dbg']
  mesa_outputs += ['libvulkan_intel.so', 'intel_icd.json', 'libvulkan_intel.so.dbg']
  mesa_outputs += ['libintel_virtio.so', 'libintel_virtio.so.dbg']
  mesa_driver_arguments = [
    '--radv-output',
    '@OUTPUT3@',
    '--radv-manifest',
    '@OUTPUT4@',
    '--va-output',
    '@OUTPUT6@',
    '--libva-version-header',
    libva_version_header.full_path(),
    '--anv-output',
    '@OUTPUT8@',
    '--anv-manifest',
    '@OUTPUT9@',
    '--intel-virtio-output',
    '@OUTPUT11@',
  ]
endif

# Honeykrisp is built for the Mac's architecture, whose GPU the applegpu driver serves. Its internal
# shaders are OpenCL C too.
if arch == 'aarch64'
  mesa_outputs += ['libvulkan_asahi.so', 'asahi_icd.json', 'libvulkan_asahi.so.dbg']
  mesa_driver_arguments += ['--honeykrisp-output', '@OUTPUT3@', '--honeykrisp-manifest', '@OUTPUT4@']
endif

# The license notices of the sources the ICDs are linked from, which the system volume carries
# under /Desktop/Licenses; see licenses.md.
mesa_notices_index = mesa_outputs.length()
mesa_outputs += ['mesa-notices.txt', 'libdrm-notices.txt']
mesa_notices_arguments = [
  '--notices',
  '@OUTPUT@0@@'.format(mesa_notices_index),
  '--libdrm-notices',
  '@OUTPUT@0@@'.format(mesa_notices_index + 1),
]

mesa_icds = custom_target(
  'mesa-icds',
  output: mesa_outputs,
  input: mesa_ports + (mesa_radv ? [libva_version_header] : []),
  depend_files: mesa_port_depends,
  depends: [
    gpu_shared_library,
    window_shared_library,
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
  ] + mesa_driver_arguments + mesa_notices_arguments,
)
