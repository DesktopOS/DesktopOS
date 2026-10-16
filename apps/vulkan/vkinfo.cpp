/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   vkinfo
 *   Desktop Graphics Utilities
 **********************************************************/
#include <base/process.h>
#include <dlfcn.h>
#include <stdio.h>
#include <vector>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

// Reports the Vulkan devices and checks that one can execute work.
//
// The loader is opened at run time, as a drawing client would, so the program also runs on a
// machine with no ICD and says so. With a device it creates a logical device, submits an empty
// command buffer and waits on its fence, which crosses the whole guest-to-host path once.
//
// Exits 0 when the submission completed, 2 when there is no Vulkan device, and 1 on any failure.
namespace {
constexpr int kNoDevice = 2;

PFN_vkGetInstanceProcAddr getInstanceProcAddr;

template <typename Function> Function lookup(VkInstance instance, const char *name) {
  return reinterpret_cast<Function>(getInstanceProcAddr(instance, name));
}

#define VK_LOOKUP(instance, name) lookup<PFN_##name>(instance, #name)

int fail(const char *what, VkResult result) {
  fprintf(stderr, "vkinfo: %s failed: %d\n", what, static_cast<int>(result));
  return 1;
}

const char *typeName(VkPhysicalDeviceType type) {
  switch (type) {
  case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
    return "integrated";
  case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
    return "discrete";
  case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
    return "virtual";
  case VK_PHYSICAL_DEVICE_TYPE_CPU:
    return "cpu";
  default:
    return "other";
  }
}

// Creates a device on the first queue family with graphics, and runs one empty submission to
// completion.
int exercise(VkInstance instance, VkPhysicalDevice physical) {
  auto getQueueFamilies = VK_LOOKUP(instance, vkGetPhysicalDeviceQueueFamilyProperties);
  auto createDevice = VK_LOOKUP(instance, vkCreateDevice);
  auto getDeviceProcAddr = VK_LOOKUP(instance, vkGetDeviceProcAddr);

  uint32_t count = 0;
  getQueueFamilies(physical, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  getQueueFamilies(physical, &count, families.data());
  uint32_t family = count;
  for (uint32_t index = 0; index < count; ++index) {
    if (families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
      family = index;
      break;
    }
  }
  if (family == count) {
    fprintf(stderr, "vkinfo: no graphics queue family\n");
    return 1;
  }

  float priority = 1.0f;
  VkDeviceQueueCreateInfo queueInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                    .queueFamilyIndex = family,
                                    .queueCount = 1,
                                    .pQueuePriorities = &priority};
  VkDeviceCreateInfo deviceInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queueInfo};
  VkDevice device;
  if (auto result = createDevice(physical, &deviceInfo, nullptr, &device); result != VK_SUCCESS) {
    return fail("vkCreateDevice", result);
  }
  printf("Device created on queue family %u.\n", family);

  auto get = [&]<typename Function>(Function, const char *name) {
    return reinterpret_cast<Function>(getDeviceProcAddr(device, name));
  };
#define VK_DEVICE(name) get(PFN_##name{}, #name)
  auto destroyDevice = VK_DEVICE(vkDestroyDevice);
  auto getQueue = VK_DEVICE(vkGetDeviceQueue);
  auto createPool = VK_DEVICE(vkCreateCommandPool);
  auto destroyPool = VK_DEVICE(vkDestroyCommandPool);
  auto allocate = VK_DEVICE(vkAllocateCommandBuffers);
  auto begin = VK_DEVICE(vkBeginCommandBuffer);
  auto end = VK_DEVICE(vkEndCommandBuffer);
  auto createFence = VK_DEVICE(vkCreateFence);
  auto destroyFence = VK_DEVICE(vkDestroyFence);
  auto submit = VK_DEVICE(vkQueueSubmit);
  auto wait = VK_DEVICE(vkWaitForFences);
#undef VK_DEVICE

