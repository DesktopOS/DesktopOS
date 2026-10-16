/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   vkwindow
 *   Desktop Graphics Utilities
 **********************************************************/
#include <algorithm>
#include <base/executor.h>
#include <base/process.h>
#include <chrono>
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>
#include <vector>
#include <window/window.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_desktop.h>

// Opens a window and presents into it through VK_DESKTOP_window_surface, each swapchain image
// cleared to a new color, timing the presents: what a game does, with the drawing left out. A
// swapchain that goes out of date, as when the window is resized, is made again. It opens the
// loader at run time, as vkinfo does, so it runs where Vulkan cannot present into windows and says
// so.
//
// Exits 0 when every frame was presented, 2 when Vulkan cannot present into a window here, and 1
// on any failure. See services/windows.md, Buffers drawn on a GPU.
namespace {
constexpr int kNoWindows = 2;
constexpr uint32_t kFrames = 240;

PFN_vkGetInstanceProcAddr getInstanceProcAddr;

template <typename Function> Function lookup(VkInstance instance, const char *name) {
  return reinterpret_cast<Function>(getInstanceProcAddr(instance, name));
}

#define VK_LOOKUP(instance, name) lookup<PFN_##name>(instance, #name)

int fail(const char *what, VkResult result) {
  fprintf(stderr, "vkwindow: %s failed: %d\n", what, static_cast<int>(result));
  return 1;
}

// The window, open, and a channel to it for the surface. Both invalid on failure.
desktop::base::Task openWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                               desktop::base::Channel &surface) {
  if (co_await window.open("Vulkan window")) {
    surface = co_await window.connect();
  }
  executor.stop();
}

struct Device {
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t family = 0;
  PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;

  template <typename Function> Function proc(const char *name) const {
    return reinterpret_cast<Function>(getDeviceProcAddr(device, name));
  }
};

#define VK_DEVICE(device, name) (device).proc<PFN_##name>(#name)

// A swapchain the window's size, which the surface says, and its images.
struct Swapchain {
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  VkExtent2D extent{};
  std::vector<VkImage> images;
};

