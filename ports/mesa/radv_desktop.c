/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* RADV's device enumeration on DesktopOS: the GPU service speaking the amdgpu native-context
 * protocol, reached through amdgpu_virtio with no file descriptor, in place of DRM nodes. */

#include <stdio.h>
#include <xf86drm.h>

#include "radv_physical_device.h"

#include <gpu/native.h>

#define DESKTOP_ATI_VENDOR_ID 0x1002

VkResult radv_desktop_enumerate(struct vk_instance *vk_instance) {
  struct radv_instance *instance = container_of(vk_instance, struct radv_instance, vk);

  /* A machine without such a GPU has no device to report, which is not an error. */
  desktop_gpu *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!gpu)
    return VK_SUCCESS;

  /* The service names the device by its PCI function, as "pciBB:DD.F". */
  drmPciBusInfo bus = {0};
  desktop_gpu_capabilities capabilities;
  if (!desktop_gpu_get_capabilities(gpu, &capabilities) && capabilities.device) {
    unsigned int number = 0, device = 0, function = 0;
    if (sscanf(capabilities.device, "pci%x:%x.%x", &number, &device, &function) == 3) {
      bus.bus = number;
      bus.dev = device;
      bus.func = function;
    }
  }
  desktop_gpu_close(gpu);

  /* No DRM nodes: radv_physical_device_try_create reaches the device through amdgpu_virtio
   * alone, as it does for AMD_FORCE_VPIPE. */
  drmPciDeviceInfo pci = {.vendor_id = DESKTOP_ATI_VENDOR_ID};
  drmDevice drm_device = {
      .available_nodes = 0,
      .bustype = DRM_BUS_PCI,
      .businfo.pci = &bus,
      .deviceinfo.pci = &pci,
  };
  struct radv_physical_device *pdev;
  VkResult result = radv_physical_device_try_create(instance, &drm_device, &pdev);
  if (result == VK_ERROR_INCOMPATIBLE_DRIVER)
    return VK_SUCCESS;
  if (result != VK_SUCCESS)
    return result;

  list_addtail(&pdev->vk.link, &vk_instance->physical_devices.list);
  return VK_SUCCESS;
}
