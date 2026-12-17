/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* VK_KHR_display on DesktopOS: each lit output of display/0 as a VkDisplayKHR named by its
 * connector, in the one mode it is lit at, with a plane of its own, presenting swapchain images on
 * that output through the display's GPU. It replaces Mesa's wsi_common_display.c, which drives
 * Linux KMS; see ports/mesa/README.md, Presenting.
 *
 * Each swapchain image is frame buffer memory, allocated through Mesa's DRM image path with the
 * layouts the display's GPU can present, its own and then DRM_FORMAT_MOD_LINEAR, of which the
 * driver picks the first it renders best, exported as the descriptor DesktopOS gives in place of a
 * dma-buf, and imported through the display's GPU. Each present names the image's layout.
 *
 * vkQueuePresentKHR queues the image and returns. The swapchain's present thread takes queued
 * images in order, waits for each frame's rendering, since nothing waits for a buffer implicitly
 * here, then asks the GPU to show the image and waits until it is on the screen. So presenting is
 * FIFO, paced by the display, and an image is free again once another has replaced it on the
 * screen. An acquire waits for that. VK_KHR_present_wait waits for a present to reach the screen,
 * not only for its rendering. */

#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include "util/cnd_monotonic.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "vk_device.h"
#include "vk_instance.h"
#include "vk_physical_device.h"
#include "vk_util.h"
#include "wsi_common_display.h"
#include "wsi_common_entrypoints.h"
#include "wsi_common_private.h"

#include "drm-uapi/drm_fourcc.h"

#include <gpu/native.h>

/* The refresh rate reported for an output whose mode gives none. */
#define DESKTOP_REFRESH_MILLIHERTZ 60000

/* What VK_KHR_display reports for a display with no stated size: 96 pixels to the inch. */
#define DESKTOP_MM_PER_PIXEL (25.4 / 96.0)

/* Outputs with identifiers below this are offered; display/0's drivers number theirs from 0. */
#define DESKTOP_MAX_OUTPUTS 16

/* One output, by its identifier, as last listed. Its VkDisplayKHR is the slot's address and its one
 * mode's VkDisplayModeKHR that of `mode`, so a handle stays valid while the output goes dark and
 * lights again, and plane n is output n's. */
struct wsi_desktop_output {
  bool lit;
  uint32_t width;
  uint32_t height;
  uint32_t refresh_millihertz;
  char connector[32];
  char mode;
};

struct wsi_display {
  struct wsi_interface base;
  const struct wsi_device *device;
  const VkAllocationCallbacks *alloc;

  /* The display's GPU, opened on first use, so a program that never asks about displays never
   * opens it, and its outputs, listed again each time a program asks for the displays. Guarded by
   * lock. */
  simple_mtx_t lock;
  bool looked;
  desktop_gpu *gpu;
  struct wsi_desktop_output outputs[DESKTOP_MAX_OUTPUTS];
};

static struct wsi_display *wsi_display_of(struct wsi_device *wsi_device) {
  return (struct wsi_display *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_DISPLAY];
}

static struct wsi_display *wsi_display_of_physical(VkPhysicalDevice physicalDevice) {
  VK_FROM_HANDLE(vk_physical_device, pdevice, physicalDevice);
  return wsi_display_of(pdevice->wsi_device);
}

/* Lists the outputs again, with lock held. */
static void wsi_display_list(struct wsi_display *wsi) {
  desktop_gpu_display_output listed[DESKTOP_MAX_OUTPUTS];
  uint32_t count = ARRAY_SIZE(listed);
  if (desktop_gpu_display_outputs(wsi->gpu, listed, &count))
    count = 0;
  count = MIN2(count, ARRAY_SIZE(listed));
  for (uint32_t i = 0; i < DESKTOP_MAX_OUTPUTS; i++)
    wsi->outputs[i].lit = false;
  for (uint32_t i = 0; i < count; i++) {
    if (listed[i].identifier >= DESKTOP_MAX_OUTPUTS)
      continue;
    struct wsi_desktop_output *output = &wsi->outputs[listed[i].identifier];
    output->lit = true;
    output->width = listed[i].width;
    output->height = listed[i].height;
    output->refresh_millihertz =
        listed[i].refresh_millihertz ? listed[i].refresh_millihertz : DESKTOP_REFRESH_MILLIHERTZ;
    memcpy(output->connector, listed[i].connector, sizeof(output->connector));
    output->connector[sizeof(output->connector) - 1] = 0;
  }
}

/* Whether there is a display to present to, opening its GPU the first time and, with `list`,
 * listing its outputs again. A device that cannot make an image in a layout it names, as Venus's on
 * a host whose driver lacks VK_EXT_image_drm_format_modifier, cannot share one with the display. */
static bool wsi_display_open(struct wsi_display *wsi, bool list) {
  if (!wsi->device->supports_modifiers)
    return false;

  simple_mtx_lock(&wsi->lock);
  if (!wsi->looked) {
    wsi->looked = true;
    list = true;
    /* Presenting imports each image through this GPU: the AMD driver's for RADV, the Intel
     * driver's for ANV, VirtioGpu's for Venus. An image drawn on another GPU fails to import, and
     * its swapchain with it. */
    desktop_gpu_capabilities capabilities;
    wsi->gpu = desktop_gpu_open_display();
    if (wsi->gpu && desktop_gpu_get_capabilities(wsi->gpu, &capabilities)) {
      desktop_gpu_close(wsi->gpu);
      wsi->gpu = NULL;
    }
  }
  if (wsi->gpu && list)
    wsi_display_list(wsi);
  bool present = wsi->gpu != NULL;
  simple_mtx_unlock(&wsi->lock);
  return present;
}