VkResult makeSwapchain(VkInstance instance, VkPhysicalDevice physical, VkSurfaceKHR surface,
                       const Device &device, Swapchain &chain) {
  VkSurfaceCapabilitiesKHR capabilities{};
  auto result = VK_LOOKUP(instance, vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(physical, surface,
                                                                               &capabilities);
  if (result != VK_SUCCESS) {
    return result;
  }
  // A window not yet given a size has nothing to draw into.
  if (!capabilities.currentExtent.width || !capabilities.currentExtent.height) {
    return VK_NOT_READY;
  }

  auto old = chain.swapchain;
  VkSwapchainCreateInfoKHR info{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                .surface = surface,
                                .minImageCount = capabilities.minImageCount,
                                .imageFormat = VK_FORMAT_B8G8R8A8_UNORM,
                                .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
                                .imageExtent = capabilities.currentExtent,
                                .imageArrayLayers = 1,
                                .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
                                .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                                .presentMode = VK_PRESENT_MODE_FIFO_KHR,
                                .clipped = VK_TRUE,
                                .oldSwapchain = old};
  result = VK_DEVICE(device, vkCreateSwapchainKHR)(device.device, &info, nullptr, &chain.swapchain);
  if (old) {
    VK_DEVICE(device, vkDestroySwapchainKHR)(device.device, old, nullptr);
  }
  if (result != VK_SUCCESS) {
    chain.swapchain = VK_NULL_HANDLE;
    return result;
  }
  chain.extent = capabilities.currentExtent;
  uint32_t count = 0;
  auto getImages = VK_DEVICE(device, vkGetSwapchainImagesKHR);
  getImages(device.device, chain.swapchain, &count, nullptr);
  chain.images.resize(count);
  getImages(device.device, chain.swapchain, &count, chain.images.data());
  printf("Swapchain of %u %ux%u images.\n", count, chain.extent.width, chain.extent.height);
  return VK_SUCCESS;
}

// The frames: acquire, clear to a color that changes each frame, present. Returns the exit code.
int present(VkInstance instance, VkPhysicalDevice physical, VkSurfaceKHR surface,
            const Device &device) {
  auto acquire = VK_DEVICE(device, vkAcquireNextImageKHR);
  auto queuePresent = VK_DEVICE(device, vkQueuePresentKHR);
  auto reset = VK_DEVICE(device, vkResetCommandBuffer);
  auto begin = VK_DEVICE(device, vkBeginCommandBuffer);
  auto end = VK_DEVICE(device, vkEndCommandBuffer);
  auto barrier = VK_DEVICE(device, vkCmdPipelineBarrier);
  auto clear = VK_DEVICE(device, vkCmdClearColorImage);
  auto submit = VK_DEVICE(device, vkQueueSubmit);
  auto waitFences = VK_DEVICE(device, vkWaitForFences);
  auto resetFences = VK_DEVICE(device, vkResetFences);

  VkCommandPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                   .queueFamilyIndex = device.family};
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  VkSemaphore acquired = VK_NULL_HANDLE;
  VkSemaphore rendered = VK_NULL_HANDLE;
  VkFence done = VK_NULL_HANDLE;
  VkSemaphoreCreateInfo semaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkResult result =
      VK_DEVICE(device, vkCreateCommandPool)(device.device, &poolInfo, nullptr, &pool);
  VkCommandBufferAllocateInfo allocateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                           .commandPool = pool,
                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                           .commandBufferCount = 1};
  if (result == VK_SUCCESS) {
    result = VK_DEVICE(device, vkAllocateCommandBuffers)(device.device, &allocateInfo, &commands);
  }
  if (result == VK_SUCCESS) {
    result =
        VK_DEVICE(device, vkCreateSemaphore)(device.device, &semaphoreInfo, nullptr, &acquired);
  }
  if (result == VK_SUCCESS) {
    result =
        VK_DEVICE(device, vkCreateSemaphore)(device.device, &semaphoreInfo, nullptr, &rendered);
  }
  if (result == VK_SUCCESS) {
    result = VK_DEVICE(device, vkCreateFence)(device.device, &fenceInfo, nullptr, &done);
  }
  int status = (result == VK_SUCCESS) ? 0 : fail("creating the frame's objects", result);

  // The window gets its size from the compositor shortly after it opens.
  Swapchain chain;
  for (int tries = 0; !status && (tries < 100); ++tries) {
    result = makeSwapchain(instance, physical, surface, device, chain);
    if (result != VK_NOT_READY) {
      break;
    }
    ::usleep(10000);
  }
  if (!status && (result != VK_SUCCESS)) {
    status = fail("making the swapchain", result);
  }

  std::vector<long long> intervals;
  uint32_t remade = 0;
  auto last = std::chrono::steady_clock::now();
  auto started = last;
  for (uint32_t frame = 0; !status && (frame < kFrames);) {
    uint32_t index = 0;
    result =
        acquire(device.device, chain.swapchain, 1'000'000'000ull, acquired, VK_NULL_HANDLE, &index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
      // The window changed size: the frame is drawn again at the new one.
      VK_DEVICE(device, vkDeviceWaitIdle)(device.device);
      if ((result = makeSwapchain(instance, physical, surface, device, chain)) != VK_SUCCESS) {
        status = fail("making the swapchain again", result);
      }
      ++remade;
      continue;
    }
    if ((result != VK_SUCCESS) && (result != VK_SUBOPTIMAL_KHR)) {
      status = fail("vkAcquireNextImageKHR", result);
      break;
    }

    // Undefined to transfer, cleared, then to presentation. A new color each frame: red and blue
    // sweep in opposite directions.
    float shade = static_cast<float>(frame) / kFrames;
    VkClearColorValue color{.float32 = {shade, 0.5f, 1.0f - shade, 1.0f}};
    VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier toTransfer{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = chain.images[index],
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
    clear(commands, chain.images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &whole);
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
    if ((result = submit(device.queue, 1, &submitInfo, done)) != VK_SUCCESS) {
      status = fail("vkQueueSubmit", result);
      break;
    }

    VkPresentInfoKHR presentInfo{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                 .waitSemaphoreCount = 1,
                                 .pWaitSemaphores = &rendered,
                                 .swapchainCount = 1,
                                 .pSwapchains = &chain.swapchain,
                                 .pImageIndices = &index};
    result = queuePresent(device.queue, &presentInfo);

    // The command buffer is reused, so its submission must be over before the next frame records.
    waitFences(device.device, 1, &done, VK_TRUE, UINT64_MAX);
    resetFences(device.device, 1, &done);
    if ((result != VK_SUCCESS) && (result != VK_ERROR_OUT_OF_DATE_KHR) &&
        (result != VK_SUBOPTIMAL_KHR)) {
      status = fail("vkQueuePresentKHR", result);
      break;
    }

    auto now = std::chrono::steady_clock::now();
    intervals.push_back(std::chrono::duration_cast<std::chrono::microseconds>(now - last).count());
    last = now;
    ++frame;
  }

  if (!intervals.empty()) {
    auto total = std::chrono::duration_cast<std::chrono::milliseconds>(last - started).count();
    std::sort(intervals.begin() + 1, intervals.end());
    auto middle = intervals[1 + (intervals.size() - 1) / 2];
    printf("%zu frames presented in %lld ms, the swapchain made again %u times; after the first, "
           "%lld to %lld us apart, median %lld us.\n",
           intervals.size(), static_cast<long long>(total), remade,
           static_cast<long long>(intervals.size() > 1 ? intervals[1] : intervals[0]),
           static_cast<long long>(intervals.back()), static_cast<long long>(middle));
  }

  VK_DEVICE(device, vkDeviceWaitIdle)(device.device);
  if (done) {
    VK_DEVICE(device, vkDestroyFence)(device.device, done, nullptr);
  }
  if (rendered) {
    VK_DEVICE(device, vkDestroySemaphore)(device.device, rendered, nullptr);
  }
  if (acquired) {
    VK_DEVICE(device, vkDestroySemaphore)(device.device, acquired, nullptr);
  }
  if (pool) {
    VK_DEVICE(device, vkDestroyCommandPool)(device.device, pool, nullptr);
  }
  if (chain.swapchain) {
    VK_DEVICE(device, vkDestroySwapchainKHR)(device.device, chain.swapchain, nullptr);
  }
  return status;
}

