/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Vulkan drawing context
 *   Desktop Drawing Library
 **********************************************************/
#include <drawing/vulkan.h>
#include <skia/vulkan.h>

#include "include/core/SkColorSpace.h"
#include "include/gpu/MutableTextureState.h"
#include "include/gpu/graphite/BackendTexture.h"
#include "include/gpu/graphite/ContextOptions.h"
#include "include/gpu/graphite/Recording.h"
#include "include/gpu/graphite/Surface.h"
#include "include/gpu/graphite/vk/VulkanGraphiteTypes.h"
#include "include/gpu/vk/VulkanBackendContext.h"
#include "include/gpu/vk/VulkanExtensions.h"
#include "include/gpu/vk/VulkanMutableTextureState.h"
#include "include/gpu/vk/VulkanPreferredFeatures.h"
#include <algorithm>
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
    // Skia warns on stderr when instance extensions were chosen but no device's features were,
    // which is every creation that finds no device. Finishing the sequence with nothing to query
    // keeps a machine without Vulkan quiet.
    if (choseInstanceExtensions && !choseFeatures) {
      preferred.addFeaturesToQuery(nullptr, 0, features);
      preferred.addFeaturesToEnable(deviceExtensions, features);
    }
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

  // Whether VK_KHR_display and VK_KHR_swapchain are enabled, so VulkanDisplay can present, or why
  // they are not.
  bool presentable = false;
  std::string unpresentable = "the context was made for drawing offscreen";

  // Referred to by the backend context, so kept for the device's life: Skia reads the extensions
  // and the enabled features' pNext chain, which points into `preferred`.
  skgpu::VulkanPreferredFeatures preferred;
  VkPhysicalDeviceFeatures2 features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  std::vector<const char *> instanceExtensions;
  std::vector<const char *> deviceExtensions;
  skgpu::VulkanExtensions extensions;
  bool choseInstanceExtensions = false;
  bool choseFeatures = false;
};

