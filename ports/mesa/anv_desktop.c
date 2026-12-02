/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* ANV's device enumeration on DesktopOS: the GPU service speaking the xe native context, reached
 * through Mesa's Intel virtio layer, in place of DRM nodes. */

#include <sys/eventfd.h>
#include <xf86drm.h>

#include "anv_private.h"

#define DESKTOP_INTEL_VENDOR_ID 0x8086

/* What ANV opens for the render node, the physical device's and each logical device's, and hands
 * to the virtio layer, which takes every descriptor for the GPU service (xe_virtio_desktop.c): an
 * eventfd, which needs no file, so a process whose file view holds no /dev, as Chromium's GPU
 * process's does not, still finds the device. */
int anv_desktop_open_node(void) { return eventfd(0, EFD_CLOEXEC); }

VkResult anv_desktop_enumerate(struct vk_instance *vk_instance) {
  /* A machine without an Intel GPU fails the virtio layer's connect, so the device is
   * incompatible, and there is no device to report. ANV reads the PCI identity from the service's
   * capset, not from here. The nodes name no file: ANV opens anv_desktop_open_node's descriptor in
   * place of the render node, and the primary node only to give the WSI, whereas DesktopOS's
   * display WSI reaches the display through libgpu (wsi_display_desktop.c). */
  char render[] = "";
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