// The first device with a graphics queue that can present to the surface, and the frames. Returns
// the exit code.
int run(VkInstance instance, VkSurfaceKHR surface) {
  auto enumerate = VK_LOOKUP(instance, vkEnumeratePhysicalDevices);
  auto getQueueFamilies = VK_LOOKUP(instance, vkGetPhysicalDeviceQueueFamilyProperties);
  auto getSupport = VK_LOOKUP(instance, vkGetPhysicalDeviceSurfaceSupportKHR);

  uint32_t count = 0;
  enumerate(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> physicals(count);
  enumerate(instance, &count, physicals.data());
  for (auto physical : physicals) {
    uint32_t families = 0;
    getQueueFamilies(physical, &families, nullptr);
    std::vector<VkQueueFamilyProperties> properties(families);
    getQueueFamilies(physical, &families, properties.data());
    for (uint32_t family = 0; family < families; ++family) {
      VkBool32 supported = VK_FALSE;
      if (!(properties[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) ||
          (getSupport(physical, family, surface, &supported) != VK_SUCCESS) || !supported) {
        continue;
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
      Device device;
      device.family = family;
      if (auto result =
              VK_LOOKUP(instance, vkCreateDevice)(physical, &deviceInfo, nullptr, &device.device);
          result != VK_SUCCESS) {
        return fail("vkCreateDevice", result);
      }
      device.getDeviceProcAddr = VK_LOOKUP(instance, vkGetDeviceProcAddr);
      VK_DEVICE(device, vkGetDeviceQueue)(device.device, family, 0, &device.queue);
      auto status = present(instance, physical, surface, device);
      VK_DEVICE(device, vkDestroyDevice)(device.device, nullptr);
      return status;
    }
  }
  printf("No Vulkan device presents into windows.\n");
  return kNoWindows;
}
} // namespace

int main(int, char *[], char *[]) {
  auto *loader = dlopen("libvulkan.so.1", RTLD_NOW);
  if (!loader) {
    fprintf(stderr, "vkwindow: the Vulkan loader could not be opened: %s\n", dlerror());
    return 1;
  }
  getInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  if (!getInstanceProcAddr) {
    fprintf(stderr, "vkwindow: the loader has no vkGetInstanceProcAddr\n");
    return 1;
  }

  auto createInstance = VK_LOOKUP(VK_NULL_HANDLE, vkCreateInstance);
  VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                .pApplicationName = "vkwindow",
                                .apiVersion = VK_API_VERSION_1_1};
  const char *extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                              VK_DESKTOP_WINDOW_SURFACE_EXTENSION_NAME};
  VkInstanceCreateInfo instanceInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                    .pApplicationInfo = &application,
                                    .enabledExtensionCount = 2,
                                    .ppEnabledExtensionNames = extensions};
  VkInstance instance;
  if (auto result = createInstance(&instanceInfo, nullptr, &instance); result != VK_SUCCESS) {
    // No ICD, or none presenting into windows.
    if ((result == VK_ERROR_INCOMPATIBLE_DRIVER) || (result == VK_ERROR_EXTENSION_NOT_PRESENT)) {
      printf("Vulkan does not present into windows here (%d).\n", static_cast<int>(result));
      return kNoWindows;
    }
    return fail("vkCreateInstance", result);
  }
  auto destroyInstance = VK_LOOKUP(instance, vkDestroyInstance);

  // With no device, no window is opened, which would rearrange the screen for nothing.
  uint32_t devices = 0;
  VK_LOOKUP(instance, vkEnumeratePhysicalDevices)(instance, &devices, nullptr);
  if (!devices) {
    printf("No Vulkan device presents into windows.\n");
    destroyInstance(instance, nullptr);
    return kNoWindows;
  }

  // The window, and the channel the surface makes its connections through. The window's executor
  // is not run while the frames are drawn: the surface's connections are its own.
  desktop::base::Executor executor;
  desktop::window::Window window(executor);
  desktop::base::Channel channel;
  executor.spawn(openWindow(executor, window, channel));
  executor.run();
  int status = 1;
  if (!channel.valid()) {
    fprintf(stderr, "vkwindow: no window could be opened\n");
  } else {
    VkWindowSurfaceCreateInfoDESKTOP surfaceInfo{
        .sType = VK_STRUCTURE_TYPE_WINDOW_SURFACE_CREATE_INFO_DESKTOP,
        .window = static_cast<uint64_t>(channel.handle())};
    VkSurfaceKHR surface;
    if (auto result = VK_LOOKUP(instance, vkCreateWindowSurfaceDESKTOP)(instance, &surfaceInfo,
                                                                        nullptr, &surface);
        result != VK_SUCCESS) {
      status = fail("vkCreateWindowSurfaceDESKTOP", result);
    } else {
      status = run(instance, surface);
      VK_LOOKUP(instance, vkDestroySurfaceKHR)(instance, surface, nullptr);
    }
  }
  channel.reset();
  window.stop();
  executor.drain();
  window.close();
  destroyInstance(instance, nullptr);
  return status;
}
