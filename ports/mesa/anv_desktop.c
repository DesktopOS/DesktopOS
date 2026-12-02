/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* ANV's device enumeration on DesktopOS: the GPU service speaking the xe native context, reached
 * through Mesa's Intel virtio layer, in place of DRM nodes. */

#include <xf86drm.h>

#include "anv_private.h"

#define DESKTOP_INTEL_VENDOR_ID 0x8086

VkResult anv_desktop_enumerate(struct vk_instance *vk_instance) {
  /* anv_physical_device_try_create opens the render node and hands the descriptor to the virtio
   * layer, which takes every descriptor for the GPU service (xe_virtio_desktop.c): /dev/null
   * stands in for the node. A machine without an Intel GPU fails the layer's connect, so the
   * device is incompatible, and there is no device to report. ANV reads the PCI identity from the
   * service's capset, not from here. There is no primary node, which ANV opens only to give the
   * WSI; DesktopOS's display WSI reaches the display through libgpu (wsi_display_desktop.c). */
  char render[] = "/dev/null";
  char primary[] = "";
  drmPciBusInfo bus = {0};
  drmPciDeviceInfo pci = {.vendor_id = DESKTOP_INTEL_VENDOR_ID};
  drmDevice drm_device = {
      .available_nodes = 1 << DRM_NODE_RENDER,
      .bustype = DRM_BUS_PCI,
      .businfo.pci = &bus,
      .deviceinfo.pci = &pci,
  };
  drm_device.nodes = (char *[DRM_NODE_MAX]){0};
  drm_device.nodes[DRM_NODE_PRIMARY] = primary;
  drm_device.nodes[DRM_NODE_RENDER] = render;

  struct vk_physical_device *device;
  VkResult result = anv_physical_device_try_create(vk_instance, &drm_device, &device);
  if (result == VK_ERROR_INCOMPATIBLE_DRIVER)
    return VK_SUCCESS;
  if (result != VK_SUCCESS)
    return result;

  list_addtail(&device->link, &vk_instance->physical_devices.list);
  return VK_SUCCESS;
}
