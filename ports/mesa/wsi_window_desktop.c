/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* VK_DESKTOP_window_surface: presenting into a DesktopOS window. See ports/mesa/README.md,
 * Windows, and services/windows.md, Buffers drawn on a GPU.
 *
 * A surface has its own connection to the window, made through the channel the application gave.
 * Each swapchain makes another through the surface's, so the buffers it attaches go with it.
 * Swapchain images are allocated as the display backend's are, through Mesa's DRM image path with
 * the layouts the GPU can scan out and then DRM_FORMAT_MOD_LINEAR, exported as the descriptor
 * DesktopOS gives in place of a dma-buf, and attached to the window as its buffers, which the
 * compositor samples in place.
 *
 * vkQueuePresentKHR queues the image and returns. The swapchain's present thread takes queued
 * images in order, waits for each frame's rendering on the CPU, then commits the image and waits
 * for the compositor's answer, which comes once it has drawn the frame for the screen and says
 * which buffer that frame replaced and so may be drawn again. Presenting is FIFO, paced by the
 * compositor. A commit refused because the window's configuration changed since the swapchain was
 * made puts the swapchain out of date.
 *
 * VK_EXT_present_timing: the refresh rates are the window's configuration's, a present's time is
 * its commit's target, which the compositor holds it for, and when a present reached the screen
 * comes with the answer to the commit after it (services/windows.md, Showing a frame at a time).
 * Times are CLOCK_MONOTONIC's, the compositor's clock. */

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
#include "wsi_common_entrypoints.h"
#include "wsi_common_private.h"

#include "drm-uapi/drm_fourcc.h"

#include <gpu/native.h>
#include <vulkan/vk_icd_desktop.h>
#include <window/surface.h>

/* What vkCreateWindowSurfaceDESKTOP makes: the loader's surface fields, then this driver's own
 * connection to the window. */
struct wsi_window_surface {
  VkIcdSurfaceWindowDESKTOP base;
  desktop_window_surface *connection;
};

struct wsi_window {
  struct wsi_interface base;

  /* The protocol the driver's GPU speaks, which shares memory with the compositor as a window's
   * buffers need: amdgpu's native protocol for RADV and the xe native context for ANV. Zero for
   * Venus, whose memory the compositor cannot sample, so it has no window surfaces. */
  uint32_t protocol;

  /* The GPU, opened on first use to learn the layouts it can scan out. Guarded by lock. */
  simple_mtx_t lock;
  bool looked;
  desktop_gpu *gpu;
};

static struct wsi_window *wsi_window_of(struct wsi_device *wsi_device) {
  return (struct wsi_window *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_DESKTOP];
}

static desktop_gpu *wsi_window_gpu(struct wsi_window *wsi) {
  simple_mtx_lock(&wsi->lock);
  if (!wsi->looked) {
    wsi->looked = true;
    wsi->gpu = wsi->protocol ? desktop_gpu_open(wsi->protocol) : NULL;
  }
  desktop_gpu *gpu = wsi->gpu;
  simple_mtx_unlock(&wsi->lock);
  return gpu;
}

static struct wsi_window_surface *wsi_window_surface_of(VkIcdSurfaceBase *surface) {
  return (struct wsi_window_surface *)surface;
}

