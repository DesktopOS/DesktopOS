/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Skia Vulkan support
 *   Desktop Skia Port
 **********************************************************/
#include <skia/vulkan.h>

#include "include/gpu/graphite/vk/VulkanGraphiteContext.h"
#include "include/gpu/graphite/vk/VulkanGraphiteTypes.h"
#include "src/gpu/GpuTypesPriv.h"
#include "src/gpu/vk/vulkanmemoryallocator/VulkanMemoryAllocatorPriv.h"

namespace desktop::skia {
sk_sp<skgpu::VulkanMemoryAllocator>
makeVulkanMemoryAllocator(const skgpu::VulkanBackendContext &context) {
  // Thread-safe: Graphite may allocate from more than one thread.
  return skgpu::VulkanMemoryAllocators::Make(context, skgpu::ThreadSafe::kYes);
}

std::unique_ptr<skgpu::graphite::Context>
makeGraphiteContext(const skgpu::VulkanBackendContext &context,
                    const skgpu::graphite::ContextOptions &options) {
  return skgpu::graphite::ContextFactory::MakeVulkan(context, options);
}

skgpu::graphite::BackendSemaphore makeVulkanSemaphore(VkSemaphore semaphore) {
  return skgpu::graphite::BackendSemaphores::MakeVulkan(semaphore);
}
} // namespace desktop::skia
