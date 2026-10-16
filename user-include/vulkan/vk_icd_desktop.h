#ifndef VK_ICD_DESKTOP_H_
#define VK_ICD_DESKTOP_H_ 1

/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* What the Vulkan loader and drivers share about VK_DESKTOP_window_surface surfaces, beside
 * <vulkan/vk_icd.h>. */

#include <vulkan/vk_icd.h>
#include <vulkan/vulkan_desktop.h>

/* VkIcdSurfaceBase.platform for a window surface: a value far past the registry's platforms, so a
 * newer vk_icd.h is unlikely to give it to another. Mesa's WSI indexes an array by it. */
#define VK_ICD_WSI_PLATFORM_DESKTOP ((VkIcdWsiPlatform)32)

/* The loader's surface, for a driver that leaves surface creation to it. */
typedef struct {
  VkIcdSurfaceBase base;
  uint64_t window;
} VkIcdSurfaceWindowDESKTOP;

#endif