static bool wsi_display_present(struct wsi_display *wsi) { return wsi_display_open(wsi, false); }

/* The output a display handle names, or NULL. */
static struct wsi_desktop_output *wsi_output_of(struct wsi_display *wsi, VkDisplayKHR display) {
  uintptr_t at = (uintptr_t)display;
  uintptr_t first = (uintptr_t)&wsi->outputs[0];
  if ((at < first) || (at >= (uintptr_t)&wsi->outputs[DESKTOP_MAX_OUTPUTS]) ||
      ((at - first) % sizeof(wsi->outputs[0])))
    return NULL;
  return (struct wsi_desktop_output *)at;
}

/* The output a mode handle names, or NULL. */
static struct wsi_desktop_output *wsi_output_of_mode(struct wsi_display *wsi,
                                                     VkDisplayModeKHR mode) {
  for (uint32_t i = 0; i < DESKTOP_MAX_OUTPUTS; i++) {
    if ((VkDisplayModeKHR)(uintptr_t)&wsi->outputs[i].mode == mode)
      return &wsi->outputs[i];
  }
  return NULL;
}

static uint32_t wsi_output_identifier(struct wsi_display *wsi,
                                      const struct wsi_desktop_output *output) {
  return (uint32_t)(output - wsi->outputs);
}

static VkDisplayKHR wsi_display_handle(struct wsi_desktop_output *output) {
  return (VkDisplayKHR)(uintptr_t)output;
}

static VkDisplayModeKHR wsi_mode_handle(struct wsi_desktop_output *output) {
  return (VkDisplayModeKHR)(uintptr_t)&output->mode;
}

