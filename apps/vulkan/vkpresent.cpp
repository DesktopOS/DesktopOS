/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   vkpresent
 *   Desktop Graphics Utilities
 **********************************************************/
#include <algorithm>
#include <base/process.h>
#include <chrono>
#include <dlfcn.h>
#include <stdio.h>
#include <vector>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

// Takes the screen through VK_KHR_display and presents a swapchain image cleared to a new color
// each frame, timing the presents. It opens the loader at run time, as vkinfo does, so it runs on a
// machine with no display it can present to and says so.
//
// Exits 0 when every frame was presented, 2 when there is no display to present to, and 1 on any
// failure. See ports/mesa/README.md, Presenting.
namespace {
constexpr int kNoDisplay = 2;
constexpr uint32_t kFrames = 120;

PFN_vkGetInstanceProcAddr getInstanceProcAddr;

template <typename Function> Function lookup(VkInstance instance, const char *name) {
  return reinterpret_cast<Function>(getInstanceProcAddr(instance, name));
}

#define VK_LOOKUP(instance, name) lookup<PFN_##name>(instance, #name)

int fail(const char *what, VkResult result) {
  fprintf(stderr, "vkpresent: %s failed: %d\n", what, static_cast<int>(result));
  return 1;
}

// The frames: acquire, clear to a color that changes each frame, present. Returns the exit code.
int present(VkInstance instance, VkPhysicalDevice physical, VkSurfaceKHR surface,
            VkExtent2D extent) {
  auto getQueueFamilies = VK_LOOKUP(instance, vkGetPhysicalDeviceQueueFamilyProperties);
  auto getSupport = VK_LOOKUP(instance, vkGetPhysicalDeviceSurfaceSupportKHR);
  auto createDevice = VK_LOOKUP(instance, vkCreateDevice);
  auto getDeviceProcAddr = VK_LOOKUP(instance, vkGetDeviceProcAddr);

  uint32_t count = 0;
  getQueueFamilies(physical, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  getQueueFamilies(physical, &count, families.data());
  uint32_t family = count;
  for (uint32_t index = 0; index < count; ++index) {
    VkBool32 supported = VK_FALSE;
    getSupport(physical, index, surface, &supported);
    if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) && supported) {
      family = index;
      break;
    }
  }
  if (family == count) {
    fprintf(stderr, "vkpresent: no queue family can present to the display\n");
    return 1;
  }

  float priority = 1.0f;
  VkDeviceQueueCreateInfo queueInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                    .queueFamilyIndex = family,
                                    .queueCount = 1,
                                    .pQueuePriorities = &priority};
  const char *extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
  VkDeviceCreateInfo deviceInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queueInfo,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = extensions};
  VkDevice device;
  if (auto result = createDevice(physical, &deviceInfo, nullptr, &device); result != VK_SUCCESS) {
    return fail("vkCreateDevice", result);
  }

  auto get = [&]<typename Function>(Function, const char *name) {
    return reinterpret_cast<Function>(getDeviceProcAddr(device, name));
  };
#define VK_DEVICE(name) get(PFN_##name{}, #name)
  auto destroyDevice = VK_DEVICE(vkDestroyDevice);
  auto getQueue = VK_DEVICE(vkGetDeviceQueue);
  auto createSwapchain = VK_DEVICE(vkCreateSwapchainKHR);
  auto destroySwapchain = VK_DEVICE(vkDestroySwapchainKHR);
  auto getImages = VK_DEVICE(vkGetSwapchainImagesKHR);
  auto acquire = VK_DEVICE(vkAcquireNextImageKHR);
  auto queuePresent = VK_DEVICE(vkQueuePresentKHR);
  auto createPool = VK_DEVICE(vkCreateCommandPool);
  auto destroyPool = VK_DEVICE(vkDestroyCommandPool);
  auto allocate = VK_DEVICE(vkAllocateCommandBuffers);
  auto begin = VK_DEVICE(vkBeginCommandBuffer);
  auto end = VK_DEVICE(vkEndCommandBuffer);
  auto reset = VK_DEVICE(vkResetCommandBuffer);
  auto barrier = VK_DEVICE(vkCmdPipelineBarrier);
  auto clear = VK_DEVICE(vkCmdClearColorImage);
  auto createSemaphore = VK_DEVICE(vkCreateSemaphore);
  auto destroySemaphore = VK_DEVICE(vkDestroySemaphore);
  auto createFence = VK_DEVICE(vkCreateFence);
  auto destroyFence = VK_DEVICE(vkDestroyFence);
  auto waitFences = VK_DEVICE(vkWaitForFences);
  auto resetFences = VK_DEVICE(vkResetFences);
  auto submit = VK_DEVICE(vkQueueSubmit);
  auto waitIdle = VK_DEVICE(vkDeviceWaitIdle);