VKAPI_ATTR VkResult VKAPI_CALL wsi_CreateWindowSurfaceDESKTOP(
    VkInstance _instance, const VkWindowSurfaceCreateInfoDESKTOP *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkSurfaceKHR *pSurface) {
  VK_FROM_HANDLE(vk_instance, instance, _instance);
  struct wsi_window_surface *surface = vk_zalloc2(&instance->alloc, pAllocator, sizeof(*surface), 8,
                                                  VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
  if (!surface)
    return VK_ERROR_OUT_OF_HOST_MEMORY;

  surface->base.base.platform = VK_ICD_WSI_PLATFORM_DESKTOP;
  surface->base.window = pCreateInfo->window;
  surface->connection = desktop_window_surface_connect(pCreateInfo->window);
  if (!surface->connection) {
    vk_free2(&instance->alloc, pAllocator, surface);
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  *pSurface = VkIcdSurfaceBase_to_handle(&surface->base.base);
  return VK_SUCCESS;
}

/* Called by wsi_DestroySurfaceKHR for a window surface. */
void wsi_window_surface_destroy(VkIcdSurfaceBase *icd_surface, VkInstance _instance,
                                const VkAllocationCallbacks *pAllocator) {
  VK_FROM_HANDLE(vk_instance, instance, _instance);
  struct wsi_window_surface *surface = wsi_window_surface_of(icd_surface);
  desktop_window_surface_close(surface->connection);
  vk_free2(&instance->alloc, pAllocator, surface);
}

static VkResult wsi_window_surface_get_support(VkIcdSurfaceBase *surface,
                                               struct wsi_device *wsi_device,
                                               uint32_t queueFamilyIndex, VkBool32 *pSupported) {
  *pSupported = wsi_window_gpu(wsi_window_of(wsi_device)) != NULL;
  return VK_SUCCESS;
}

static VkResult wsi_window_surface_get_capabilities2(VkIcdSurfaceBase *icd_surface,
                                                     struct wsi_device *wsi_device,
                                                     const void *info_next,
                                                     VkSurfaceCapabilities2KHR *caps) {
  struct wsi_window_surface *surface = wsi_window_surface_of(icd_surface);
  desktop_window_configuration configuration;
  if (desktop_window_surface_configuration(surface->connection, &configuration))
    return VK_ERROR_SURFACE_LOST_KHR;

  /* Images are the window's size in pixels, which the compositor chooses, as X11's are. Three at
   * least: one shown, one waiting to be, and one being drawn. Four at most, so that a swapchain
   * replacing another stays within the buffers a window may have while the old one's last frame
   * is still shown. */
  VkSurfaceCapabilitiesKHR *capabilities = &caps->surfaceCapabilities;
  VkExtent2D extent = {configuration.width, configuration.height};
  capabilities->minImageCount = 3;
  capabilities->maxImageCount = 4;
  capabilities->currentExtent = extent;
  capabilities->minImageExtent = extent;
  capabilities->maxImageExtent = extent;
  capabilities->maxImageArrayLayers = 1;
  capabilities->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  capabilities->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  capabilities->supportedCompositeAlpha =
      VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR | VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;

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
    /* The time a commit's answer gives is the flip that showed it, the first pixel out. The common
     * code adds the queue's own stage, and withdraws all of it where the GPU cannot calibrate its
     * timestamps against CLOCK_MONOTONIC. */
    case VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT: {
      VkPresentTimingSurfaceCapabilitiesEXT *timing = (void *)ext;
      timing->presentTimingSupported = VK_TRUE;
      timing->presentAtAbsoluteTimeSupported = VK_TRUE;
      timing->presentAtRelativeTimeSupported = VK_TRUE;
      timing->presentStageQueries = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT;
      break;
    }
    default:
      break;
    }
  }
  return VK_SUCCESS;
}

/* A window buffer's 32-bit pixels, blue in the lowest bits, eight bits a component or ten
 * (services/compositor/window.capnp's PixelFormat). The compositor ignores alpha unless the
 * swapchain's composite alpha is premultiplied, which only eight bits take. */
static const VkFormat surface_formats[] = {
    VK_FORMAT_B8G8R8A8_SRGB,
    VK_FORMAT_B8G8R8A8_UNORM,
    VK_FORMAT_A2R10G10B10_UNORM_PACK32,
};

/* What a window's pixels may be (Window.setColor), sRGB first: with VK_EXT_swapchain_colorspace
 * enabled, the spaces the compositor converts from, and PASS_THROUGH_EXT for the space the window's
 * output composes in, which it shows without converting (services/color.md). Without the
 * extension, only sRGB, as Vulkan requires. The HDR ones are last, for ten bits alone, since eight
 * would band. */
static const VkColorSpaceKHR surface_color_spaces[] = {
    VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,    VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT,
    VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT, VK_COLOR_SPACE_BT709_NONLINEAR_EXT,
    VK_COLOR_SPACE_BT709_LINEAR_EXT,      VK_COLOR_SPACE_ADOBERGB_NONLINEAR_EXT,
    VK_COLOR_SPACE_PASS_THROUGH_EXT,      VK_COLOR_SPACE_HDR10_ST2084_EXT,
    VK_COLOR_SPACE_HDR10_HLG_EXT,
};
#define HDR_COLOR_SPACES 2

static unsigned wsi_window_color_space_count(struct wsi_device *wsi_device, VkFormat format) {
  VK_FROM_HANDLE(vk_physical_device, device, wsi_device->pdevice);
  if (!device->instance->enabled_extensions.EXT_swapchain_colorspace)
    return 1;
  return ARRAY_SIZE(surface_color_spaces) -
         (format == VK_FORMAT_A2R10G10B10_UNORM_PACK32 ? 0 : HDR_COLOR_SPACES);
}

/* Window.setColor for a swapchain's color space: BT.709's curve as skcms's parameters for the
 * BT709 ones, Adobe RGB's 563/256 gamma likewise, the window's output's own space for
 * PASS_THROUGH_EXT, and for the HDR10 ones the brightest the content holds, zero where the
 * application has not said, which the compositor tone maps from. */
