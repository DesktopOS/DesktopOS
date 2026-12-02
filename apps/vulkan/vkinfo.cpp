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
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <vector>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

// Reports the Vulkan devices and checks that one can execute work.
//
// The loader is opened at run time, as a drawing client would, so the program also runs on a
// machine with no ICD and says so. With a device it creates a logical device, submits an empty
// command buffer and waits on its fence, which crosses the whole guest-to-host path once. Where
// the device gives and takes semaphores as sync files, as RADV does, it then hands one from a
// submission on this device to a submission on a second device, as Chromium's GPU process hands
// work between ANGLE's device and Dawn's (library/gpu/README.md#sync-files).
//
// Where the instance offers VK_EXT_debug_utils, the driver's warnings and errors are printed: Mesa
// says why a call failed, and where, only to a messenger.
//
// Exits 0 when the submissions completed, 2 when there is no Vulkan device, and 1 on any failure.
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

// Whether the device gives and takes semaphores' payloads as sync files.
bool offersSyncFiles(VkInstance instance, VkPhysicalDevice physical) {
  auto extensions = VK_LOOKUP(instance, vkEnumerateDeviceExtensionProperties);
  auto semaphoreProperties = VK_LOOKUP(instance, vkGetPhysicalDeviceExternalSemaphoreProperties);
  uint32_t count = 0;
  extensions(physical, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> offered(count);
  extensions(physical, nullptr, &count, offered.data());
  bool found = false;
  for (const auto &extension : offered) {
    found = found || !strcmp(extension.extensionName, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
  }
  if (!found || !semaphoreProperties) {
    return false;
  }
  VkPhysicalDeviceExternalSemaphoreInfo info{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
      .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
  VkExternalSemaphoreProperties properties{.sType =
                                               VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
  semaphoreProperties(physical, &info, &properties);
  constexpr VkExternalSemaphoreFeatureFlags kBothWays =
      VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
  return (properties.externalSemaphoreFeatures & kBothWays) == kBothWays;
}

// One logical device with a graphics queue, an empty command buffer and a fence, and the calls
// made on them.
struct Device {
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  PFN_vkDestroyDevice destroyDevice = nullptr;
  PFN_vkDestroyCommandPool destroyPool = nullptr;
  PFN_vkDestroyFence destroyFence = nullptr;
  PFN_vkResetFences resetFences = nullptr;
  PFN_vkQueueSubmit submit = nullptr;
  PFN_vkWaitForFences wait = nullptr;
  PFN_vkCreateSemaphore createSemaphore = nullptr;
  PFN_vkDestroySemaphore destroySemaphore = nullptr;
  PFN_vkGetSemaphoreFdKHR getSemaphoreFd = nullptr;
  PFN_vkImportSemaphoreFdKHR importSemaphoreFd = nullptr;

  ~Device() {
    if (fence) {
      destroyFence(device, fence, nullptr);
    }
    if (pool) {
      destroyPool(device, pool, nullptr);
    }
    if (device) {
      destroyDevice(device, nullptr);
    }
  }

  // Submits the empty command buffer, waiting for `waitFor` and signaling `signal` if they are
  // given, and waits for its fence.
  VkResult run(VkSemaphore waitFor, VkSemaphore signal) {
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                      .waitSemaphoreCount = waitFor ? 1u : 0u,
                      .pWaitSemaphores = &waitFor,
                      .pWaitDstStageMask = &stage,
                      .commandBufferCount = 1,
                      .pCommandBuffers = &commands,
                      .signalSemaphoreCount = signal ? 1u : 0u,
                      .pSignalSemaphores = &signal};
    VkResult result;
    if ((result = resetFences(device, 1, &fence)) != VK_SUCCESS ||
        (result = submit(queue, 1, &info, fence)) != VK_SUCCESS) {
      return result;
    }
    return wait(device, 1, &fence, VK_TRUE, 10'000'000'000ull);
  }
};

// Opens a device on `family`, with sync file semaphores if `syncFiles`, and records an empty
// command buffer on it.
int openDevice(VkInstance instance, VkPhysicalDevice physical, uint32_t family, bool syncFiles,
               Device &opened) {
  auto createDevice = VK_LOOKUP(instance, vkCreateDevice);
  auto getDeviceProcAddr = VK_LOOKUP(instance, vkGetDeviceProcAddr);
  float priority = 1.0f;
  const char *extension = VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME;
  VkDeviceQueueCreateInfo queueInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                    .queueFamilyIndex = family,
                                    .queueCount = 1,
                                    .pQueuePriorities = &priority};
  VkDeviceCreateInfo deviceInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queueInfo,
                                .enabledExtensionCount = syncFiles ? 1u : 0u,
                                .ppEnabledExtensionNames = &extension};
  if (auto result = createDevice(physical, &deviceInfo, nullptr, &opened.device);
      result != VK_SUCCESS) {
    return fail("vkCreateDevice", result);
  }
  auto device = opened.device;
  auto get = [&]<typename Function>(Function, const char *name) {
    return reinterpret_cast<Function>(getDeviceProcAddr(device, name));
  };
#define VK_DEVICE(name) get(PFN_##name{}, #name)
  opened.destroyDevice = VK_DEVICE(vkDestroyDevice);
  opened.destroyPool = VK_DEVICE(vkDestroyCommandPool);
  opened.destroyFence = VK_DEVICE(vkDestroyFence);
  opened.resetFences = VK_DEVICE(vkResetFences);
  opened.submit = VK_DEVICE(vkQueueSubmit);
  opened.wait = VK_DEVICE(vkWaitForFences);
  opened.createSemaphore = VK_DEVICE(vkCreateSemaphore);
  opened.destroySemaphore = VK_DEVICE(vkDestroySemaphore);
  if (syncFiles) {
    opened.getSemaphoreFd = VK_DEVICE(vkGetSemaphoreFdKHR);
    opened.importSemaphoreFd = VK_DEVICE(vkImportSemaphoreFdKHR);
  }
  auto getQueue = VK_DEVICE(vkGetDeviceQueue);
  auto createPool = VK_DEVICE(vkCreateCommandPool);
  auto allocate = VK_DEVICE(vkAllocateCommandBuffers);
  auto begin = VK_DEVICE(vkBeginCommandBuffer);
  auto end = VK_DEVICE(vkEndCommandBuffer);
  auto createFence = VK_DEVICE(vkCreateFence);
#undef VK_DEVICE
  getQueue(device, family, 0, &opened.queue);

  VkCommandPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .queueFamilyIndex = family};
  VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkCommandBufferAllocateInfo allocateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                           .commandBufferCount = 1};
  VkCommandBufferBeginInfo beginInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  VkResult result;
  if ((result = createPool(device, &poolInfo, nullptr, &opened.pool)) != VK_SUCCESS) {
    return fail("vkCreateCommandPool", result);
  }
  if ((result = createFence(device, &fenceInfo, nullptr, &opened.fence)) != VK_SUCCESS) {
    return fail("vkCreateFence", result);
  }
  allocateInfo.commandPool = opened.pool;
  if ((result = allocate(device, &allocateInfo, &opened.commands)) != VK_SUCCESS) {
    return fail("vkAllocateCommandBuffers", result);
  }
  if ((result = begin(opened.commands, &beginInfo)) != VK_SUCCESS ||
      (result = end(opened.commands)) != VK_SUCCESS) {
    return fail("recording a command buffer", result);
  }
  return 0;
}

