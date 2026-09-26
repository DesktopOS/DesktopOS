/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Vulkan drawing context
 *   Desktop Drawing Library
 **********************************************************/
#include <drawing/vulkan.h>
#include <skia/vulkan.h>

#include "include/gpu/graphite/ContextOptions.h"
#include "include/gpu/vk/VulkanBackendContext.h"
#include "include/gpu/vk/VulkanExtensions.h"
#include "include/gpu/vk/VulkanPreferredFeatures.h"
#include <cstring>
#include <dlfcn.h>
#include <vector>

namespace desktop::drawing {
namespace {
// The version asked of the instance and given to Skia as its maximum. Graphite requires 1.1, and
// Venus on MoltenVK reports no more.
constexpr uint32_t kApiVersion = VK_API_VERSION_1_1;

constexpr const char *kLoader = "libvulkan.so.1";
} // namespace

// The Vulkan objects under a Graphite context, destroyed after it.
class VulkanDevice {
public:
  ~VulkanDevice() {
    if (device && destroyDevice) {
      destroyDevice(device, nullptr);
    }
    if (instance && destroyInstance) {
      destroyInstance(instance, nullptr);
    }
    if (loader) {
      dlclose(loader);
    }
  }

  // Looks up an instance-level entry point, or a global one with a null instance.
  template <typename Function> Function instanceProc(const char *name) const {
    return reinterpret_cast<Function>(getInstanceProcAddr(instance, name));
  }

  void *loader = nullptr;
  PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
  PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
  PFN_vkDestroyInstance destroyInstance = nullptr;
  PFN_vkDestroyDevice destroyDevice = nullptr;

  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t queueFamily = 0;
  std::string name;

  // Referred to by the backend context, so kept for the device's life: Skia reads the extensions
  // and the enabled features' pNext chain, which points into `preferred`.
  skgpu::VulkanPreferredFeatures preferred;
  VkPhysicalDeviceFeatures2 features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  std::vector<const char *> instanceExtensions;
  std::vector<const char *> deviceExtensions;
  skgpu::VulkanExtensions extensions;
};

namespace {
// Creates the instance, chooses a device and creates it with what Skia asks for. False with `why`
// set on any failure; the device is then left partly built for its destructor to release.
bool open(VulkanDevice &device, std::string &why) {
  device.loader = dlopen(kLoader, RTLD_NOW | RTLD_LOCAL);
  if (!device.loader) {
    why = std::string("the Vulkan loader could not be opened: ") + dlerror();
    return false;
  }

  device.getInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(device.loader, "vkGetInstanceProcAddr"));
  if (!device.getInstanceProcAddr) {
    why = "the Vulkan loader has no vkGetInstanceProcAddr";
    return false;
  }

  auto enumerateVersion =
      device.instanceProc<PFN_vkEnumerateInstanceVersion>("vkEnumerateInstanceVersion");
  uint32_t loaderVersion = VK_API_VERSION_1_0;
  if (!enumerateVersion || enumerateVersion(&loaderVersion) != VK_SUCCESS ||
      loaderVersion < kApiVersion) {
    why = "the Vulkan loader does not support Vulkan 1.1";
    return false;
  }

  device.preferred.init(kApiVersion);

  auto enumerateInstanceExtensions =
      device.instanceProc<PFN_vkEnumerateInstanceExtensionProperties>(
          "vkEnumerateInstanceExtensionProperties");
  uint32_t count = 0;
  enumerateInstanceExtensions(nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> available(count);
  enumerateInstanceExtensions(nullptr, &count, available.data());
  device.preferred.addToInstanceExtensions(available.data(), available.size(),
                                           device.instanceExtensions);

  auto createInstance = device.instanceProc<PFN_vkCreateInstance>("vkCreateInstance");
  VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                .pApplicationName = "DesktopOS",
                                .pEngineName = "Skia Graphite",
                                .apiVersion = kApiVersion};
  VkInstanceCreateInfo instanceInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                    .pApplicationInfo = &application,
                                    .enabledExtensionCount =
                                        static_cast<uint32_t>(device.instanceExtensions.size()),
                                    .ppEnabledExtensionNames = device.instanceExtensions.data()};
  if (auto result = createInstance(&instanceInfo, nullptr, &device.instance);
      result != VK_SUCCESS) {
    why = result == VK_ERROR_INCOMPATIBLE_DRIVER
              ? "there is no Vulkan device"
              : "creating a Vulkan instance failed with " + std::to_string(result);
    device.instance = VK_NULL_HANDLE;
    return false;
  }