static int wsi_window_set_color(desktop_window_surface *connection, VkColorSpaceKHR space,
                                float peak) {
  static const float bt709[7] = {1 / 0.45f, 1 / 1.099f, 0.099f / 1.099f, 1 / 4.5f, 0.081f, 0, 0};
  static const float adobe[7] = {563.0f / 256, 1, 0, 0, 0, 0, 0};
  const float luminances[2] = {0, peak};
  switch (space) {
  case VK_COLOR_SPACE_HDR10_ST2084_EXT:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_BT2020,
                                            DESKTOP_WINDOW_TRANSFER_PQ, luminances);
  case VK_COLOR_SPACE_HDR10_HLG_EXT:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_BT2020,
                                            DESKTOP_WINDOW_TRANSFER_HLG, luminances);
  case VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_DISPLAY_P3,
                                            DESKTOP_WINDOW_TRANSFER_SRGB, NULL);
  case VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_DISPLAY_P3,
                                            DESKTOP_WINDOW_TRANSFER_LINEAR, NULL);
  case VK_COLOR_SPACE_BT709_NONLINEAR_EXT:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_SRGB,
                                            DESKTOP_WINDOW_TRANSFER_PARAMETRIC, bt709);
  case VK_COLOR_SPACE_BT709_LINEAR_EXT:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_SRGB,
                                            DESKTOP_WINDOW_TRANSFER_LINEAR, NULL);
  case VK_COLOR_SPACE_ADOBERGB_NONLINEAR_EXT:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_ADOBE_RGB,
                                            DESKTOP_WINDOW_TRANSFER_PARAMETRIC, adobe);
  case VK_COLOR_SPACE_PASS_THROUGH_EXT:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_PREFERRED,
                                            DESKTOP_WINDOW_TRANSFER_SRGB, NULL);
  default:
    return desktop_window_surface_set_color(connection, DESKTOP_WINDOW_PRIMARIES_SRGB,
                                            DESKTOP_WINDOW_TRANSFER_SRGB, NULL);
  }
}

static VkResult wsi_window_surface_get_formats(VkIcdSurfaceBase *surface,
                                               struct wsi_device *wsi_device,
                                               uint32_t *pSurfaceFormatCount,
                                               VkSurfaceFormatKHR *pSurfaceFormats) {
  VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormatKHR, out, pSurfaceFormats, pSurfaceFormatCount);
  for (unsigned i = 0; i < ARRAY_SIZE(surface_formats); i++) {
    for (unsigned j = 0; j < wsi_window_color_space_count(wsi_device, surface_formats[i]); j++) {
      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, format) {
        format->format = surface_formats[i];
        format->colorSpace = surface_color_spaces[j];
      }
    }
  }
  return vk_outarray_status(&out);
}

static VkResult wsi_window_surface_get_formats2(VkIcdSurfaceBase *surface,
                                                struct wsi_device *wsi_device,
                                                const void *info_next,
                                                uint32_t *pSurfaceFormatCount,
                                                VkSurfaceFormat2KHR *pSurfaceFormats) {
  VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormat2KHR, out, pSurfaceFormats, pSurfaceFormatCount);
  for (unsigned i = 0; i < ARRAY_SIZE(surface_formats); i++) {
    for (unsigned j = 0; j < wsi_window_color_space_count(wsi_device, surface_formats[i]); j++) {
      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, format) {
        format->surfaceFormat.format = surface_formats[i];
        format->surfaceFormat.colorSpace = surface_color_spaces[j];
      }
    }
  }
  return vk_outarray_status(&out);
}

static VkResult wsi_window_surface_get_present_modes(VkIcdSurfaceBase *surface,
                                                     struct wsi_device *wsi_device,
                                                     uint32_t *pPresentModeCount,
                                                     VkPresentModeKHR *pPresentModes) {
  VK_OUTARRAY_MAKE_TYPED(VkPresentModeKHR, out, pPresentModes, pPresentModeCount);
  vk_outarray_append_typed(VkPresentModeKHR, &out, mode) { *mode = VK_PRESENT_MODE_FIFO_KHR; }
  return vk_outarray_status(&out);
}

static VkResult wsi_window_surface_get_present_rectangles(VkIcdSurfaceBase *icd_surface,
                                                          struct wsi_device *wsi_device,
                                                          uint32_t *pRectCount, VkRect2D *pRects) {
  struct wsi_window_surface *surface = wsi_window_surface_of(icd_surface);
  desktop_window_configuration configuration;
  if (desktop_window_surface_configuration(surface->connection, &configuration))
    return VK_ERROR_SURFACE_LOST_KHR;
  VK_OUTARRAY_MAKE_TYPED(VkRect2D, out, pRects, pRectCount);
  vk_outarray_append_typed(VkRect2D, &out, rect) {
    *rect = (VkRect2D){.offset = {0, 0}, .extent = {configuration.width, configuration.height}};
  }
  return vk_outarray_status(&out);
}

struct wsi_window_image {
  struct wsi_image base;
  /* The window's identifier for it, once attached. */
  uint32_t buffer;
  bool attached;
  /* Held by the application between acquire and present. */
  bool acquired;
  /* Presented, and not yet committed. */
  bool queued;
  /* Committed, and not yet reported released by the commit that replaced it. */
  bool shown;
};

/* One present waiting for the present thread, with where the image differs from the one presented
 * before it, as VK_KHR_incremental_present gives it: damage_count rectangles, none meaning all of
 * it. Past DESKTOP_WINDOW_MOST_DAMAGE, the one rectangle bounding them. */