  VkQueue queue;
  getQueue(device, family, 0, &queue);

  auto status = 1;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkCommandPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .queueFamilyIndex = family};
  VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkCommandBuffer commands;
  VkCommandBufferAllocateInfo allocateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                           .commandBufferCount = 1};
  VkCommandBufferBeginInfo beginInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  VkSubmitInfo submitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &commands};
  VkResult result;
  if ((result = createPool(device, &poolInfo, nullptr, &pool)) != VK_SUCCESS) {
    fail("vkCreateCommandPool", result);
  } else if ((result = createFence(device, &fenceInfo, nullptr, &fence)) != VK_SUCCESS) {
    fail("vkCreateFence", result);
  } else if (allocateInfo.commandPool = pool;
             (result = allocate(device, &allocateInfo, &commands)) != VK_SUCCESS) {
    fail("vkAllocateCommandBuffers", result);
  } else if ((result = begin(commands, &beginInfo)) != VK_SUCCESS ||
             (result = end(commands)) != VK_SUCCESS) {
    fail("recording a command buffer", result);
  } else if ((result = submit(queue, 1, &submitInfo, fence)) != VK_SUCCESS) {
    fail("vkQueueSubmit", result);
  } else if ((result = wait(device, 1, &fence, VK_TRUE, 10'000'000'000ull)) != VK_SUCCESS) {
    fail("vkWaitForFences", result);
  } else {
    printf("A fenced submission completed.\n");
    status = 0;
  }

  if (fence) {
    destroyFence(device, fence, nullptr);
  }
  if (pool) {
    destroyPool(device, pool, nullptr);
  }
  destroyDevice(device, nullptr);
  return status;
}
} // namespace

int main(int, char *[], char *[]) {
  auto *loader = dlopen("libvulkan.so.1", RTLD_NOW);
  if (!loader) {
    fprintf(stderr, "vkinfo: the Vulkan loader could not be opened: %s\n", dlerror());
    return 1;
  }
  getInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  if (!getInstanceProcAddr) {
    fprintf(stderr, "vkinfo: the loader has no vkGetInstanceProcAddr\n");
    return 1;
  }

  auto createInstance = VK_LOOKUP(VK_NULL_HANDLE, vkCreateInstance);
  VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                .pApplicationName = "vkinfo",
                                .apiVersion = VK_API_VERSION_1_1};
  VkInstanceCreateInfo instanceInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                    .pApplicationInfo = &application};
  VkInstance instance;
  if (auto result = createInstance(&instanceInfo, nullptr, &instance); result != VK_SUCCESS) {
    // What the loader answers when no ICD could create an instance, which is how the Venus ICD
    // reports a machine without a Venus-capable GPU.
    if (result == VK_ERROR_INCOMPATIBLE_DRIVER) {
      printf("No Vulkan device.\n");
      return kNoDevice;
    }
    return fail("vkCreateInstance", result);
  }
  printf("Vulkan instance created.\n");

  auto enumerate = VK_LOOKUP(instance, vkEnumeratePhysicalDevices);
  auto properties = VK_LOOKUP(instance, vkGetPhysicalDeviceProperties);
  auto destroyInstance = VK_LOOKUP(instance, vkDestroyInstance);

  uint32_t count = 0;
  enumerate(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  enumerate(instance, &count, devices.data());
  printf("%u physical device(s).\n", count);
  for (auto device : devices) {
    VkPhysicalDeviceProperties about;
    properties(device, &about);
    printf("  %s (%s), Vulkan %u.%u.%u, driver %#x\n", about.deviceName, typeName(about.deviceType),
           VK_API_VERSION_MAJOR(about.apiVersion), VK_API_VERSION_MINOR(about.apiVersion),
           VK_API_VERSION_PATCH(about.apiVersion), about.driverVersion);
  }

  auto status = count ? exercise(instance, devices[0]) : kNoDevice;
  destroyInstance(instance, nullptr);
  return status;
}
