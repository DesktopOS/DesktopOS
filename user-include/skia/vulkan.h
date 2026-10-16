/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Skia Vulkan support
 *   Desktop Skia Port
 **********************************************************/
#pragma once

#include "include/core/SkRefCnt.h"
#include "include/gpu/graphite/BackendSemaphore.h"
#include "include/gpu/graphite/Context.h"
#include "include/gpu/graphite/ContextOptions.h"
#include "include/gpu/vk/VulkanBackendContext.h"
#include "include/gpu/vk/VulkanMemoryAllocator.h"

namespace desktop::skia {
// Skia's own Vulkan memory allocator, built on AMD's Vulkan Memory Allocator, for a backend
// context whose other fields are already filled in. Skia declares its factory without exporting
// it; this is the port's exported entry to it. Null on failure.
SK_API sk_sp<skgpu::VulkanMemoryAllocator>
makeVulkanMemoryAllocator(const skgpu::VulkanBackendContext &context);

// skgpu::graphite::ContextFactory::MakeVulkan. Its public header marks it SK_API, but the file
// defining it does not include that header, so under hidden visibility libskia would not export
// it. Null on failure.
SK_API std::unique_ptr<skgpu::graphite::Context>
makeGraphiteContext(const skgpu::VulkanBackendContext &context,
                    const skgpu::graphite::ContextOptions &options);

// skgpu::graphite::BackendSemaphores::MakeVulkan, unexported for the same reason: a semaphore for
// InsertRecordingInfo to wait on or signal.
SK_API skgpu::graphite::BackendSemaphore makeVulkanSemaphore(VkSemaphore semaphore);
} // namespace desktop::skia