// A submission on `first` signals a semaphore whose payload is taken as a sync file, which must
// become readable, and a submission on `second` waits for it, imported into a semaphore there.
int handOver(Device &first, Device &second) {
  VkExportSemaphoreCreateInfo exportInfo{.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
                                         .handleTypes =
                                             VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
  VkSemaphoreCreateInfo exported{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
                                 .pNext = &exportInfo};
  VkSemaphoreCreateInfo plain{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VkSemaphore signaled = VK_NULL_HANDLE;
  VkSemaphore imported = VK_NULL_HANDLE;
  int descriptor = -1;
  auto status = 1;
  VkResult result;
  if ((result = first.createSemaphore(first.device, &exported, nullptr, &signaled)) != VK_SUCCESS ||
      (result = second.createSemaphore(second.device, &plain, nullptr, &imported)) != VK_SUCCESS) {
    fail("vkCreateSemaphore", result);
  } else if ((result = first.run(VK_NULL_HANDLE, signaled)) != VK_SUCCESS) {
    fail("a submission signaling a semaphore", result);
  } else {
    VkSemaphoreGetFdInfoKHR getInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
                                    .semaphore = signaled,
                                    .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    struct pollfd watch{};
    if ((result = first.getSemaphoreFd(first.device, &getInfo, &descriptor)) != VK_SUCCESS) {
      fail("vkGetSemaphoreFdKHR", result);
    } else if (watch = {descriptor, POLLIN, 0};
               (descriptor >= 0) && ((poll(&watch, 1, 10'000) != 1) || !(watch.revents & POLLIN))) {
      fprintf(stderr, "vkinfo: the sync file of a completed submission is not readable\n");
    } else {
      // The import takes the descriptor.
      VkImportSemaphoreFdInfoKHR importInfo{.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,
                                            .semaphore = imported,
                                            .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
                                            .handleType =
                                                VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
                                            .fd = descriptor};
      if ((result = second.importSemaphoreFd(second.device, &importInfo)) != VK_SUCCESS) {
        fail("vkImportSemaphoreFdKHR", result);
      } else if (descriptor = -1; (result = second.run(imported, VK_NULL_HANDLE)) != VK_SUCCESS) {
        fail("a submission waiting for an imported sync file", result);
      } else {
        printf("A sync file from one device's submission was waited for by another's.\n");
        status = 0;
      }
    }
  }
  if (descriptor >= 0) {
    close(descriptor);
  }
  if (signaled) {
    first.destroySemaphore(first.device, signaled, nullptr);
  }
  if (imported) {
    second.destroySemaphore(second.device, imported, nullptr);
  }
  return status;
}

// Creates a device on the first queue family with graphics, and runs one empty submission to
// completion; then, where the device offers them, hands a sync file to a second device.
int exercise(VkInstance instance, VkPhysicalDevice physical) {
  auto getQueueFamilies = VK_LOOKUP(instance, vkGetPhysicalDeviceQueueFamilyProperties);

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

  const bool syncFiles = offersSyncFiles(instance, physical);
  Device first;
  if (auto failed = openDevice(instance, physical, family, syncFiles, first)) {
    return failed;
  }
  printf("Device created on queue family %u.\n", family);
  if (auto result = first.run(VK_NULL_HANDLE, VK_NULL_HANDLE); result != VK_SUCCESS) {
    return fail("a fenced submission", result);
  }
  printf("A fenced submission completed.\n");

  if (!syncFiles) {
    printf("Sync files are not offered.\n");
    return 0;
  }
  Device second;
  if (auto failed = openDevice(instance, physical, family, syncFiles, second)) {
    return failed;
  }
  return handOver(first, second);
}
VKAPI_ATTR VkBool32 VKAPI_CALL report(VkDebugUtilsMessageSeverityFlagBitsEXT,
                                      VkDebugUtilsMessageTypeFlagsEXT,
                                      const VkDebugUtilsMessengerCallbackDataEXT *data, void *) {
  fprintf(stderr, "vkinfo: the driver says: %s: %s\n",
          data->pMessageIdName ? data->pMessageIdName : "", data->pMessage ? data->pMessage : "");
  return VK_FALSE;
}

// Whether the instance offers VK_EXT_debug_utils.
bool offersDebugUtils() {
  auto extensions = VK_LOOKUP(VK_NULL_HANDLE, vkEnumerateInstanceExtensionProperties);
  uint32_t count = 0;
  if (!extensions || (extensions(nullptr, &count, nullptr) != VK_SUCCESS)) {
    return false;
  }
  std::vector<VkExtensionProperties> offered(count);
  extensions(nullptr, &count, offered.data());
  for (uint32_t i = 0; i < count; i++) {
    if (!strcmp(offered[i].extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
      return true;
    }
  }
  return false;
}
} // namespace

int main(int, char *[], char *[]) {
  auto *loader = dlopen("libvulkan.so", RTLD_NOW);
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

  // Chained, the messenger also hears instance creation; made, it hears the rest.
  VkDebugUtilsMessengerCreateInfoEXT messengerInfo{
      .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
      .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
      .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                     VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                     VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
      .pfnUserCallback = report};
  const char *debugUtils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
  bool messages = offersDebugUtils();
  if (messages) {
    instanceInfo.pNext = &messengerInfo;
    instanceInfo.enabledExtensionCount = 1;
    instanceInfo.ppEnabledExtensionNames = &debugUtils;
  }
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

  VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
  auto createMessenger = VK_LOOKUP(instance, vkCreateDebugUtilsMessengerEXT);
  auto destroyMessenger = VK_LOOKUP(instance, vkDestroyDebugUtilsMessengerEXT);
  if (messages && createMessenger) {
    createMessenger(instance, &messengerInfo, nullptr, &messenger);
  }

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
  if (messenger && destroyMessenger) {
    destroyMessenger(instance, messenger, nullptr);
  }
  destroyInstance(instance, nullptr);
  return status;
}