  device.destroyInstance = device.instanceProc<PFN_vkDestroyInstance>("vkDestroyInstance");
  device.getDeviceProcAddr = device.instanceProc<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");

  auto enumerateDevices =
      device.instanceProc<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
  auto properties =
      device.instanceProc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
  auto queueFamilies = device.instanceProc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
      "vkGetPhysicalDeviceQueueFamilyProperties");
  auto enumerateDeviceExtensions = device.instanceProc<PFN_vkEnumerateDeviceExtensionProperties>(
      "vkEnumerateDeviceExtensionProperties");
  auto getFeatures =
      device.instanceProc<PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2");
  auto createDevice = device.instanceProc<PFN_vkCreateDevice>("vkCreateDevice");

  count = 0;
  enumerateDevices(device.instance, &count, nullptr);
  std::vector<VkPhysicalDevice> physicals(count);
  enumerateDevices(device.instance, &count, physicals.data());

  // The first device of Vulkan 1.1 or later with a graphics queue.
  for (auto candidate : physicals) {
    VkPhysicalDeviceProperties about;
    properties(candidate, &about);
    if (about.apiVersion < kApiVersion) {
      continue;
    }

    uint32_t familyCount = 0;
    queueFamilies(candidate, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    queueFamilies(candidate, &familyCount, families.data());
    for (uint32_t index = 0; index < familyCount; ++index) {
      if (families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
        device.physical = candidate;
        device.queueFamily = index;
        device.name = about.deviceName;
        break;
      }
    }

    if (device.physical) {
      break;
    }
  }

  if (!device.physical) {
    why = count ? "no Vulkan 1.1 device has a graphics queue" : "there is no Vulkan device";
    return false;
  }

  count = 0;
  enumerateDeviceExtensions(device.physical, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> deviceAvailable(count);
  enumerateDeviceExtensions(device.physical, nullptr, &count, deviceAvailable.data());

  device.preferred.addFeaturesToQuery(deviceAvailable.data(), deviceAvailable.size(),
                                      device.features);
  getFeatures(device.physical, &device.features);
  device.preferred.addFeaturesToEnable(device.deviceExtensions, device.features);

  float priority = 1.0f;
  VkDeviceQueueCreateInfo queueInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                    .queueFamilyIndex = device.queueFamily,
                                    .queueCount = 1,
                                    .pQueuePriorities = &priority};
  VkDeviceCreateInfo deviceInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &device.features,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queueInfo,
                                .enabledExtensionCount =
                                    static_cast<uint32_t>(device.deviceExtensions.size()),
                                .ppEnabledExtensionNames = device.deviceExtensions.data()};
  if (auto result = createDevice(device.physical, &deviceInfo, nullptr, &device.device);
      result != VK_SUCCESS) {
    why = "creating a Vulkan device failed with " + std::to_string(result);
    device.device = VK_NULL_HANDLE;
    return false;
  }

  device.destroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(
      device.getDeviceProcAddr(device.device, "vkDestroyDevice"));
  auto getQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(
      device.getDeviceProcAddr(device.device, "vkGetDeviceQueue"));
  getQueue(device.device, device.queueFamily, 0, &device.queue);
  return true;
}
} // namespace