struct wsi_window_present {
  uint32_t image;
  uint64_t id;
  uint32_t damage_count;
  desktop_window_rectangle damage[DESKTOP_WINDOW_MOST_DAMAGE];
  /* VK_EXT_present_timing's for it: its serial, zero for none, and when it is to be shown. */
  struct wsi_image_timing_request timing;
  /* The brightest the picture gets, in cd/m², zero where the application has not said. */
  float peak;
};

struct wsi_window_swapchain {
  struct wsi_swapchain base;
  desktop_window_surface *connection;

  /* What the images were made for: their size in pixels, and the configuration they are committed
   * as. */
  uint32_t width;
  uint32_t height;
  uint32_t scale;
  uint32_t generation;
  /* The images' DESKTOP_WINDOW_FORMAT_: eight bits a component, opaque or premultiplied, which the
   * compositor blends over what is beneath the window, or ten, opaque. */
  uint32_t format;

  /* Everything below is guarded by lock, and changed is broadcast whenever an image comes free, a
   * present is committed, a present is queued, or the thread is to stop. */
  mtx_t lock;
  struct u_cnd_monotonic changed;
  thrd_t thread;
  bool started;
  bool stopping;

  /* The highest present ID the compositor has answered: drawn for the screen. */
  uint64_t displayed;
  /* Whether an image has been committed, before which a commit changes all of the window as far
   * as the swapchain knows, whatever its present said. */
  bool committed;
  /* VK_SUCCESS, or why the swapchain can present no more, which later calls return. */
  VkResult status;

  /* Queued presents, oldest at head, in a ring of image_count entries: an image is queued at most
   * once. */
  uint32_t head;
  uint32_t count;
  struct wsi_window_present *queue;

  /* The timing request set_timing_request gave for the present about to be queued. The
   * application's, so not guarded by lock. */
  struct wsi_image_timing_request timing_request;
  /* The swapchain's color space, and the brightest VK_EXT_hdr_metadata last said what is
   * presented gets, zero for none. The application's likewise. */
  VkColorSpaceKHR color_space;
  float peak;
  /* The present thread's own: the timing serial of the last present it committed, and its image,
   * whose time comes with the next commit's answer; and the peak the window was last described
   * with. */
  uint64_t previous_serial;
  struct wsi_image *previous_image;
  float described_peak;

  struct wsi_window_image images[0];
};

static struct wsi_image *wsi_window_get_wsi_image(struct wsi_swapchain *drv_chain,
                                                  uint32_t image_index) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  return &chain->images[image_index].base;
}

/* An absolute CLOCK_MONOTONIC deadline `timeout` nanoseconds from now, or none for UINT64_MAX. */
static bool wsi_window_deadline(uint64_t timeout, struct timespec *deadline) {
  if (timeout == UINT64_MAX)
    return false;
  uint64_t at = os_time_get_absolute_timeout(timeout);
  deadline->tv_sec = (time_t)(at / 1000000000ull);
  deadline->tv_nsec = (long)(at % 1000000000ull);
  return true;
}

/* Waits on changed, with lock held, until the deadline if there is one. False on timeout. */
static bool wsi_window_wait(struct wsi_window_swapchain *chain, bool bounded,
                            const struct timespec *deadline) {
  if (!bounded)
    return u_cnd_monotonic_wait(&chain->changed, &chain->lock) == thrd_success;
  return u_cnd_monotonic_timedwait(&chain->changed, &chain->lock, deadline) == thrd_success;
}

/* Any image the application does not hold, the present thread has not been given, and the
 * compositor does not read. Waits for one up to the timeout, since each commit the compositor
 * shows frees the image it replaced. */
static VkResult wsi_window_acquire_next_image(struct wsi_swapchain *drv_chain,
                                              const VkAcquireNextImageInfoKHR *info,
                                              uint32_t *image_index) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  struct timespec deadline;
  bool bounded = wsi_window_deadline(info->timeout, &deadline);

  mtx_lock(&chain->lock);
  for (;;) {
    if (chain->status != VK_SUCCESS) {
      VkResult status = chain->status;
      mtx_unlock(&chain->lock);
      return status;
    }
    for (uint32_t i = 0; i < chain->base.image_count; i++) {
      struct wsi_window_image *image = &chain->images[i];
      if (!image->acquired && !image->queued && !image->shown) {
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
    if (!wsi_window_wait(chain, bounded, &deadline)) {
      mtx_unlock(&chain->lock);
      return VK_TIMEOUT;
    }
  }
}

static VkResult wsi_window_release_images(struct wsi_swapchain *drv_chain, uint32_t count,
                                          const uint32_t *indices) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  mtx_lock(&chain->lock);
  for (uint32_t i = 0; i < count; i++)
    chain->images[indices[i]].acquired = false;
  u_cnd_monotonic_broadcast(&chain->changed);
  mtx_unlock(&chain->lock);
  return VK_SUCCESS;
}

/* Copies a present's VK_KHR_incremental_present rectangles, or the one bounding them all where
 * there are more than a commit passes on. None, or no region, leaves the count zero: all of it. */