static void wsi_fill_display(struct wsi_desktop_output *output,
                             VkDisplayPropertiesKHR *properties) {
  properties->display = wsi_display_handle(output);
  properties->displayName = output->connector;
  properties->physicalResolution = (VkExtent2D){output->width, output->height};
  properties->physicalDimensions = (VkExtent2D){
      (uint32_t)(output->width * DESKTOP_MM_PER_PIXEL + 0.5),
      (uint32_t)(output->height * DESKTOP_MM_PER_PIXEL + 0.5),
  };
  properties->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  properties->planeReorderPossible = VK_FALSE;
  properties->persistentContent = VK_FALSE;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_GetPhysicalDeviceDisplayProperties2KHR(
    VkPhysicalDevice physicalDevice, uint32_t *pPropertyCount,
    VkDisplayProperties2KHR *pProperties) {
  struct wsi_display *wsi = wsi_display_of_physical(physicalDevice);
  VK_OUTARRAY_MAKE_TYPED(VkDisplayProperties2KHR, out, pProperties, pPropertyCount);
  if (wsi_display_open(wsi, true)) {
    for (uint32_t i = 0; i < DESKTOP_MAX_OUTPUTS; i++) {
      if (!wsi->outputs[i].lit)
        continue;
      vk_outarray_append_typed(VkDisplayProperties2KHR, &out, properties) {
        wsi_fill_display(&wsi->outputs[i], &properties->displayProperties);
      }
    }
  }
  return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL
wsi_GetPhysicalDeviceDisplayPropertiesKHR(VkPhysicalDevice physicalDevice, uint32_t *pPropertyCount,
                                          VkDisplayPropertiesKHR *pProperties) {
  struct wsi_display *wsi = wsi_display_of_physical(physicalDevice);
  VK_OUTARRAY_MAKE_TYPED(VkDisplayPropertiesKHR, out, pProperties, pPropertyCount);
  if (wsi_display_open(wsi, true)) {
    for (uint32_t i = 0; i < DESKTOP_MAX_OUTPUTS; i++) {
      if (!wsi->outputs[i].lit)
        continue;
      vk_outarray_append_typed(VkDisplayPropertiesKHR, &out, properties) {
        wsi_fill_display(&wsi->outputs[i], properties);
      }
    }
  }
  return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_GetPhysicalDeviceDisplayPlaneProperties2KHR(
    VkPhysicalDevice physicalDevice, uint32_t *pPropertyCount,
    VkDisplayPlaneProperties2KHR *pProperties) {
  struct wsi_display *wsi = wsi_display_of_physical(physicalDevice);
  VK_OUTARRAY_MAKE_TYPED(VkDisplayPlaneProperties2KHR, out, pProperties, pPropertyCount);
  if (!wsi_display_present(wsi))
    return vk_outarray_status(&out);

  simple_mtx_lock(&wsi->lock);
  for (uint32_t i = 0; i < DESKTOP_MAX_OUTPUTS; i++) {
    vk_outarray_append_typed(VkDisplayPlaneProperties2KHR, &out, properties) {
      properties->displayPlaneProperties.currentDisplay =
          wsi->outputs[i].lit ? wsi_display_handle(&wsi->outputs[i]) : VK_NULL_HANDLE;
      properties->displayPlaneProperties.currentStackIndex = 0;
    }
  }
  simple_mtx_unlock(&wsi->lock);
  return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_GetPhysicalDeviceDisplayPlanePropertiesKHR(
    VkPhysicalDevice physicalDevice, uint32_t *pPropertyCount,
    VkDisplayPlanePropertiesKHR *pProperties) {
  struct wsi_display *wsi = wsi_display_of_physical(physicalDevice);
  VK_OUTARRAY_MAKE_TYPED(VkDisplayPlanePropertiesKHR, out, pProperties, pPropertyCount);
  if (!wsi_display_present(wsi))
    return vk_outarray_status(&out);

  simple_mtx_lock(&wsi->lock);
  for (uint32_t i = 0; i < DESKTOP_MAX_OUTPUTS; i++) {
    vk_outarray_append_typed(VkDisplayPlanePropertiesKHR, &out, properties) {
      properties->currentDisplay =
          wsi->outputs[i].lit ? wsi_display_handle(&wsi->outputs[i]) : VK_NULL_HANDLE;
      properties->currentStackIndex = 0;
    }
  }
  simple_mtx_unlock(&wsi->lock);
  return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL
wsi_GetDisplayPlaneSupportedDisplaysKHR(VkPhysicalDevice physicalDevice, uint32_t planeIndex,
                                        uint32_t *pDisplayCount, VkDisplayKHR *pDisplays) {
  struct wsi_display *wsi = wsi_display_of_physical(physicalDevice);
  VK_OUTARRAY_MAKE_TYPED(VkDisplayKHR, out, pDisplays, pDisplayCount);
  if ((planeIndex < DESKTOP_MAX_OUTPUTS) && wsi_display_present(wsi)) {
    vk_outarray_append_typed(VkDisplayKHR, &out, display) {
      *display = wsi_display_handle(&wsi->outputs[planeIndex]);
    }
  }
  return vk_outarray_status(&out);
}

static void wsi_fill_mode(struct wsi_desktop_output *output,
                          VkDisplayModePropertiesKHR *properties) {
  properties->displayMode = wsi_mode_handle(output);
  properties->parameters.visibleRegion = (VkExtent2D){output->width, output->height};
  properties->parameters.refreshRate = output->refresh_millihertz;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_GetDisplayModeProperties2KHR(
    VkPhysicalDevice physicalDevice, VkDisplayKHR display, uint32_t *pPropertyCount,
    VkDisplayModeProperties2KHR *pProperties) {
  struct wsi_display *wsi = wsi_display_of_physical(physicalDevice);
  struct wsi_desktop_output *output = wsi_output_of(wsi, display);
  VK_OUTARRAY_MAKE_TYPED(VkDisplayModeProperties2KHR, out, pProperties, pPropertyCount);
  if (output && wsi_display_present(wsi) && output->lit) {
    vk_outarray_append_typed(VkDisplayModeProperties2KHR, &out, properties) {
      wsi_fill_mode(output, &properties->displayModeProperties);
    }
  }
  return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL
wsi_GetDisplayModePropertiesKHR(VkPhysicalDevice physicalDevice, VkDisplayKHR display,
                                uint32_t *pPropertyCount, VkDisplayModePropertiesKHR *pProperties) {
  struct wsi_display *wsi = wsi_display_of_physical(physicalDevice);
  struct wsi_desktop_output *output = wsi_output_of(wsi, display);
  VK_OUTARRAY_MAKE_TYPED(VkDisplayModePropertiesKHR, out, pProperties, pPropertyCount);
  if (output && wsi_display_present(wsi) && output->lit) {
    vk_outarray_append_typed(VkDisplayModePropertiesKHR, &out, properties) {
      wsi_fill_mode(output, properties);
    }
  }
  return vk_outarray_status(&out);
}

/* Each output has only the mode it is lit at; the compositor lights them, and nothing here can
 * change it. */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_CreateDisplayModeKHR(VkPhysicalDevice physicalDevice, VkDisplayKHR display,
                         const VkDisplayModeCreateInfoKHR *pCreateInfo,
                         const VkAllocationCallbacks *pAllocator, VkDisplayModeKHR *pMode) {
  return VK_ERROR_INITIALIZATION_FAILED;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_GetDisplayPlaneCapabilitiesKHR(
    VkPhysicalDevice physicalDevice, VkDisplayModeKHR mode, uint32_t planeIndex,
    VkDisplayPlaneCapabilitiesKHR *pCapabilities) {
  struct wsi_display *wsi = wsi_display_of_physical(physicalDevice);
  struct wsi_desktop_output *output = wsi_output_of_mode(wsi, mode);
  if (!output)
    return VK_ERROR_INITIALIZATION_FAILED;
  VkExtent2D extent = {output->width, output->height};

  /* The plane covers the whole display, unscaled and opaque. */
  *pCapabilities = (VkDisplayPlaneCapabilitiesKHR){
      .supportedAlpha = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
      .minSrcExtent = extent,
      .maxSrcExtent = extent,
      .minDstExtent = extent,
      .maxDstExtent = extent,
  };
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_GetDisplayPlaneCapabilities2KHR(
    VkPhysicalDevice physicalDevice, const VkDisplayPlaneInfo2KHR *pDisplayPlaneInfo,
    VkDisplayPlaneCapabilities2KHR *pCapabilities) {
  VkResult result = wsi_GetDisplayPlaneCapabilitiesKHR(physicalDevice, pDisplayPlaneInfo->mode,
                                                       pDisplayPlaneInfo->planeIndex,
                                                       &pCapabilities->capabilities);
  vk_foreach_struct(sType, ext, pCapabilities->pNext) {
    if (sType == VK_STRUCTURE_TYPE_SURFACE_PROTECTED_CAPABILITIES_KHR)
      ((VkSurfaceProtectedCapabilitiesKHR *)ext)->supportsProtected = VK_FALSE;
  }
  return result;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_CreateDisplayPlaneSurfaceKHR(
    VkInstance _instance, const VkDisplaySurfaceCreateInfoKHR *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkSurfaceKHR *pSurface) {
  VK_FROM_HANDLE(vk_instance, instance, _instance);
  VkIcdSurfaceDisplay *surface = vk_zalloc2(&instance->alloc, pAllocator, sizeof(*surface), 8,
                                            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
  if (!surface)
    return VK_ERROR_OUT_OF_HOST_MEMORY;

  surface->base.platform = VK_ICD_WSI_PLATFORM_DISPLAY;
  surface->displayMode = pCreateInfo->displayMode;
  surface->planeIndex = pCreateInfo->planeIndex;
  surface->planeStackIndex = pCreateInfo->planeStackIndex;
  surface->transform = pCreateInfo->transform;
  surface->globalAlpha = pCreateInfo->globalAlpha;
  surface->alphaMode = pCreateInfo->alphaMode;
  surface->imageExtent = pCreateInfo->imageExtent;
  *pSurface = VkIcdSurfaceBase_to_handle(&surface->base);
  return VK_SUCCESS;
}

/* The output a display surface was made for, or NULL. */
static struct wsi_desktop_output *wsi_output_of_surface(struct wsi_display *wsi,
                                                        VkIcdSurfaceBase *surface) {
  return wsi_output_of_mode(wsi, ((VkIcdSurfaceDisplay *)surface)->displayMode);
}

static VkResult wsi_display_surface_get_support(VkIcdSurfaceBase *surface,
                                                struct wsi_device *wsi_device,
                                                uint32_t queueFamilyIndex, VkBool32 *pSupported) {
  struct wsi_display *wsi = wsi_display_of(wsi_device);
  *pSupported = wsi_display_present(wsi) && wsi_output_of_surface(wsi, surface);
  return VK_SUCCESS;
}

static VkResult wsi_display_surface_get_capabilities2(VkIcdSurfaceBase *surface,
                                                      struct wsi_device *wsi_device,
                                                      const void *info_next,
                                                      VkSurfaceCapabilities2KHR *caps) {
  struct wsi_display *wsi = wsi_display_of(wsi_device);
  struct wsi_desktop_output *output = wsi_output_of_surface(wsi, surface);
  if (!wsi_display_present(wsi) || !output || !output->lit)
    return VK_ERROR_SURFACE_LOST_KHR;

  /* Images are the output's size. Three at least: one shown, one queued behind it, and one being
   * drawn, so a program drawing flat out presents without waiting and acquires only when it is two
   * frames ahead of the screen. */
  VkSurfaceCapabilitiesKHR *capabilities = &caps->surfaceCapabilities;
  VkExtent2D extent = {output->width, output->height};
  capabilities->minImageCount = 3;
  capabilities->maxImageCount = 0;
  capabilities->currentExtent = extent;
  capabilities->minImageExtent = extent;
  capabilities->maxImageExtent = extent;
  capabilities->maxImageArrayLayers = 1;
  capabilities->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  capabilities->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  capabilities->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;

  VkImageUsageFlags usage = wsi_caps_get_image_usage();
  VkImageUsageFlags2CreateInfoKHR *usage2 =
      vk_find_struct(caps->pNext, IMAGE_USAGE_FLAGS_2_CREATE_INFO_KHR);
  if (usage2)
    usage2->usage = usage;
  else
    capabilities->supportedUsageFlags = usage;

  vk_foreach_struct(sType, ext, caps->pNext) {
    switch (sType) {
    case VK_STRUCTURE_TYPE_SURFACE_PROTECTED_CAPABILITIES_KHR:
      ((VkSurfaceProtectedCapabilitiesKHR *)ext)->supportsProtected = VK_FALSE;
      break;
    case VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR: {
      VkSurfacePresentScalingCapabilitiesKHR *scaling = (void *)ext;
      scaling->supportedPresentScaling = 0;
      scaling->supportedPresentGravityX = 0;
      scaling->supportedPresentGravityY = 0;
      scaling->minScaledImageExtent = extent;
      scaling->maxScaledImageExtent = extent;
      break;
    }
    case VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR: {
      VkSurfacePresentModeCompatibilityKHR *compatible = (void *)ext;
      if (compatible->pPresentModes && compatible->presentModeCount)
        compatible->pPresentModes[0] = VK_PRESENT_MODE_FIFO_KHR;
      compatible->presentModeCount = 1;
      break;
    }
    default:
      break;
    }
  }
  return VK_SUCCESS;
}

/* The display engine's 32-bit formats, blue in the lowest bits: eight bits a channel, or ten for a
 * composition wider than sRGB (services/color-proposal.md). */
static const VkFormat surface_formats[] = {
    VK_FORMAT_B8G8R8A8_SRGB,
    VK_FORMAT_B8G8R8A8_UNORM,
    VK_FORMAT_A2R10G10B10_UNORM_PACK32,
};

static VkResult wsi_display_surface_get_formats(VkIcdSurfaceBase *surface,
                                                struct wsi_device *wsi_device,
                                                uint32_t *pSurfaceFormatCount,
                                                VkSurfaceFormatKHR *pSurfaceFormats) {
  VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormatKHR, out, pSurfaceFormats, pSurfaceFormatCount);
  for (unsigned i = 0; i < ARRAY_SIZE(surface_formats); i++) {
    vk_outarray_append_typed(VkSurfaceFormatKHR, &out, format) {
      format->format = surface_formats[i];
      format->colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    }
  }
  return vk_outarray_status(&out);
}

static VkResult wsi_display_surface_get_formats2(VkIcdSurfaceBase *surface,
                                                 struct wsi_device *wsi_device,
                                                 const void *info_next,
                                                 uint32_t *pSurfaceFormatCount,
                                                 VkSurfaceFormat2KHR *pSurfaceFormats) {
  VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormat2KHR, out, pSurfaceFormats, pSurfaceFormatCount);
  for (unsigned i = 0; i < ARRAY_SIZE(surface_formats); i++) {
    vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, format) {
      format->surfaceFormat.format = surface_formats[i];
      format->surfaceFormat.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    }
  }
  return vk_outarray_status(&out);
}

static VkResult wsi_display_surface_get_present_modes(VkIcdSurfaceBase *surface,
                                                      struct wsi_device *wsi_device,
                                                      uint32_t *pPresentModeCount,
                                                      VkPresentModeKHR *pPresentModes) {
  VK_OUTARRAY_MAKE_TYPED(VkPresentModeKHR, out, pPresentModes, pPresentModeCount);
  vk_outarray_append_typed(VkPresentModeKHR, &out, mode) { *mode = VK_PRESENT_MODE_FIFO_KHR; }
  return vk_outarray_status(&out);
}

static VkResult wsi_display_surface_get_present_rectangles(VkIcdSurfaceBase *surface,
                                                           struct wsi_device *wsi_device,
                                                           uint32_t *pRectCount, VkRect2D *pRects) {
  struct wsi_display *wsi = wsi_display_of(wsi_device);
  struct wsi_desktop_output *output = wsi_output_of_surface(wsi, surface);
  VK_OUTARRAY_MAKE_TYPED(VkRect2D, out, pRects, pRectCount);
  if (output) {
    vk_outarray_append_typed(VkRect2D, &out, rect) {
      *rect = (VkRect2D){.offset = {0, 0}, .extent = {output->width, output->height}};
    }
  }
  return vk_outarray_status(&out);
}

struct wsi_desktop_image {
  struct wsi_image base;
  /* The image's memory, imported through the display's GPU. */
  desktop_gpu_resource *resource;
  /* Held by the application between acquire and present. */
  bool acquired;
  /* Presented and not yet on the screen. */
  bool queued;
};

/* One present waiting for the present thread. */
struct wsi_desktop_present {
  uint32_t image;
  uint64_t id;
};

struct wsi_desktop_swapchain {
  struct wsi_swapchain base;
  struct wsi_display *wsi;

  /* The output it presents on, and its size, which the output had when the swapchain was made, and
   * its images' format as <gpu/native.h> numbers it. */
  uint32_t output;
  uint32_t width;
  uint32_t height;
  uint32_t format;

  /* Everything below is guarded by lock, and changed is broadcast whenever an image comes free, a
   * present reaches the screen, a present is queued, or the thread is to stop. */
  mtx_t lock;
  struct u_cnd_monotonic changed;
  thrd_t thread;
  bool started;
  bool stopping;

  /* The image on the screen, or -1 before the first present. */
  int shown;
  /* The highest present ID on the screen. */
  uint64_t displayed;
  /* VK_SUCCESS, or why the present thread could not show an image, which later calls return. */
  VkResult status;

  /* Queued presents, oldest at head, in a ring of image_count entries: an image is queued at most
   * once. */
  uint32_t head;
  uint32_t count;
  struct wsi_desktop_present *queue;

  struct wsi_desktop_image images[0];
};

static struct wsi_image *wsi_desktop_get_wsi_image(struct wsi_swapchain *drv_chain,
                                                   uint32_t image_index) {
  struct wsi_desktop_swapchain *chain = (struct wsi_desktop_swapchain *)drv_chain;
  return &chain->images[image_index].base;
}

/* An absolute CLOCK_MONOTONIC deadline `timeout` nanoseconds from now, or none for UINT64_MAX. */
static bool wsi_desktop_deadline(uint64_t timeout, struct timespec *deadline) {
  if (timeout == UINT64_MAX)
    return false;
  uint64_t at = os_time_get_absolute_timeout(timeout);
  deadline->tv_sec = (time_t)(at / 1000000000ull);
  deadline->tv_nsec = (long)(at % 1000000000ull);
  return true;
}

/* Waits on changed, with lock held, until the deadline if there is one. False on timeout. */
static bool wsi_desktop_wait(struct wsi_desktop_swapchain *chain, bool bounded,
                             const struct timespec *deadline) {
  if (!bounded)
    return u_cnd_monotonic_wait(&chain->changed, &chain->lock) == thrd_success;
  return u_cnd_monotonic_timedwait(&chain->changed, &chain->lock, deadline) == thrd_success;
}

/* Any image the application does not hold, the present thread has not been given, and the
 * display is not showing. Waits for one up to the timeout, since the display frees one each time
 * a present reaches the screen. */
static VkResult wsi_desktop_acquire_next_image(struct wsi_swapchain *drv_chain,
                                               const VkAcquireNextImageInfoKHR *info,
                                               uint32_t *image_index) {
  struct wsi_desktop_swapchain *chain = (struct wsi_desktop_swapchain *)drv_chain;
  struct timespec deadline;
  bool bounded = wsi_desktop_deadline(info->timeout, &deadline);

  mtx_lock(&chain->lock);
  for (;;) {
    if (chain->status != VK_SUCCESS) {
      VkResult status = chain->status;
      mtx_unlock(&chain->lock);
      return status;
    }
    for (uint32_t i = 0; i < chain->base.image_count; i++) {
      struct wsi_desktop_image *image = &chain->images[i];
      if (!image->acquired && !image->queued && ((int)i != chain->shown)) {
        image->acquired = true;
        *image_index = i;
        mtx_unlock(&chain->lock);
        return VK_SUCCESS;
      }
    }
    if (!info->timeout) {
      mtx_unlock(&chain->lock);
      return VK_NOT_READY;
    }
    if (!wsi_desktop_wait(chain, bounded, &deadline)) {
      mtx_unlock(&chain->lock);
      return VK_TIMEOUT;
    }
  }
}

static VkResult wsi_desktop_release_images(struct wsi_swapchain *drv_chain, uint32_t count,
                                           const uint32_t *indices) {
  struct wsi_desktop_swapchain *chain = (struct wsi_desktop_swapchain *)drv_chain;
  mtx_lock(&chain->lock);
  for (uint32_t i = 0; i < count; i++)
    chain->images[indices[i]].acquired = false;
  u_cnd_monotonic_broadcast(&chain->changed);
  mtx_unlock(&chain->lock);
  return VK_SUCCESS;
}

/* wsi_common_queue_present has submitted work that waits for the frame's rendering and signals
 * fences[image_index]. This hands the image to the present thread and returns. */
static VkResult wsi_desktop_queue_present(struct wsi_swapchain *drv_chain, uint32_t image_index,
                                          uint64_t present_id, const VkPresentRegionKHR *damage) {
  struct wsi_desktop_swapchain *chain = (struct wsi_desktop_swapchain *)drv_chain;
  mtx_lock(&chain->lock);
  VkResult status = chain->status;
  struct wsi_desktop_image *image = &chain->images[image_index];
  image->acquired = false;
  if (status == VK_SUCCESS) {
    image->queued = true;
    chain->queue[(chain->head + chain->count) % chain->base.image_count] =
        (struct wsi_desktop_present){.image = image_index, .id = present_id};
    chain->count++;
  }
  u_cnd_monotonic_broadcast(&chain->changed);
  mtx_unlock(&chain->lock);
  return status;
}

/* Shows queued images in order, each once its rendering has finished, and returns once each is on
 * the screen. Stops at the first failure, which every later call then reports. */
static int wsi_desktop_present_thread(void *argument) {
  struct wsi_desktop_swapchain *chain = argument;
  mtx_lock(&chain->lock);
  for (;;) {
    while (!chain->count && !chain->stopping)
      u_cnd_monotonic_wait(&chain->changed, &chain->lock);
    if (!chain->count)
      break;
    struct wsi_desktop_present present = chain->queue[chain->head];
    struct wsi_desktop_image *image = &chain->images[present.image];
    mtx_unlock(&chain->lock);

    VkResult result = chain->base.wsi->WaitForFences(
        chain->base.device, 1, &chain->base.fences[present.image], VK_TRUE, UINT64_MAX);
    if (result == VK_SUCCESS) {
      desktop_gpu_presentation presentation = {
          .width = chain->width,
          .height = chain->height,
          .format = chain->format,
          .stride = image->base.row_pitches[0],
          .offset = (uint32_t)image->base.offsets[0],
          .flags = DESKTOP_GPU_PRESENT_WAIT,
          .modifier = image->base.drm_modifier,
          .output = chain->output,
          /* A layout with compression metadata the display reads has it as its second plane. */
          .meta_offset = image->base.num_planes > 1 ? image->base.offsets[1] : 0,
          .meta_pitch = image->base.num_planes > 1 ? image->base.row_pitches[1] : 0,
      };
      uint32_t timeline = 0;
      uint64_t completion = 0;
      if (desktop_gpu_resource_present(image->resource, &presentation, &timeline, &completion))
        result = VK_ERROR_SURFACE_LOST_KHR;
    }

    mtx_lock(&chain->lock);
    chain->head = (chain->head + 1) % chain->base.image_count;
    chain->count--;
    image->queued = false;
    if (result == VK_SUCCESS) {
      chain->shown = (int)present.image;
      if (present.id > chain->displayed)
        chain->displayed = present.id;
    } else if (chain->status == VK_SUCCESS) {
      chain->status = result;
    }
    u_cnd_monotonic_broadcast(&chain->changed);
  }
  mtx_unlock(&chain->lock);
  return 0;
}

/* Waits for the present with this ID to reach the screen, rather than for its rendering. */
static VkResult wsi_desktop_wait_for_present(struct wsi_swapchain *drv_chain, uint64_t waitValue,
                                             uint64_t timeout) {
  struct wsi_desktop_swapchain *chain = (struct wsi_desktop_swapchain *)drv_chain;
  struct timespec deadline;
  bool bounded = wsi_desktop_deadline(timeout, &deadline);
  VkResult result = VK_SUCCESS;

  mtx_lock(&chain->lock);
  while ((chain->displayed < waitValue) && (chain->status == VK_SUCCESS)) {
    if (!timeout) {
      result = VK_TIMEOUT;
      break;
    }
    if (!wsi_desktop_wait(chain, bounded, &deadline)) {
      result = VK_TIMEOUT;
      break;
    }
  }
  if ((result == VK_SUCCESS) && (chain->displayed < waitValue))
    result = chain->status;
  mtx_unlock(&chain->lock);
  return result;
}

/* Stops the present thread once it has shown everything queued. */
static void wsi_desktop_stop(struct wsi_desktop_swapchain *chain) {
  if (!chain->started)
    return;
  mtx_lock(&chain->lock);
  chain->stopping = true;
  u_cnd_monotonic_broadcast(&chain->changed);
  mtx_unlock(&chain->lock);
  thrd_join(chain->thread, NULL);
  chain->started = false;
}

static VkResult wsi_desktop_swapchain_destroy(struct wsi_swapchain *drv_chain,
                                              const VkAllocationCallbacks *pAllocator) {
  struct wsi_desktop_swapchain *chain = (struct wsi_desktop_swapchain *)drv_chain;
  wsi_desktop_stop(chain);
  for (uint32_t i = 0; i < chain->base.image_count; i++) {
    /* The import's channel goes; the driver keeps the memory for as long as the display may
     * still read it. */
    desktop_gpu_resource_destroy(chain->images[i].resource);
    if (chain->images[i].base.image != VK_NULL_HANDLE)
      wsi_destroy_image(&chain->base, &chain->images[i].base);
  }
  wsi_swapchain_finish(&chain->base);
  u_cnd_monotonic_destroy(&chain->changed);
  mtx_destroy(&chain->lock);
  vk_free(pAllocator, chain->queue);
  vk_free(pAllocator, chain);
  return VK_SUCCESS;
}

static VkResult wsi_desktop_image_init(struct wsi_desktop_swapchain *chain,
                                       struct wsi_desktop_image *image) {
  VkResult result = wsi_create_image(&chain->base, &chain->base.image_info, &image->base);
  if (result != VK_SUCCESS)
    return result;

  /* In a layout the swapchain offered, which the display engine can scan out: the pixels, and in a
   * compressed one the metadata after them in the same memory, which each present names. */
  if (!image->base.num_planes || (image->base.dma_buf_fd < 0)) {
    wsi_destroy_image(&chain->base, &image->base);
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  image->resource = desktop_gpu_resource_import(chain->wsi->gpu, image->base.dma_buf_fd);
  if (!image->resource) {
    wsi_destroy_image(&chain->base, &image->base);
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  image->acquired = false;
  return VK_SUCCESS;
}

static VkResult wsi_display_surface_create_swapchain(VkIcdSurfaceBase *icd_surface, VkDevice device,
                                                     struct wsi_device *wsi_device,
                                                     const VkSwapchainCreateInfoKHR *pCreateInfo,
                                                     const VkAllocationCallbacks *pAllocator,
                                                     struct wsi_swapchain **swapchain_out) {
  struct wsi_display *wsi = wsi_display_of(wsi_device);
  if (!wsi_display_open(wsi, true))
    return VK_ERROR_SURFACE_LOST_KHR;
  simple_mtx_lock(&wsi->lock);
  struct wsi_desktop_output *output = wsi_output_of_surface(wsi, icd_surface);
  bool lit = output && output->lit;
  uint32_t identifier = output ? wsi_output_identifier(wsi, output) : 0;
  uint32_t width = lit ? output->width : 0;
  uint32_t height = lit ? output->height : 0;
  simple_mtx_unlock(&wsi->lock);
  if (!lit)
    return VK_ERROR_SURFACE_LOST_KHR;
  if ((pCreateInfo->imageExtent.width != width) || (pCreateInfo->imageExtent.height != height))
    return VK_ERROR_INITIALIZATION_FAILED;

  /* At least the three the surface reports as its minimum, even for an application asking for
   * fewer, which Vulkan does not allow: with two, an acquire waits for every present to reach the
   * screen. */
  uint32_t count = MAX2(pCreateInfo->minImageCount, 3);
  struct wsi_desktop_swapchain *chain =
      vk_zalloc(pAllocator, sizeof(*chain) + count * sizeof(chain->images[0]), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
  if (!chain)
    return VK_ERROR_OUT_OF_HOST_MEMORY;

  /* The display's layouts, which render faster, then linear, which every display takes.
   * wsi_configure_native_image copies the list. */
  desktop_gpu_capabilities capabilities = {0};
  desktop_gpu_get_capabilities(wsi->gpu, &capabilities);
  uint64_t offered[8];
  uint32_t modifier_count = 0;
  for (size_t i = 0;
       (i < capabilities.present_modifier_count) && (modifier_count < ARRAY_SIZE(offered) - 1); i++)
    offered[modifier_count++] = capabilities.present_modifiers[i];
  offered[modifier_count++] = DRM_FORMAT_MOD_LINEAR;
  const uint64_t *modifiers = offered;
  struct wsi_drm_image_params params = {
      .base.image_type = WSI_IMAGE_TYPE_DRM,
      .same_gpu = true,
      .num_modifier_lists = 1,
      .num_modifiers = &modifier_count,
      .modifiers = &modifiers,
  };
  VkResult result =
      wsi_swapchain_init(wsi_device, &chain->base, device, pCreateInfo, &params.base, pAllocator);
  if (result != VK_SUCCESS) {
    vk_free(pAllocator, chain);
    return result;
  }

  chain->base.destroy = wsi_desktop_swapchain_destroy;
  chain->base.get_wsi_image = wsi_desktop_get_wsi_image;
  chain->base.acquire_next_image = wsi_desktop_acquire_next_image;
  chain->base.release_images = wsi_desktop_release_images;
  chain->base.queue_present = wsi_desktop_queue_present;
  chain->base.wait_for_present = wsi_desktop_wait_for_present;
  chain->base.present_mode = VK_PRESENT_MODE_FIFO_KHR;
  chain->base.image_count = count;
  chain->wsi = wsi;
  chain->output = identifier;
  chain->width = width;
  chain->height = height;
  chain->format = pCreateInfo->imageFormat == VK_FORMAT_A2R10G10B10_UNORM_PACK32
                      ? DESKTOP_GPU_FORMAT_A2R10G10B10
                      : DESKTOP_GPU_FORMAT_B8G8R8A8;
  chain->shown = -1;
  chain->status = VK_SUCCESS;
  mtx_init(&chain->lock, mtx_plain);
  u_cnd_monotonic_init(&chain->changed);
  chain->queue =
      vk_zalloc(pAllocator, count * sizeof(chain->queue[0]), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
  result = chain->queue ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;

  uint32_t made = 0;
  for (; (result == VK_SUCCESS) && (made < count); made++) {
    result = wsi_desktop_image_init(chain, &chain->images[made]);
    if (result != VK_SUCCESS)
      break;
  }
  if ((result == VK_SUCCESS) &&
      (thrd_create(&chain->thread, wsi_desktop_present_thread, chain) != thrd_success))
    result = VK_ERROR_INITIALIZATION_FAILED;

  if (result != VK_SUCCESS) {
    for (uint32_t j = 0; j < made; j++) {
      desktop_gpu_resource_destroy(chain->images[j].resource);
      wsi_destroy_image(&chain->base, &chain->images[j].base);
    }
    wsi_swapchain_finish(&chain->base);
    u_cnd_monotonic_destroy(&chain->changed);
    mtx_destroy(&chain->lock);
    vk_free(pAllocator, chain->queue);
    vk_free(pAllocator, chain);
    return result;
  }
  chain->started = true;

  *swapchain_out = &chain->base;
  return VK_SUCCESS;
}

VkResult wsi_display_init_wsi(struct wsi_device *wsi_device, const VkAllocationCallbacks *alloc,
                              int display_fd) {
  struct wsi_display *wsi = vk_zalloc(alloc, sizeof(*wsi), 8, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
  if (!wsi)
    return VK_ERROR_OUT_OF_HOST_MEMORY;

  wsi->device = wsi_device;
  wsi->alloc = alloc;
  simple_mtx_init(&wsi->lock, mtx_plain);
  wsi->base.get_support = wsi_display_surface_get_support;
  wsi->base.get_capabilities2 = wsi_display_surface_get_capabilities2;
  wsi->base.get_formats = wsi_display_surface_get_formats;
  wsi->base.get_formats2 = wsi_display_surface_get_formats2;
  wsi->base.get_present_modes = wsi_display_surface_get_present_modes;
  wsi->base.get_present_rectangles = wsi_display_surface_get_present_rectangles;
  wsi->base.create_swapchain = wsi_display_surface_create_swapchain;
  wsi_device->wsi[VK_ICD_WSI_PLATFORM_DISPLAY] = &wsi->base;
  return VK_SUCCESS;
}

void wsi_display_finish_wsi(struct wsi_device *wsi_device, const VkAllocationCallbacks *alloc) {
  struct wsi_display *wsi = wsi_display_of(wsi_device);
  if (!wsi)
    return;
  desktop_gpu_close(wsi->gpu);
  simple_mtx_destroy(&wsi->lock);
  vk_free(alloc, wsi);
}

/* No DRM syncobjs back the display here. */
void wsi_display_setup_syncobj_fd(struct wsi_device *wsi_device, int fd) {}

/* VK_EXT_display_control's events and power control, and VK_EXT_acquire_drm_display, need a display
 * driver this does not have. */
VkResult wsi_register_device_event(VkDevice device, struct wsi_device *wsi_device,
                                   const VkDeviceEventInfoEXT *device_event_info,
                                   const VkAllocationCallbacks *allocator, struct vk_sync **sync,
                                   int sync_fd) {
  return VK_ERROR_FEATURE_NOT_PRESENT;
}

VkResult wsi_register_display_event(VkDevice device, struct wsi_device *wsi_device,
                                    VkDisplayKHR display,
                                    const VkDisplayEventInfoEXT *display_event_info,
                                    const VkAllocationCallbacks *allocator, struct vk_sync **sync,
                                    int sync_fd) {
  return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_ReleaseDisplayEXT(VkPhysicalDevice physicalDevice,
                                                     VkDisplayKHR display) {
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_DisplayPowerControlEXT(
    VkDevice _device, VkDisplayKHR display, const VkDisplayPowerInfoEXT *pDisplayPowerInfo) {
  return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL
wsi_RegisterDeviceEventEXT(VkDevice _device, const VkDeviceEventInfoEXT *device_event_info,
                           const VkAllocationCallbacks *allocator, VkFence *_fence) {
  return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_RegisterDisplayEventEXT(
    VkDevice _device, VkDisplayKHR display, const VkDisplayEventInfoEXT *display_event_info,
    const VkAllocationCallbacks *allocator, VkFence *_fence) {
  return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_GetSwapchainCounterEXT(VkDevice _device,
                                                          VkSwapchainKHR _swapchain,
                                                          VkSurfaceCounterFlagBitsEXT counter,
                                                          uint64_t *pCounterValue) {
  return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_AcquireDrmDisplayEXT(VkPhysicalDevice physicalDevice,
                                                        int32_t drmFd, VkDisplayKHR display) {
  return VK_ERROR_INITIALIZATION_FAILED;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_GetDrmDisplayEXT(VkPhysicalDevice physicalDevice, int32_t drmFd,
                                                    uint32_t connectorId, VkDisplayKHR *pDisplay) {
  *pDisplay = VK_NULL_HANDLE;
  return VK_ERROR_INITIALIZATION_FAILED;
}