std::unique_ptr<VulkanContext> VulkanContext::create(std::string &why) {
  auto device = std::make_unique<VulkanDevice>();
  if (!open(*device, why)) {
    return nullptr;
  }

  auto getInstanceProcAddr = device->getInstanceProcAddr;
  auto getDeviceProcAddr = device->getDeviceProcAddr;
  skgpu::VulkanGetProc getProc = [getInstanceProcAddr, getDeviceProcAddr](
                                     const char *name, VkInstance instance, VkDevice handle) {
    return handle ? getDeviceProcAddr(handle, name) : getInstanceProcAddr(instance, name);
  };

  device->extensions.init(getProc, device->instance, device->physical,
                          device->instanceExtensions.size(), device->instanceExtensions.data(),
                          device->deviceExtensions.size(), device->deviceExtensions.data());

  skgpu::VulkanBackendContext backend;
  backend.fInstance = device->instance;
  backend.fPhysicalDevice = device->physical;
  backend.fDevice = device->device;
  backend.fQueue = device->queue;
  backend.fGraphicsQueueIndex = device->queueFamily;
  backend.fMaxAPIVersion = kApiVersion;
  backend.fVkExtensions = &device->extensions;
  backend.fDeviceFeatures2 = &device->features;
  backend.fGetProc = getProc;
  backend.fMemoryAllocator = desktop::skia::makeVulkanMemoryAllocator(backend);
  if (!backend.fMemoryAllocator) {
    why = "Skia's Vulkan memory allocator could not be created";
    return nullptr;
  }

  skgpu::graphite::ContextOptions options;
  auto graphite = desktop::skia::makeGraphiteContext(backend, options);
  if (!graphite) {
    why = "Skia could not make a Graphite context on " + device->name;
    return nullptr;
  }

  return std::unique_ptr<VulkanContext>(new VulkanContext(std::move(device), std::move(graphite)));
}

VulkanContext::VulkanContext(std::unique_ptr<VulkanDevice> device,
                             std::unique_ptr<skgpu::graphite::Context> graphite)
    : device_(std::move(device)), graphite_(std::move(graphite)) {}

VulkanContext::~VulkanContext() {
  // Waits for the GPU and frees Skia's resources while the device still exists.
  if (graphite_) {
    graphite_->submit(skgpu::graphite::SyncToCpu::kYes);
    graphite_.reset();
  }
}

const std::string &VulkanContext::deviceName() const { return device_->name; }

bool VulkanContext::readPixels(skgpu::graphite::Recorder &recorder, SkSurface &surface,
                               const SkPixmap &into) {
  if ((into.width() != surface.width()) || (into.height() != surface.height())) {
    return false;
  }

  auto recording = recorder.snap();
  if (!recording) {
    return false;
  }

  skgpu::graphite::InsertRecordingInfo info;
  info.fRecording = recording.get();
  if (graphite_->insertRecording(info) != skgpu::graphite::InsertStatus::kSuccess) {
    return false;
  }

  struct Read {
    const SkPixmap *into;
    bool done = false;
    bool copied = false;
  } read{&into};

  graphite_->asyncRescaleAndReadPixels(
      &surface, into.info(), SkIRect::MakeWH(into.width(), into.height()),
      SkImage::RescaleGamma::kSrc, SkImage::RescaleMode::kNearest,
      [](SkImage::ReadPixelsContext opaque,
         std::unique_ptr<const SkImage::AsyncReadResult> result) {
        auto &read = *static_cast<Read *>(opaque);
        read.done = true;
        if (!result || result->count() != 1) {
          return;
        }

        auto *source = static_cast<const uint8_t *>(result->data(0));
        auto rowBytes = static_cast<size_t>(read.into->width()) * read.into->info().bytesPerPixel();
        for (int y = 0; y < read.into->height(); ++y) {
          std::memcpy(read.into->writable_addr(0, y), source + y * result->rowBytes(0), rowBytes);
        }
        read.copied = true;
      },
      &read);

  // Submitting with a CPU sync waits for the GPU and runs the callback.
  graphite_->submit(skgpu::graphite::SyncToCpu::kYes);
  return read.done && read.copied;
}
} // namespace desktop::drawing