#undef VK_DEVICE

  VkQueue queue;
  getQueue(device, family, 0, &queue);

  // As few images as the surface allows.
  VkSurfaceCapabilitiesKHR capabilities{};
  VK_LOOKUP(instance, vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(physical, surface, &capabilities);
  VkSwapchainCreateInfoKHR swapchainInfo{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                         .surface = surface,
                                         .minImageCount = std::max(capabilities.minImageCount, 2u),
                                         .imageFormat = VK_FORMAT_B8G8R8A8_UNORM,
                                         .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
                                         .imageExtent = extent,
                                         .imageArrayLayers = 1,
                                         .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                         .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                         .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
                                         .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                                         .presentMode = VK_PRESENT_MODE_FIFO_KHR,
                                         .clipped = VK_TRUE};
  VkSwapchainKHR swapchain;
  if (auto result = createSwapchain(device, &swapchainInfo, nullptr, &swapchain);
      result != VK_SUCCESS) {
    destroyDevice(device, nullptr);
    return fail("vkCreateSwapchainKHR", result);
  }

  uint32_t imageCount = 0;
  getImages(device, swapchain, &imageCount, nullptr);
  std::vector<VkImage> images(imageCount);
  getImages(device, swapchain, &imageCount, images.data());
  printf("Swapchain of %u %ux%u images.\n", imageCount, extent.width, extent.height);

  VkCommandPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                   .queueFamilyIndex = family};
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  VkSemaphore acquired = VK_NULL_HANDLE;
  VkSemaphore rendered = VK_NULL_HANDLE;
  VkFence done = VK_NULL_HANDLE;
  VkSemaphoreCreateInfo semaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkResult result = createPool(device, &poolInfo, nullptr, &pool);
  VkCommandBufferAllocateInfo allocateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                           .commandPool = pool,
                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                           .commandBufferCount = 1};
  if (result == VK_SUCCESS) {
    result = allocate(device, &allocateInfo, &commands);
  }
  if (result == VK_SUCCESS) {
    result = createSemaphore(device, &semaphoreInfo, nullptr, &acquired);
  }
  if (result == VK_SUCCESS) {
    result = createSemaphore(device, &semaphoreInfo, nullptr, &rendered);
  }
  if (result == VK_SUCCESS) {
    result = createFence(device, &fenceInfo, nullptr, &done);
  }

  int status = (result == VK_SUCCESS) ? 0 : fail("creating the frame's objects", result);
  std::vector<long long> intervals;
  auto last = std::chrono::steady_clock::now();
  auto started = last;
  for (uint32_t frame = 0; !status && (frame < kFrames); ++frame) {
    uint32_t index = 0;
    if ((result = acquire(device, swapchain, 1'000'000'000ull, acquired, VK_NULL_HANDLE, &index)) !=
        VK_SUCCESS) {
      status = fail("vkAcquireNextImageKHR", result);
      break;
    }

    // Undefined to transfer, cleared, then to presentation. A new color each frame: red and blue
    // sweep in opposite directions.
    float shade = static_cast<float>(frame) / kFrames;
    VkClearColorValue color{.float32 = {shade, 0.25f, 1.0f - shade, 1.0f}};
    VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier toTransfer{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = images[index],
                                    .subresourceRange = whole};
    VkImageMemoryBarrier toPresent = toTransfer;
    toPresent.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toPresent.dstAccessMask = 0;
    toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkCommandBufferBeginInfo beginInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    reset(commands, 0);
    begin(commands, &beginInfo);
    barrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
            nullptr, 0, nullptr, 1, &toTransfer);
    clear(commands, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &whole);
    barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
            nullptr, 0, nullptr, 1, &toPresent);
    end(commands);

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .waitSemaphoreCount = 1,
                            .pWaitSemaphores = &acquired,
                            .pWaitDstStageMask = &waitStage,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &commands,
                            .signalSemaphoreCount = 1,
                            .pSignalSemaphores = &rendered};
    if ((result = submit(queue, 1, &submitInfo, done)) != VK_SUCCESS) {
      status = fail("vkQueueSubmit", result);
      break;
    }

    VkPresentInfoKHR presentInfo{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                 .waitSemaphoreCount = 1,
                                 .pWaitSemaphores = &rendered,
                                 .swapchainCount = 1,
                                 .pSwapchains = &swapchain,
                                 .pImageIndices = &index};
    if ((result = queuePresent(queue, &presentInfo)) != VK_SUCCESS) {
      status = fail("vkQueuePresentKHR", result);
      break;
    }

    // The command buffer is reused, so its submission must be over before the next frame records.
    waitFences(device, 1, &done, VK_TRUE, UINT64_MAX);
    resetFences(device, 1, &done);

    auto now = std::chrono::steady_clock::now();
    intervals.push_back(std::chrono::duration_cast<std::chrono::microseconds>(now - last).count());
    last = now;
  }

  if (!intervals.empty()) {
    auto total = std::chrono::duration_cast<std::chrono::milliseconds>(last - started).count();
    std::sort(intervals.begin() + 1, intervals.end());
    auto middle = intervals[1 + (intervals.size() - 1) / 2];
    printf("%zu frames presented in %lld ms; after the first, %lld to %lld us apart, median "
           "%lld us.\n",
           intervals.size(), static_cast<long long>(total),
           static_cast<long long>(intervals.size() > 1 ? intervals[1] : intervals[0]),
           static_cast<long long>(intervals.back()), static_cast<long long>(middle));
  }

  waitIdle(device);
  if (done) {
    destroyFence(device, done, nullptr);
  }
  if (rendered) {
    destroySemaphore(device, rendered, nullptr);
  }
  if (acquired) {
    destroySemaphore(device, acquired, nullptr);
  }
  if (pool) {
    destroyPool(device, pool, nullptr);
  }
  destroySwapchain(device, swapchain, nullptr);
  destroyDevice(device, nullptr);
  return status;
}
} // namespace

