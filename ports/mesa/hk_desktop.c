/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* Honeykrisp's device enumeration on DesktopOS: the GPU service speaking Mesa's Asahi native
 * context, reached through its virtio layer, in place of DRM nodes. */

#include <sys/eventfd.h>
#include <xf86drm.h>

#include "hk_instance.h"
#include "hk_physical_device.h"

#include "vk_log.h"

/* What Honeykrisp opens for the render node, the physical device's and each logical device's. The
 * GPU is reached through libgpu, so nothing asks anything of the descriptor: an eventfd, which
 * needs no file, so a process whose file view holds no /dev still finds the device. */
int hk_desktop_open_node(void) { return eventfd(0, EFD_CLOEXEC); }

VkResult hk_desktop_enumerate(struct vk_instance *vk_instance) {
  /* A machine without such a GPU fails the virtio layer's connect, so the device is incompatible,
   * and there is no device to report. The node names no file. */
  char render[] = "";
  drmDevice drm_device = {
      .available_nodes = 1 << DRM_NODE_RENDER,
      .bustype = DRM_BUS_PLATFORM,
  };
  drm_device.nodes = (char *[DRM_NODE_MAX]){0};
  drm_device.nodes[DRM_NODE_RENDER] = render;

  struct vk_physical_device *device;
  VkResult result = hk_create_drm_physical_device(vk_instance, &drm_device, &device);
  if (result == VK_ERROR_INCOMPATIBLE_DRIVER)
    return VK_SUCCESS;
  if (result != VK_SUCCESS)
    return result;

  list_addtail(&device->link, &vk_instance->physical_devices.list);
  return VK_SUCCESS;
}