static void wsi_window_keep_damage(struct wsi_window_present *present,
                                   const VkPresentRegionKHR *damage) {
  if (!damage || !damage->rectangleCount || !damage->pRectangles)
    return;

  if (damage->rectangleCount <= DESKTOP_WINDOW_MOST_DAMAGE) {
    for (uint32_t i = 0; i < damage->rectangleCount; i++) {
      const VkRectLayerKHR *rectangle = &damage->pRectangles[i];
      present->damage[i] = (desktop_window_rectangle){
          .x = rectangle->offset.x,
          .y = rectangle->offset.y,
          .width = rectangle->extent.width,
          .height = rectangle->extent.height,
      };
    }
    present->damage_count = damage->rectangleCount;
    return;
  }

  int64_t left = INT64_MAX, top = INT64_MAX, right = INT64_MIN, bottom = INT64_MIN;
  for (uint32_t i = 0; i < damage->rectangleCount; i++) {
    const VkRectLayerKHR *rectangle = &damage->pRectangles[i];
    left = MIN2(left, rectangle->offset.x);
    top = MIN2(top, rectangle->offset.y);
    right = MAX2(right, (int64_t)rectangle->offset.x + rectangle->extent.width);
    bottom = MAX2(bottom, (int64_t)rectangle->offset.y + rectangle->extent.height);
  }
  /* Clipped to the image by desktop_window_surface_commit; here only kept within the fields. */
  left = CLAMP(left, INT32_MIN, INT32_MAX);
  top = CLAMP(top, INT32_MIN, INT32_MAX);
  present->damage[0] = (desktop_window_rectangle){
      .x = (int32_t)left,
      .y = (int32_t)top,
      .width = (uint32_t)CLAMP(right - left, 0, UINT32_MAX),
      .height = (uint32_t)CLAMP(bottom - top, 0, UINT32_MAX),
  };
  present->damage_count = 1;
}

/* wsi_common_queue_present has submitted work that waits for the frame's rendering and signals
 * fences[image_index]. This hands the image to the present thread and returns, keeping the
 * regions VK_KHR_incremental_present says changed, which the commit passes on as its damage. */
static VkResult wsi_window_queue_present(struct wsi_swapchain *drv_chain, uint32_t image_index,
                                         uint64_t present_id, const VkPresentRegionKHR *damage) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  mtx_lock(&chain->lock);
  VkResult status = chain->status;
  struct wsi_window_image *image = &chain->images[image_index];
  image->acquired = false;
  if (status == VK_SUCCESS) {
    image->queued = true;
    struct wsi_window_present *present =
        &chain->queue[(chain->head + chain->count) % chain->base.image_count];
    *present = (struct wsi_window_present){.image = image_index,
                                           .id = present_id,
                                           .timing = chain->timing_request,
                                           .peak = chain->peak};
    wsi_window_keep_damage(present, damage);
    chain->count++;
  }
  memset(&chain->timing_request, 0, sizeof(chain->timing_request));
  u_cnd_monotonic_broadcast(&chain->changed);
  mtx_unlock(&chain->lock);
  return status;
}

/* The image whose buffer this is, or null. */
static struct wsi_window_image *wsi_window_image_for(struct wsi_window_swapchain *chain,
                                                     uint32_t buffer) {
  for (uint32_t i = 0; i < chain->base.image_count; i++) {
    if (chain->images[i].attached && chain->images[i].buffer == buffer)
      return &chain->images[i];
  }
  return NULL;
}

/* A present's VK_EXT_present_timing request as its commit's target: CLOCK_MONOTONIC nanoseconds
 * as the compositor's microseconds, rounded up so that the first refresh at or after the time is
 * still the one wanted, or as long after the window's previous commit was shown. */
static desktop_window_timing wsi_window_timing_of(const struct wsi_image_timing_request *request) {
  desktop_window_timing timing = {0};
  if (!request->serial || !request->time)
    return timing;
  timing.target = request->time / 1000 + (request->time % 1000 != 0);
  if (request->flags & VK_PRESENT_TIMING_INFO_PRESENT_AT_RELATIVE_TIME_BIT_EXT)
    timing.flags |= DESKTOP_WINDOW_TIMING_RELATIVE;
  if (request->flags & VK_PRESENT_TIMING_INFO_PRESENT_AT_NEAREST_REFRESH_CYCLE_BIT_EXT)
    timing.flags |= DESKTOP_WINDOW_TIMING_NEAREST;
  return timing;
}

/* Commits queued images in order, each once its rendering has finished, and returns from each once
 * the compositor has answered it. Stops at the first failure, which later calls then report. */