int main(int, char *[], char *[]) {
  auto *loader = dlopen("libvulkan.so.1", RTLD_NOW);
  if (!loader) {
    fprintf(stderr, "vkpresent: the Vulkan loader could not be opened: %s\n", dlerror());
    return 1;
  }
  getInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  if (!getInstanceProcAddr) {
    fprintf(stderr, "vkpresent: the loader has no vkGetInstanceProcAddr\n");
    return 1;
  }

  auto createInstance = VK_LOOKUP(VK_NULL_HANDLE, vkCreateInstance);
  VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                .pApplicationName = "vkpresent",
                                .apiVersion = VK_API_VERSION_1_1};
  const char *extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_DISPLAY_EXTENSION_NAME};
  VkInstanceCreateInfo instanceInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                    .pApplicationInfo = &application,
                                    .enabledExtensionCount = 2,
                                    .ppEnabledExtensionNames = extensions};
  VkInstance instance;
  if (auto result = createInstance(&instanceInfo, nullptr, &instance); result != VK_SUCCESS) {
    // No ICD, or none offering VK_KHR_display.
    if ((result == VK_ERROR_INCOMPATIBLE_DRIVER) || (result == VK_ERROR_EXTENSION_NOT_PRESENT)) {
      printf("No Vulkan display.\n");
      return kNoDisplay;
    }
    return fail("vkCreateInstance", result);
  }

  auto enumerate = VK_LOOKUP(instance, vkEnumeratePhysicalDevices);
  auto getDisplays = VK_LOOKUP(instance, vkGetPhysicalDeviceDisplayPropertiesKHR);
  auto getModes = VK_LOOKUP(instance, vkGetDisplayModePropertiesKHR);
  auto createSurface = VK_LOOKUP(instance, vkCreateDisplayPlaneSurfaceKHR);
  auto destroySurface = VK_LOOKUP(instance, vkDestroySurfaceKHR);
  auto destroyInstance = VK_LOOKUP(instance, vkDestroyInstance);

  uint32_t count = 0;
  enumerate(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  enumerate(instance, &count, devices.data());

  // The first device with a display, and that display's first mode.
  int status = kNoDisplay;
  for (auto physical : devices) {
    uint32_t displays = 1;
    VkDisplayPropertiesKHR display{};
    if ((getDisplays(physical, &displays, &display) < 0) || !displays) {
      continue;
    }
    uint32_t modes = 1;
    VkDisplayModePropertiesKHR mode{};
    if ((getModes(physical, display.display, &modes, &mode) < 0) || !modes) {
      continue;
    }
    printf("Display \"%s\", %ux%u at %u mHz.\n", display.displayName ? display.displayName : "",
           mode.parameters.visibleRegion.width, mode.parameters.visibleRegion.height,
           mode.parameters.refreshRate);

    VkDisplaySurfaceCreateInfoKHR surfaceInfo{.sType =
                                                  VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
                                              .displayMode = mode.displayMode,
                                              .planeIndex = 0,
                                              .planeStackIndex = 0,
                                              .transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
                                              .globalAlpha = 1.0f,
                                              .alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
                                              .imageExtent = mode.parameters.visibleRegion};
    VkSurfaceKHR surface;
    if (auto result = createSurface(instance, &surfaceInfo, nullptr, &surface);
        result != VK_SUCCESS) {
      status = fail("vkCreateDisplayPlaneSurfaceKHR", result);
      break;
    }
    status = present(instance, physical, surface, mode.parameters.visibleRegion);
    destroySurface(instance, surface, nullptr);
    break;
  }
  if (status == kNoDisplay) {
    printf("No Vulkan display.\n");
  }

  destroyInstance(instance, nullptr);
  return status;
}
