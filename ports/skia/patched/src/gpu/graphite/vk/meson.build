# Upstream's files in src/gpu/graphite/vk built from patched copies, each patch here named for the file
# it changes. This directory's build is searched for headers before external/skia, so a patched
# header replaces upstream's everywhere. See ports/skia/README.md, Patches.
foreach name : ['VulkanFramebuffer.cpp', 'VulkanFramebuffer.h', 'VulkanRenderPass.cpp']
  skia_patched_sources += custom_target(
    'skia-patched-' + name,
    input: [skia_root / 'src' / 'gpu' / 'graphite' / 'vk' / name, files(name + '.patch')],
    output: name,
    command: [skia_patch_program, '-s', '-o', '@OUTPUT@', '@INPUT0@', '@INPUT1@'],
  )
endforeach