static int wsi_window_present_thread(void *argument) {
  struct wsi_window_swapchain *chain = argument;
  mtx_lock(&chain->lock);
  for (;;) {
    while (!chain->count && !chain->stopping)
      u_cnd_monotonic_wait(&chain->changed, &chain->lock);
    if (!chain->count)
      break;
    struct wsi_window_present present = chain->queue[chain->head];
    struct wsi_window_image *image = &chain->images[present.image];
    if (!chain->committed)
      present.damage_count = 0;
    mtx_unlock(&chain->lock);

    uint32_t released[4];
    size_t released_count = 0;
    desktop_window_timing timing = wsi_window_timing_of(&present.timing);
    VkResult result = chain->base.wsi->WaitForFences(
        chain->base.device, 1, &chain->base.fences[present.image], VK_TRUE, UINT64_MAX);
    if ((result == VK_SUCCESS) && (present.peak != chain->described_peak)) {
      chain->described_peak = present.peak;
      if (wsi_window_set_color(chain->connection, chain->color_space, present.peak))
        result = VK_ERROR_SURFACE_LOST_KHR;
    }
    if (result == VK_SUCCESS) {
      int committed = desktop_window_surface_commit(
          chain->connection, image->buffer, chain->scale, chain->generation, chain->width,
          chain->height, present.damage, present.damage_count, &timing, released,
          ARRAY_SIZE(released), &released_count);
      if (committed == DESKTOP_WINDOW_RECONFIGURED)
        result = VK_ERROR_OUT_OF_DATE_KHR;
      else if (committed)
        result = VK_ERROR_SURFACE_LOST_KHR;
    }

    /* The answer says when the present before this one reached the screen, zero where it did not,
     * as for a window off the screen. Reported before present waits are woken, so an application
     * waiting for a present and then asking for its timings finds the one before complete. */
    if (result == VK_SUCCESS) {
      if (chain->previous_serial && chain->base.present_timing.active)
        wsi_swapchain_present_timing_notify_completion(&chain->base, chain->previous_serial,
                                                       timing.shown * 1000, chain->previous_image);
      chain->previous_serial = present.timing.serial;
      chain->previous_image = &image->base;
    }

    mtx_lock(&chain->lock);
    chain->head = (chain->head + 1) % chain->base.image_count;
    chain->count--;
    image->queued = false;
    if (result == VK_SUCCESS) {
      chain->committed = true;
      image->shown = true;
      for (size_t i = 0; i < released_count; i++) {
        struct wsi_window_image *freed = wsi_window_image_for(chain, released[i]);
        if (freed)
          freed->shown = false;
      }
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

/* Waits until the compositor has answered the present with this ID, having drawn it for the screen
 * or, where it answers that late, shown it; not merely for its rendering. */
static VkResult wsi_window_wait_for_present(struct wsi_swapchain *drv_chain, uint64_t waitValue,
                                            uint64_t timeout) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  struct timespec deadline;
  bool bounded = wsi_window_deadline(timeout, &deadline);
  VkResult result = VK_SUCCESS;

  mtx_lock(&chain->lock);
  while ((chain->displayed < waitValue) && (chain->status == VK_SUCCESS)) {
    if (!timeout) {
      result = VK_TIMEOUT;
      break;
    }
    if (!wsi_window_wait(chain, bounded, &deadline)) {
      result = VK_TIMEOUT;
      break;
    }
  }
  if ((result == VK_SUCCESS) && (chain->displayed < waitValue))
    result = chain->status;
  mtx_unlock(&chain->lock);
  return result;
}

/* Stops the present thread once it has committed everything queued. */
static void wsi_window_stop(struct wsi_window_swapchain *chain) {
  if (!chain->started)
    return;
  mtx_lock(&chain->lock);
  chain->stopping = true;
  u_cnd_monotonic_broadcast(&chain->changed);
  mtx_unlock(&chain->lock);
  thrd_join(chain->thread, NULL);
  chain->started = false;
}

/* Releases what the window will release now, and closes the connection, which releases the rest
 * once nothing shows them; then the images go. The compositor's own hold on their memory keeps any
 * still shown valid. */
static void wsi_window_free(struct wsi_window_swapchain *chain, uint32_t made,
                            const VkAllocationCallbacks *pAllocator) {
  for (uint32_t i = 0; i < made; i++) {
    if (chain->images[i].attached && !chain->images[i].shown)
      desktop_window_surface_release(chain->connection, chain->images[i].buffer);
  }
  desktop_window_surface_close(chain->connection);
  for (uint32_t i = 0; i < made; i++) {
    if (chain->images[i].base.image != VK_NULL_HANDLE)
      wsi_destroy_image(&chain->base, &chain->images[i].base);
  }
  wsi_swapchain_finish(&chain->base);
  u_cnd_monotonic_destroy(&chain->changed);
  mtx_destroy(&chain->lock);
  vk_free(pAllocator, chain->queue);
  vk_free(pAllocator, chain);
}

static VkResult wsi_window_swapchain_destroy(struct wsi_swapchain *drv_chain,
                                             const VkAllocationCallbacks *pAllocator) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  wsi_window_stop(chain);
  wsi_window_free(chain, chain->base.image_count, pAllocator);
  return VK_SUCCESS;
}

static VkResult wsi_window_image_init(struct wsi_window_swapchain *chain,
                                      struct wsi_window_image *image) {
  VkResult result = wsi_create_image(&chain->base, &chain->base.image_info, &image->base);
  if (result != VK_SUCCESS) {
    /* It has destroyed what it made, and leaves nothing for wsi_window_free to destroy again. */
    image->base.image = VK_NULL_HANDLE;
    return result;
  }

  /* In a layout the swapchain offered, which the compositor samples in place: the pixels, then any
   * planes of compression metadata the layout has, all in the one memory. */
  desktop_window_plane planes[3];
  uint32_t plane_count = image->base.num_planes ? image->base.num_planes - 1 : 0;
  if (!image->base.num_planes || (plane_count > ARRAY_SIZE(planes)) || (image->base.dma_buf_fd < 0))
    return VK_ERROR_INITIALIZATION_FAILED;
  for (uint32_t i = 0; i < plane_count; i++) {
    planes[i].offset = image->base.offsets[i + 1];
    planes[i].pitch = image->base.row_pitches[i + 1];
  }
  if (desktop_window_surface_attach(chain->connection, image->base.dma_buf_fd, chain->width,
                                    chain->height, image->base.row_pitches[0],
                                    image->base.offsets[0], image->base.drm_modifier, planes,
                                    plane_count, chain->format, &image->buffer))
    return VK_ERROR_INITIALIZATION_FAILED;
  image->attached = true;
  return VK_SUCCESS;
}

/* The timing for the present about to be queued, which wsi_common_queue_present gives before it
 * queues the image. */
static void wsi_window_set_timing_request(struct wsi_swapchain *drv_chain,
                                          const struct wsi_image_timing_request *request) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  chain->timing_request = *request;
}

