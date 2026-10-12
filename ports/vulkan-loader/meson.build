vulkan_loader_root = src_root / 'external' / 'vulkan-loader'
vulkan_headers = src_root / 'external' / 'mesa' / 'include'

vulkan_loader_sources = files(
  '../../external/vulkan-loader/loader/allocation.c',
  '../../external/vulkan-loader/loader/cJSON.c',
  '../../external/vulkan-loader/loader/debug_utils.c',
  '../../external/vulkan-loader/loader/extension_manual.c',
  '../../external/vulkan-loader/loader/gpa_helper.c',
  '../../external/vulkan-loader/loader/loader_environment.c',
  '../../external/vulkan-loader/loader/loader_json.c',
  '../../external/vulkan-loader/loader/log.c',
  '../../external/vulkan-loader/loader/settings.c',
  '../../external/vulkan-loader/loader/terminator.c',
  '../../external/vulkan-loader/loader/trampoline.c',
  '../../external/vulkan-loader/loader/unknown_function_handling.c',
)

# loader.c and wsi.c with VK_DESKTOP_window_surface added; see README.md.
vulkan_loader_port_tool = find_program(src_root / 'tools' / 'vulkan-loader-port.py')
vulkan_loader_sources += custom_target(
  'vulkan-loader-desktop',
  input: files(
    '../../external/vulkan-loader/loader/loader.c',
    '../../external/vulkan-loader/loader/generated/vk_loader_extensions.c',
    '../../external/vulkan-loader/loader/wsi.c',
  ),
  output: ['loader.c', 'wsi.c'],
  command: [vulkan_loader_port_tool, vulkan_loader_root / 'loader', '@OUTPUT0@', '@OUTPUT1@'],
  depend_files: files(
    '../../tools/vulkan-loader-port.py',
    '../../user-include/vulkan/vk_icd_desktop.h',
    '../../user-include/vulkan/vulkan_desktop.h',
  ),
)

# DesktopOS supplies the POSIX, pthread and dynamic-loader interfaces used by
# the loader's common Unix platform. The Linux device-ordering helper is not
# compiled, and a missing /proc/self/exe path simply disables executable-local
# manifest discovery.
vulkan_loader_flags = user_flags + user_include + [
  '-D__linux__=1',
  '-D_GNU_SOURCE',
  '-DVK_ENABLE_BETA_EXTENSIONS',
  '-DFALLBACK_CONFIG_DIRS="/Desktop/Libraries"',
  '-DFALLBACK_DATA_DIRS="/Desktop/Libraries"',
  '-DSYSCONFDIR="/Desktop/Libraries"',
  '-I' + vulkan_loader_root / 'loader',
  '-I' + vulkan_loader_root / 'loader' / 'generated',
  '-I' + vulkan_headers,
]

vulkan_loader_library = static_library(
  'vulkan-loader',
  vulkan_loader_sources,
  c_args: vulkan_loader_flags,
  pic: true,
)