namespace {
bool offers(const std::vector<VkExtensionProperties> &available, const char *name) {
  return std::any_of(available.begin(), available.end(), [name](const auto &extension) {
    return !std::strcmp(extension.extensionName, name);
  });
}

// Adds `name` to `enabled` unless Skia already asked for it.
void enable(std::vector<const char *> &enabled, const char *name) {
  if (std::none_of(enabled.begin(), enabled.end(),
                   [name](const char *already) { return !std::strcmp(already, name); })) {
    enabled.push_back(name);
  }
}

// Creates the instance, chooses a device and creates it with what Skia asks for, and for the
// display if `use` says so. False with `why` set on any failure; the device is then left partly
// built for its destructor to release.
bool open(VulkanDevice &device, VulkanContext::Use use, std::string &why) {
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
  device.choseInstanceExtensions = true;

  // The display is optional: without the extensions the context still draws offscreen, and
  // VulkanDisplay::open says why it cannot present.
  auto display = false;
  if (use == VulkanContext::Use::kDisplay) {
    display = offers(available, VK_KHR_SURFACE_EXTENSION_NAME) &&
              offers(available, VK_KHR_DISPLAY_EXTENSION_NAME);
    if (display) {
      enable(device.instanceExtensions, VK_KHR_SURFACE_EXTENSION_NAME);
      enable(device.instanceExtensions, VK_KHR_DISPLAY_EXTENSION_NAME);
    } else {
      device.unpresentable = "the Vulkan loader offers no VK_KHR_display";
    }
  }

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

  auto displays = display ? device.instanceProc<PFN_vkGetPhysicalDeviceDisplayPropertiesKHR>(
                                "vkGetPhysicalDeviceDisplayPropertiesKHR")
                          : nullptr;
  auto hasDisplay = [&](VkPhysicalDevice candidate) {
    uint32_t found = 0;
    return displays && (displays(candidate, &found, nullptr) == VK_SUCCESS) && found;
  };

  // The first device of Vulkan 1.1 or later with a graphics queue, preferring one with a display
  // when the display was asked for.
  auto choose = [&](bool needDisplay) {
    for (auto candidate : physicals) {
      VkPhysicalDeviceProperties about;
      properties(candidate, &about);
      if ((about.apiVersion < kApiVersion) || (needDisplay && !hasDisplay(candidate))) {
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
          return;
        }
      }
    }
  };
  if (display) {
    choose(true);
  }
  if (!device.physical) {
    choose(false);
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
  device.choseFeatures = true;

  if (display) {
    if (offers(deviceAvailable, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
      enable(device.deviceExtensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
      device.presentable = true;
    } else {
      device.unpresentable = device.name + " offers no VK_KHR_swapchain";
    }
  }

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

std::unique_ptr<VulkanContext> VulkanContext::create(std::string &why, Use use) {
  auto device = std::make_unique<VulkanDevice>();
  if (!open(*device, use, why)) {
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

// The Vulkan side of a VulkanDisplay: the surface on the display's plane, the swapchain, and each
// image with the Graphite surface that draws on it.
struct VulkanSwapchain {
  struct Image {
    VkImage image = VK_NULL_HANDLE;
    // Signaled by the frame's rendering and waited on by its present. One per image rather than
    // per frame: a present holds it until the image is acquired again.
    VkSemaphore rendered = VK_NULL_HANDLE;
    sk_sp<SkSurface> surface;
  };

  // What Graphite's finished callback does for a frame: destroy the semaphore its acquisition
  // signaled, and record how long it took on the GPU. A new semaphore is made for each acquire, as
  // Skia's own window code does, so none is reused while a wait on it may still be pending.
  struct Release {
    VkDevice device;
    PFN_vkDestroySemaphore destroySemaphore;
    VkSemaphore semaphore;
    VulkanDisplay::FinishedFrames *finished;
  };

  // Written only by the finished callbacks, which Graphite runs on this thread.
  VulkanDisplay::FinishedFrames finished;
  bool timed = false;

  VulkanDevice &device;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  std::vector<Image> images;

  // The image acquired and not yet presented, and the semaphore its acquisition signals.
  int current = -1;
  VkSemaphore acquired = VK_NULL_HANDLE;

  PFN_vkDestroySurfaceKHR destroySurface = nullptr;
  PFN_vkCreateSwapchainKHR createSwapchain = nullptr;
  PFN_vkDestroySwapchainKHR destroySwapchain = nullptr;
  PFN_vkGetSwapchainImagesKHR getImages = nullptr;
  PFN_vkAcquireNextImageKHR acquireNextImage = nullptr;
  PFN_vkQueuePresentKHR queuePresent = nullptr;
  PFN_vkCreateSemaphore createSemaphore = nullptr;
  PFN_vkDestroySemaphore destroySemaphore = nullptr;
  PFN_vkDeviceWaitIdle waitIdle = nullptr;

  explicit VulkanSwapchain(VulkanDevice &device) : device(device) {}

  // Everything the swapchain made. The caller has already waited for the GPU.
  ~VulkanSwapchain() {
    for (auto &image : images) {
      image.surface.reset();
      if (image.rendered) {
        destroySemaphore(device.device, image.rendered, nullptr);
      }
    }
    if (acquired) {
      destroySemaphore(device.device, acquired, nullptr);
    }
    if (swapchain) {
      destroySwapchain(device.device, swapchain, nullptr);
    }
    if (surface) {
      destroySurface(device.instance, surface, nullptr);
    }
  }

  template <typename Function> Function deviceProc(const char *name) const {
    return reinterpret_cast<Function>(device.getDeviceProcAddr(device.device, name));
  }

  VkSemaphore makeSemaphore() const {
    VkSemaphoreCreateInfo info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    return createSemaphore(device.device, &info, nullptr, &semaphore) == VK_SUCCESS
               ? semaphore
               : VK_NULL_HANDLE;
  }

  // Waits for the GPU before destroying the acquire semaphore, for a frame that failed with its
  // acquisition's signal possibly still pending.
  void abandonFrame() {
    waitIdle(device.device);
    if (acquired) {
      destroySemaphore(device.device, acquired, nullptr);
      acquired = VK_NULL_HANDLE;
    }
    current = -1;
  }
};

VulkanDisplay::VulkanDisplay(VulkanContext &context, SkISize size)
    : context_(context), size_(size) {}

std::unique_ptr<VulkanDisplay> VulkanDisplay::open(VulkanContext &context, std::string &why) {
  auto &device = *context.device_;
  if (!device.presentable) {
    why = device.unpresentable;
    return nullptr;
  }

  auto getDisplays = device.instanceProc<PFN_vkGetPhysicalDeviceDisplayPropertiesKHR>(
      "vkGetPhysicalDeviceDisplayPropertiesKHR");
  auto getModes =
      device.instanceProc<PFN_vkGetDisplayModePropertiesKHR>("vkGetDisplayModePropertiesKHR");
  auto createPlaneSurface =
      device.instanceProc<PFN_vkCreateDisplayPlaneSurfaceKHR>("vkCreateDisplayPlaneSurfaceKHR");
  auto getSupport = device.instanceProc<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(
      "vkGetPhysicalDeviceSurfaceSupportKHR");
  auto getCapabilities = device.instanceProc<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
      "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
  auto getFormats = device.instanceProc<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(
      "vkGetPhysicalDeviceSurfaceFormatsKHR");

  // The first display and its first mode: DesktopOS offers one of each.
  uint32_t count = 1;
  VkDisplayPropertiesKHR display{};
  if ((getDisplays(device.physical, &count, &display) < 0) || !count) {
    why = "there is no Vulkan display";
    return nullptr;
  }
  count = 1;
  VkDisplayModePropertiesKHR mode{};
  if ((getModes(device.physical, display.display, &count, &mode) < 0) || !count) {
    why = "the display has no mode";
    return nullptr;
  }

  auto swapchain = std::make_unique<VulkanSwapchain>(device);
  swapchain->destroySurface = device.instanceProc<PFN_vkDestroySurfaceKHR>("vkDestroySurfaceKHR");
  swapchain->createSwapchain =
      swapchain->deviceProc<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR");
  swapchain->destroySwapchain =
      swapchain->deviceProc<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR");
  swapchain->getImages =
      swapchain->deviceProc<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
  swapchain->acquireNextImage =
      swapchain->deviceProc<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR");
  swapchain->queuePresent = swapchain->deviceProc<PFN_vkQueuePresentKHR>("vkQueuePresentKHR");
  swapchain->createSemaphore = swapchain->deviceProc<PFN_vkCreateSemaphore>("vkCreateSemaphore");
  swapchain->destroySemaphore = swapchain->deviceProc<PFN_vkDestroySemaphore>("vkDestroySemaphore");
  swapchain->waitIdle = swapchain->deviceProc<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle");
  swapchain->timed = context.graphite().supportedGpuStats() & skgpu::GpuStatsFlags::kElapsedTime;

  auto extent = mode.parameters.visibleRegion;
  VkDisplaySurfaceCreateInfoKHR surfaceInfo{.sType =
                                                VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
                                            .displayMode = mode.displayMode,
                                            .planeIndex = 0,
                                            .planeStackIndex = 0,
                                            .transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
                                            .globalAlpha = 1.0f,
                                            .alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
                                            .imageExtent = extent};
  if (auto result = createPlaneSurface(device.instance, &surfaceInfo, nullptr, &swapchain->surface);
      result != VK_SUCCESS) {
    swapchain->surface = VK_NULL_HANDLE;
    why = "creating the display's surface failed with " + std::to_string(result);
    return nullptr;
  }

  // Graphite submits on the one queue it was given, so that queue presents too.
  VkBool32 supported = VK_FALSE;
  getSupport(device.physical, device.queueFamily, swapchain->surface, &supported);
  if (!supported) {
    why = "the graphics queue cannot present to the display";
    return nullptr;
  }

  VkSurfaceCapabilitiesKHR capabilities;
  getCapabilities(device.physical, swapchain->surface, &capabilities);
  if (capabilities.currentExtent.width != UINT32_MAX) {
    extent = capabilities.currentExtent;
  }

  // What Graphite needs of a render target, and what else it can use when offered: an input
  // attachment for blending that reads the destination, and sampling.
  VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if ((capabilities.supportedUsageFlags & usage) != usage) {
    why = "the display's images cannot be Graphite render targets";
    return nullptr;
  }
  usage |= capabilities.supportedUsageFlags &
           (VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);

  count = 0;
  getFormats(device.physical, swapchain->surface, &count, nullptr);
  std::vector<VkSurfaceFormatKHR> formats(count);
  getFormats(device.physical, swapchain->surface, &count, formats.data());
  auto format = std::find_if(formats.begin(), formats.end(), [](const auto &offered) {
    return offered.format == VK_FORMAT_B8G8R8A8_UNORM;
  });
  if (format == formats.end()) {
    why = "the display offers no B8G8R8A8_UNORM format";
    return nullptr;
  }

  auto imageCount = std::max(capabilities.minImageCount, 2u);
  if (capabilities.maxImageCount) {
    imageCount = std::min(imageCount, capabilities.maxImageCount);
  }

  VkSwapchainCreateInfoKHR swapchainInfo{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                         .surface = swapchain->surface,
                                         .minImageCount = imageCount,
                                         .imageFormat = format->format,
                                         .imageColorSpace = format->colorSpace,
                                         .imageExtent = extent,
                                         .imageArrayLayers = 1,
                                         .imageUsage = usage,
                                         .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                         .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
                                         .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                                         .presentMode = VK_PRESENT_MODE_FIFO_KHR,
                                         .clipped = VK_TRUE};
  if (auto result =
          swapchain->createSwapchain(device.device, &swapchainInfo, nullptr, &swapchain->swapchain);
      result != VK_SUCCESS) {
    swapchain->swapchain = VK_NULL_HANDLE;
    why = "creating the swapchain failed with " + std::to_string(result);
    return nullptr;
  }

  count = 0;
  swapchain->getImages(device.device, swapchain->swapchain, &count, nullptr);
  std::vector<VkImage> images(count);
  swapchain->getImages(device.device, swapchain->swapchain, &count, images.data());

  // The display owns the swapchain from here, so a failure below destroys the image surfaces before
  // the recorder they were made with.
  auto size = SkISize::Make(static_cast<int>(extent.width), static_cast<int>(extent.height));
  auto result = std::unique_ptr<VulkanDisplay>(new VulkanDisplay(context, size));
  result->recorder_ = context.graphite().makeRecorder();
  result->swapchain_ = std::move(swapchain);
  if (!result->recorder_) {
    why = "Graphite made no recorder";
    return nullptr;
  }

  // Swapchain images are linear on DesktopOS, but that is the driver's arrangement with the
  // display: the application sees an optimally tiled image, as on any other platform.
  skgpu::graphite::VulkanTextureInfo textureInfo(
      VK_SAMPLE_COUNT_1_BIT, skgpu::Mipmapped::kNo, 0, format->format, VK_IMAGE_TILING_OPTIMAL,
      usage, VK_SHARING_MODE_EXCLUSIVE, VK_IMAGE_ASPECT_COLOR_BIT, {});
  auto &owned = *result->swapchain_;
  for (auto image : images) {
    owned.images.push_back({.image = image, .rendered = owned.makeSemaphore()});
    auto &entry = owned.images.back();
    if (!entry.rendered) {
      why = "creating a semaphore failed";
      return nullptr;
    }

    // Undefined until the first frame drawn on it; Graphite tracks the layout from then on.
    auto texture = skgpu::graphite::BackendTextures::MakeVulkan(
        size, textureInfo, VK_IMAGE_LAYOUT_UNDEFINED, device.queueFamily, image, {});
    entry.surface =
        SkSurfaces::WrapBackendTexture(result->recorder_.get(), texture, nullptr, nullptr);
    if (!entry.surface) {
      why = "Graphite could not draw on the display's images";
      return nullptr;
    }
  }

  return result;
}

VulkanDisplay::~VulkanDisplay() {
  // The finished callbacks destroy the acquire semaphores, and the swapchain's own objects must not
  // be in use, so everything submitted finishes first.
  context_.graphite().submit(skgpu::graphite::SyncToCpu::kYes);
  if (swapchain_) {
    swapchain_->waitIdle(context_.device_->device);
  }
  swapchain_.reset();
  recorder_.reset();
}

uint32_t VulkanDisplay::imageCount() const {
  return static_cast<uint32_t>(swapchain_->images.size());
}

bool VulkanDisplay::timesFrames() const { return swapchain_->timed; }

VulkanDisplay::FinishedFrames VulkanDisplay::finishedFrames() const { return swapchain_->finished; }

SkSurface *VulkanDisplay::acquire() {
  auto &swapchain = *swapchain_;
  if (swapchain.current >= 0) {
    return nullptr;
  }

  swapchain.acquired = swapchain.makeSemaphore();
  if (!swapchain.acquired) {
    return nullptr;
  }

  uint32_t index = 0;
  auto result = swapchain.acquireNextImage(context_.device_->device, swapchain.swapchain,
                                           UINT64_MAX, swapchain.acquired, VK_NULL_HANDLE, &index);
  if ((result != VK_SUCCESS) && (result != VK_SUBOPTIMAL_KHR)) {
    // Nothing was acquired, so nothing will signal the semaphore.
    swapchain.destroySemaphore(context_.device_->device, swapchain.acquired, nullptr);
    swapchain.acquired = VK_NULL_HANDLE;
    return nullptr;
  }

  swapchain.current = static_cast<int>(index);
  return swapchain.images[index].surface.get();
}

bool VulkanDisplay::present() {
  auto &swapchain = *swapchain_;
  auto &device = *context_.device_;
  if (swapchain.current < 0) {
    return false;
  }

  auto &image = swapchain.images[swapchain.current];
  auto recording = recorder_->snap();
  if (!recording) {
    swapchain.abandonFrame();
    return false;
  }

  // Wait for the acquisition, draw, move the image to the layout the display reads, and signal the
  // present's semaphore.
  skgpu::graphite::InsertRecordingInfo info;
  info.fRecording = recording.get();
  info.fTargetSurface = image.surface.get();
  auto presentState =
      skgpu::MutableTextureStates::MakeVulkan(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, device.queueFamily);
  info.fTargetTextureState = &presentState;
  auto wait = desktop::skia::makeVulkanSemaphore(swapchain.acquired);
  info.fNumWaitSemaphores = 1;
  info.fWaitSemaphores = &wait;
  auto signal = desktop::skia::makeVulkanSemaphore(image.rendered);
  info.fNumSignalSemaphores = 1;
  info.fSignalSemaphores = &signal;

  // Graphite calls this whether the recording ran or failed, so the semaphore is always released.
  // Timing needs the recording to be the only one in its submission, which it is: it is submitted
  // below on its own.
  if (swapchain.timed) {
    info.fGpuStatsFlags = skgpu::GpuStatsFlags::kElapsedTime;
  }
  info.fFinishedContext = new VulkanSwapchain::Release{device.device, swapchain.destroySemaphore,
                                                       swapchain.acquired, &swapchain.finished};
  info.fFinishedWithStatsProc = [](skgpu::graphite::GpuFinishedContext context,
                                   skgpu::CallbackResult result, const skgpu::GpuStats &stats) {
    auto *release = static_cast<VulkanSwapchain::Release *>(context);
    release->destroySemaphore(release->device, release->semaphore, nullptr);
    if (result == skgpu::CallbackResult::kSuccess) {
      ++release->finished->count;
      release->finished->lastGpuNanoseconds = stats.elapsedTime;
    }
    delete release;
  };
  swapchain.acquired = VK_NULL_HANDLE;

  auto index = static_cast<uint32_t>(swapchain.current);
  swapchain.current = -1;
  auto inserted =
      context_.graphite().insertRecording(info) == skgpu::graphite::InsertStatus::kSuccess;
  if (!context_.graphite().submit() || !inserted) {
    // The image stays acquired from Vulkan's point of view, and without the render semaphore
    // signaled it cannot be presented.
    return false;
  }

  VkPresentInfoKHR presentInfo{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                               .waitSemaphoreCount = 1,
                               .pWaitSemaphores = &image.rendered,
                               .swapchainCount = 1,
                               .pSwapchains = &swapchain.swapchain,
                               .pImageIndices = &index};
  auto result = swapchain.queuePresent(device.queue, &presentInfo);

  // Graphite learns of finished work only when asked, which is when the acquire semaphores are
  // released.
  context_.graphite().checkAsyncWorkCompletion();
  return (result == VK_SUCCESS) || (result == VK_SUBOPTIMAL_KHR);
}
} // namespace desktop::drawing