/* What the application presents from now on, of which the compositor takes the brightest: that of
 * the content where it is given, and otherwise that of the display it was mastered on. Only an HDR
 * color space has any. */
static void wsi_window_set_hdr_metadata(struct wsi_swapchain *drv_chain,
                                        const VkHdrMetadataEXT *metadata) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  if ((chain->color_space != VK_COLOR_SPACE_HDR10_ST2084_EXT) &&
      (chain->color_space != VK_COLOR_SPACE_HDR10_HLG_EXT))
    return;
  float peak =
      metadata->maxContentLightLevel > 0 ? metadata->maxContentLightLevel : metadata->maxLuminance;
  chain->peak = peak >= 1 ? MIN2(peak, 10000.0f) : 0;
}

/* The window's output's refresh period, from its fastest rate; the interval is the same at a fixed
 * rate and UINT64_MAX with variable refresh. Zero for both where the output reports no rate. A
 * change of rate is a new configuration, which puts the swapchain out of date, so the next one
 * asks again. */
static uint64_t wsi_window_poll_refresh(struct wsi_swapchain *drv_chain, uint64_t *interval) {
  struct wsi_window_swapchain *chain = (struct wsi_window_swapchain *)drv_chain;
  desktop_window_configuration configuration;
  *interval = 0;
  if (desktop_window_surface_configuration(chain->connection, &configuration) ||
      !configuration.refresh_millihertz)
    return 0;
  uint64_t duration =
      (1000000000000ull + configuration.refresh_millihertz / 2) / configuration.refresh_millihertz;
  *interval = (configuration.slowest_refresh_millihertz < configuration.refresh_millihertz)
                  ? UINT64_MAX
                  : duration;
  return duration;
}

