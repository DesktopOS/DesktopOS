#ifndef VULKAN_DESKTOP_H_
#define VULKAN_DESKTOP_H_ 1

/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* VK_DESKTOP_window_surface: a Vulkan surface for a DesktopOS window, as VK_KHR_wayland_surface is
 * one for a Wayland surface. DesktopOS's own extension, declared here rather than in the Khronos
 * registry, so its extension number, 1000, and the structure type it gives are private to this
 * system. The loader and Mesa learn it from patches; see ports/mesa/README.md, Windows. */

#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VK_DESKTOP_window_surface 1
#define VK_DESKTOP_WINDOW_SURFACE_SPEC_VERSION 1
#define VK_DESKTOP_WINDOW_SURFACE_EXTENSION_NAME "VK_DESKTOP_window_surface"

/* Extension number 1000, offset 0: 1000000000 + (1000 - 1) * 1000. */
#define VK_STRUCTURE_TYPE_WINDOW_SURFACE_CREATE_INFO_DESKTOP ((VkStructureType)1000999000)

typedef VkFlags VkWindowSurfaceCreateFlagsDESKTOP;

/* `window` is a channel to the window, as Window.connect gives one (window::Window::connect). It
 * stays the application's, which keeps it open and makes no calls on it until the surface is
 * destroyed: each driver's surface makes its own connection through it, when the loader first
 * asks that driver about the surface. */
typedef struct VkWindowSurfaceCreateInfoDESKTOP {
  VkStructureType sType;
  const void *pNext;
  VkWindowSurfaceCreateFlagsDESKTOP flags;
  uint64_t window;
} VkWindowSurfaceCreateInfoDESKTOP;

typedef VkResult(VKAPI_PTR *PFN_vkCreateWindowSurfaceDESKTOP)(
    VkInstance instance, const VkWindowSurfaceCreateInfoDESKTOP *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkSurfaceKHR *pSurface);

#ifndef VK_NO_PROTOTYPES
VKAPI_ATTR VkResult VKAPI_CALL vkCreateWindowSurfaceDESKTOP(
    VkInstance instance, const VkWindowSurfaceCreateInfoDESKTOP *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkSurfaceKHR *pSurface);
#endif

#ifdef __cplusplus
}
#endif

#endif