static VkResult wsi_window_surface_create_swapchain(VkIcdSurfaceBase *icd_surface, VkDevice device,
                                                    struct wsi_device *wsi_device,
                                                    const VkSwapchainCreateInfoKHR *pCreateInfo,
                                                    const VkAllocationCallbacks *pAllocator,
                                                    struct wsi_swapchain **swapchain_out) {
  struct wsi_window *wsi = wsi_window_of(wsi_device);
  struct wsi_window_surface *surface = wsi_window_surface_of(icd_surface);
  desktop_gpu *gpu = wsi_window_gpu(wsi);
  desktop_window_configuration configuration;
  if (!gpu || desktop_window_surface_configuration(surface->connection, &configuration))
    return VK_ERROR_SURFACE_LOST_KHR;
  if (!wsi_device->supports_modifiers)
    return VK_ERROR_INITIALIZATION_FAILED;
  /* Two bits of alpha would blend in four steps: a translucent window has eight. */
  bool premultiplied = pCreateInfo->compositeAlpha == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  bool ten_bits = pCreateInfo->imageFormat == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
  if (premultiplied && ten_bits)
    return VK_ERROR_INITIALIZATION_FAILED;

  /* At least the three the surface reports as its minimum, and at most its four. */
  uint32_t count = CLAMP(pCreateInfo->minImageCount, 3, 4);
  struct wsi_window_swapchain *chain =
      vk_zalloc(pAllocator, sizeof(*chain) + count * sizeof(chain->images[0]), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
  if (!chain)
    return VK_ERROR_OUT_OF_HOST_MEMORY;

  /* The GPU's scan-out layouts, which render faster, then linear: the layouts the compositor
   * samples, and can show as they are. wsi_configure_native_image copies the list. */
  desktop_gpu_capabilities capabilities = {0};
  desktop_gpu_get_capabilities(gpu, &capabilities);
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

  chain->base.destroy = wsi_window_swapchain_destroy;
  chain->base.get_wsi_image = wsi_window_get_wsi_image;
  chain->base.acquire_next_image = wsi_window_acquire_next_image;
  chain->base.release_images = wsi_window_release_images;
  chain->base.queue_present = wsi_window_queue_present;
  chain->base.wait_for_present = wsi_window_wait_for_present;
  chain->base.set_timing_request = wsi_window_set_timing_request;
  chain->base.set_hdr_metadata = wsi_window_set_hdr_metadata;
  chain->base.poll_early_refresh = wsi_window_poll_refresh;
  chain->base.present_timing.time_domain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
  chain->base.present_mode = VK_PRESENT_MODE_FIFO_KHR;
  chain->base.image_count = count;
  chain->width = pCreateInfo->imageExtent.width;
  chain->height = pCreateInfo->imageExtent.height;
  chain->scale = configuration.scale;
  chain->color_space = pCreateInfo->imageColorSpace;
  chain->generation = configuration.generation;
  chain->format = ten_bits        ? DESKTOP_WINDOW_FORMAT_XRGB2101010
                  : premultiplied ? DESKTOP_WINDOW_FORMAT_ARGB8888
                                  : DESKTOP_WINDOW_FORMAT_XRGB8888;
  /* Made for a size the window no longer has: the application makes another. */
  chain->status = ((chain->width != configuration.width) || (chain->height != configuration.height))
                      ? VK_ERROR_OUT_OF_DATE_KHR
                      : VK_SUCCESS;
  mtx_init(&chain->lock, mtx_plain);
  u_cnd_monotonic_init(&chain->changed);
  chain->queue =
      vk_zalloc(pAllocator, count * sizeof(chain->queue[0]), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
  chain->connection = desktop_window_surface_duplicate(surface->connection);
  result = !chain->queue        ? VK_ERROR_OUT_OF_HOST_MEMORY
           : !chain->connection ? VK_ERROR_SURFACE_LOST_KHR
                                : VK_SUCCESS;
  /* The window's pixels are what the swapchain's color space says, from its first commit. */
  if ((result == VK_SUCCESS) && wsi_window_set_color(chain->connection, chain->color_space, 0))
    result = VK_ERROR_SURFACE_LOST_KHR;

  uint32_t made = 0;
  for (; (result == VK_SUCCESS) && (made < count); made++) {
    result = wsi_window_image_init(chain, &chain->images[made]);
    if (result != VK_SUCCESS) {
      made++;
      break;
    }
  }
  if ((result == VK_SUCCESS) &&
      (thrd_create(&chain->thread, wsi_window_present_thread, chain) != thrd_success))
    result = VK_ERROR_INITIALIZATION_FAILED;

  if (result != VK_SUCCESS) {
    wsi_window_free(chain, made, pAllocator);
    return result;
  }
  chain->started = true;

  *swapchain_out = &chain->base;
  return VK_SUCCESS;
}

VkResult wsi_window_init_wsi(struct wsi_device *wsi_device, const VkAllocationCallbacks *alloc) {
  struct wsi_window *wsi = vk_zalloc(alloc, sizeof(*wsi), 8, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
  if (!wsi)
    return VK_ERROR_OUT_OF_HOST_MEMORY;

  VkPhysicalDeviceProperties properties;
  wsi_device->GetPhysicalDeviceProperties(wsi_device->pdevice, &properties);
  if (properties.vendorID == 0x1002)
    wsi->protocol = DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE;
  else if (properties.vendorID == 0x8086)
    wsi->protocol = DESKTOP_GPU_PROTOCOL_XE_NATIVE;

  simple_mtx_init(&wsi->lock, mtx_plain);
  wsi->base.get_support = wsi_window_surface_get_support;
  wsi->base.get_capabilities2 = wsi_window_surface_get_capabilities2;
  wsi->base.get_formats = wsi_window_surface_get_formats;
  wsi->base.get_formats2 = wsi_window_surface_get_formats2;
  wsi->base.get_present_modes = wsi_window_surface_get_present_modes;
  wsi->base.get_present_rectangles = wsi_window_surface_get_present_rectangles;
  wsi->base.create_swapchain = wsi_window_surface_create_swapchain;
  wsi_device->wsi[VK_ICD_WSI_PLATFORM_DESKTOP] = &wsi->base;
  return VK_SUCCESS;
}

void wsi_window_finish_wsi(struct wsi_device *wsi_device, const VkAllocationCallbacks *alloc) {
  struct wsi_window *wsi = wsi_window_of(wsi_device);
  if (!wsi)
    return;
  desktop_gpu_close(wsi->gpu);
  simple_mtx_destroy(&wsi->lock);
  vk_free(alloc, wsi);
}
