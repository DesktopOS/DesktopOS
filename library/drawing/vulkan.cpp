/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include "include/gpu/graphite/Image.h"
#include "include/gpu/graphite/ImageProvider.h"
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
#include <list>
#include <optional>
#include <unordered_map>
#include <vector>

namespace desktop::drawing {
namespace {
// The version asked of the instance and given to Skia as its maximum. Graphite requires 1.1, and
// Venus on MoltenVK reports no more.
constexpr uint32_t kApiVersion = VK_API_VERSION_1_1;

constexpr const char *kLoader = "libvulkan.so";

// The format of an image of `texels`, A2R10G10B10 for pixels in `tenBits`, and its name, for what
// is said of it.
VkFormat formatOf(Texels texels, bool tenBits, std::string &name) {
  switch (texels) {
  case Texels::kPixels:
    break;
  case Texels::kOne8:
    name = "R8_UNORM";
    return VK_FORMAT_R8_UNORM;
  case Texels::kTwo8:
    name = "R8G8_UNORM";
    return VK_FORMAT_R8G8_UNORM;
  case Texels::kOne16:
    name = "R16_UNORM";
    return VK_FORMAT_R16_UNORM;
  case Texels::kTwo16:
    name = "R16G16_UNORM";
    return VK_FORMAT_R16G16_UNORM;
  }
  name = tenBits ? "A2R10G10B10_UNORM_PACK32" : "B8G8R8A8_UNORM";
  return tenBits ? VK_FORMAT_A2R10G10B10_UNORM_PACK32 : VK_FORMAT_B8G8R8A8_UNORM;
}

} // namespace

// Uploads each image drawn on a recorder that is not already on the GPU, once, and draws the upload
// from then on. Graphite drops a draw of such an image otherwise. Keyed by the image's unique ID,
// so an image must not change once drawn: a raster image over memory that is written again is drawn
// as it was first uploaded.
//
// Each upload holds its image, so it lasts while anything else holds the image too, however long
// ago it was drawn, and trim() lets it go once nothing does: a replaced wallpaper's goes with it,
// and the one shown is not uploaded again however long windows cover it. Past kKeptBytes the least
// recently drawn go at once, the newest always kept.
class VulkanUploads final : public skgpu::graphite::ImageProvider {
public:
  sk_sp<SkImage> findOrCreate(skgpu::graphite::Recorder *recorder, const SkImage *image,
                              SkImage::RequiredProperties required) override {
    auto id = image->uniqueID();
    if (auto found = index_.find(id); found != index_.end()) {
      order_.splice(order_.end(), order_, found->second);
      if (!required.fMipmapped || found->second->mipmapped) {
        return found->second->texture;
      }
      erase(found->second);
    }

    auto texture = SkImages::TextureFromImage(recorder, image, required);
    if (!texture) {
      return nullptr;
    }
    auto bytes = static_cast<uint64_t>(texture->textureSize());
    order_.push_back({id, sk_ref_sp(image), texture, required.fMipmapped, bytes});
    index_[id] = std::prev(order_.end());
    bytes_ += bytes;
    while ((bytes_ > kKeptBytes) && (order_.size() > 1)) {
      erase(order_.begin());
    }
    return texture;
  }

  // Lets go of the uploads of images nothing else holds.
  void trim() {
    for (auto upload = order_.begin(); upload != order_.end();) {
      auto next = std::next(upload);
      if (upload->source->unique()) {
        erase(upload);
      }
      upload = next;
    }
  }

  void clear() {
    order_.clear();
    index_.clear();
    bytes_ = 0;
  }

  uint64_t bytes() const { return bytes_; }
  uint32_t count() const { return static_cast<uint32_t>(order_.size()); }

private:
  static constexpr uint64_t kKeptBytes = 64 * 1024 * 1024;

  struct Upload {
    uint32_t id;
    sk_sp<const SkImage> source;
    sk_sp<SkImage> texture;
    bool mipmapped;
    uint64_t bytes;
  };

  void erase(std::list<Upload>::iterator upload) {
    bytes_ -= upload->bytes;
    index_.erase(upload->id);
    order_.erase(upload);
  }

  // Least recently drawn first.
  std::list<Upload> order_;
  std::unordered_map<uint32_t, std::list<Upload>::iterator> index_;
  uint64_t bytes_ = 0;
};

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

  // Whether VK_KHR_present_id and VK_KHR_present_wait are enabled, so a display can tell when a
  // present reaches the screen. The feature structures are chained into `features` when they are.
  bool presentWaitable = false;
  VkPhysicalDevicePresentIdFeaturesKHR presentIdFeatures{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
  VkPhysicalDevicePresentWaitFeaturesKHR presentWaitFeatures{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};

  // How VulkanSharedImage exports memory, or zero with why not.
  VkExternalMemoryHandleTypeFlagBits shareType = {};
  std::string unshareable;

  // Whether VK_EXT_external_memory_dma_buf and VK_EXT_image_drm_format_modifier are enabled, so
  // importImage can take another process's image in a layout it names, or why they are not.
  bool importable = false;
  std::string unimportable;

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

  // Present IDs and waiting for them, for a display, queried with Skia's features and chained after
  // them.
  auto waitable = display && offers(deviceAvailable, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
                  offers(deviceAvailable, VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
  if (waitable) {
    auto *last = reinterpret_cast<VkBaseOutStructure *>(&device.features);
    while (last->pNext) {
      last = last->pNext;
    }
    device.presentIdFeatures.pNext = &device.presentWaitFeatures;
    last->pNext = reinterpret_cast<VkBaseOutStructure *>(&device.presentIdFeatures);
  }
  getFeatures(device.physical, &device.features);
  if (waitable && device.presentIdFeatures.presentId && device.presentWaitFeatures.presentWait) {
    enable(device.deviceExtensions, VK_KHR_PRESENT_ID_EXTENSION_NAME);
    enable(device.deviceExtensions, VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    device.presentWaitable = true;
  } else if (waitable) {
    // Offered but not supported: the structures leave the chain, since enabling features of an
    // extension that is not enabled is invalid.
    auto *link = reinterpret_cast<VkBaseOutStructure *>(&device.features);
    while (link->pNext &&
           link->pNext != reinterpret_cast<VkBaseOutStructure *>(&device.presentIdFeatures)) {
      link = link->pNext;
    }
    link->pNext = nullptr;
  }
  device.preferred.addFeaturesToEnable(device.deviceExtensions, device.features);
  device.choseFeatures = true;

  // Exported memory, for VulkanSharedImage. As an opaque descriptor, since what imports it is
  // libgpu rather than another driver, and RADV exports a linear image only that way: it gives a
  // dma-buf only for DRM format modifier tiling. Both reach the same descriptor on DesktopOS.
  if (offers(deviceAvailable, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME)) {
    enable(device.deviceExtensions, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    device.shareType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
  } else {
    device.unshareable = device.name + " offers no VK_KHR_external_memory_fd";
  }

  // Images another process drew, for importImage: a dma-buf, as the WSI exports them, in a layout
  // named by a DRM format modifier. Vulkan 1.1 needs image format lists as an extension.
  if (device.shareType && offers(deviceAvailable, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) &&
      offers(deviceAvailable, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME) &&
      offers(deviceAvailable, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME)) {
    enable(device.deviceExtensions, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    enable(device.deviceExtensions, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
    enable(device.deviceExtensions, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME);
    device.importable = true;
  } else {
    device.unimportable = device.name + " cannot import images by DRM format modifier";
  }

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

std::unique_ptr<VulkanContext> VulkanContext::create(std::string &why, Use use, Paths paths) {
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
  options.fGpuBudgetInBytes = kBudget;
  if (paths == Paths::kAtlas) {
    options.fInternalMultisampleCount = decltype(options.fInternalMultisampleCount)::k1;
  }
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
  // Waits for the GPU and frees Skia's resources while the device still exists. A lost device runs
  // nothing more; see ~VulkanDisplay.
  if (graphite_) {
    if (!graphite_->isDeviceLost()) {
      graphite_->submit(skgpu::graphite::SyncToCpu::kYes);
    }
    graphite_.reset();
  }
}

const std::string &VulkanContext::deviceName() const { return device_->name; }

skgpu::graphite::RecorderOptions VulkanContext::recorderOptions() {
  skgpu::graphite::RecorderOptions options;
  options.fGpuBudgetInBytes = kBudget;
  return options;
}

GraphiteMemory VulkanContext::memory() const {
  return {graphite_->currentBudgetedBytes(), graphite_->currentPurgeableBytes(),
          graphite_->maxBudgetedBytes()};
}

void VulkanContext::trim(std::chrono::milliseconds unused) {
  graphite_->performDeferredCleanup(unused);
}

void VulkanContext::freeUnused() { graphite_->freeGpuResources(); }

bool VulkanContext::readPixels(skgpu::graphite::Recorder &recorder, SkSurface &surface,
                               const SkPixmap &into) {
  auto copied = false;
  if (!startReadingPixels(recorder, surface, into.info(), [&](const SkPixmap *pixels) {
        copied = pixels && pixels->readPixels(into);
      })) {
    return false;
  }

  // Submitting with a CPU sync waits for the GPU and makes the call above.
  graphite_->submit(skgpu::graphite::SyncToCpu::kYes);
  return copied;
}

bool VulkanContext::startReadingPixels(skgpu::graphite::Recorder &recorder, SkSurface &surface,
                                       const SkImageInfo &info, Read read) {
  if (info.dimensions() != surface.imageInfo().dimensions()) {
    return false;
  }

  auto recording = recorder.snap();
  if (!recording) {
    return false;
  }

  skgpu::graphite::InsertRecordingInfo inserted;
  inserted.fRecording = recording.get();
  if (graphite_->insertRecording(inserted) != skgpu::graphite::InsertStatus::kSuccess) {
    return false;
  }

  // Graphite makes the call exactly once, and takes back what it is given there.
  struct Reading {
    SkImageInfo info;
    Read read;
  };
  graphite_->asyncRescaleAndReadPixels(
      &surface, info, SkIRect::MakeSize(info.dimensions()), SkImage::RescaleGamma::kSrc,
      SkImage::RescaleMode::kNearest,
      [](SkImage::ReadPixelsContext opaque,
         std::unique_ptr<const SkImage::AsyncReadResult> result) {
        std::unique_ptr<Reading> reading(static_cast<Reading *>(opaque));
        if (!result || result->count() != 1) {
          reading->read(nullptr);
          return;
        }
        SkPixmap pixels(reading->info, result->data(0), result->rowBytes(0));
        reading->read(&pixels);
      },
      new Reading{info, std::move(read)});
  graphite_->submit();
  return true;
}

void VulkanContext::checkFinished() { graphite_->checkAsyncWorkCompletion(); }

// What a VulkanSharedImage made, freed by Graphite's release callback once nothing it submitted
// uses the image, or directly if wrapping it failed.
struct VulkanSharedImage::Owned {
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkDestroyImage destroyImage = nullptr;
  PFN_vkFreeMemory freeMemory = nullptr;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkExternalMemoryHandleTypeFlagBits shareType = {};
  PFN_vkGetMemoryFdKHR getMemoryFd = nullptr;

  ~Owned() {
    if (image) {
      destroyImage(device, image, nullptr);
    }
    if (memory) {
      freeMemory(device, memory, nullptr);
    }
  }
};

std::unique_ptr<VulkanSharedImage>
VulkanContext::makeSharedImage(skgpu::graphite::Recorder &recorder, SkISize size, std::string &why,
                               bool premultiplied, Texels holds) {
  auto &device = *device_;
  if (!device.shareType) {
    why = device.unshareable;
    return nullptr;
  }
  if (size.isEmpty()) {
    why = "the image is empty";
    return nullptr;
  }

  auto deviceProc = [&device](const char *name) {
    return device.getDeviceProcAddr(device.device, name);
  };
  auto formatProperties = device.instanceProc<PFN_vkGetPhysicalDeviceFormatProperties>(
      "vkGetPhysicalDeviceFormatProperties");
  auto imageFormatProperties = device.instanceProc<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
      "vkGetPhysicalDeviceImageFormatProperties2");
  auto memoryProperties = device.instanceProc<PFN_vkGetPhysicalDeviceMemoryProperties>(
      "vkGetPhysicalDeviceMemoryProperties");
  auto createImage = reinterpret_cast<PFN_vkCreateImage>(deviceProc("vkCreateImage"));
  auto requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
      deviceProc("vkGetImageMemoryRequirements"));
  auto allocate = reinterpret_cast<PFN_vkAllocateMemory>(deviceProc("vkAllocateMemory"));
  auto bind = reinterpret_cast<PFN_vkBindImageMemory>(deviceProc("vkBindImageMemory"));
  auto layoutOf =
      reinterpret_cast<PFN_vkGetImageSubresourceLayout>(deviceProc("vkGetImageSubresourceLayout"));
  auto getMemoryFd = reinterpret_cast<PFN_vkGetMemoryFdKHR>(deviceProc("vkGetMemoryFdKHR"));
  if (!formatProperties || !imageFormatProperties || !memoryProperties || !createImage ||
      !requirements || !allocate || !bind || !layoutOf || !getMemoryFd) {
    why = "an entry point for shared images is missing";
    return nullptr;
  }

  std::string formatName;
  const auto kFormat = formatOf(holds, false, formatName);
  constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

  VkFormatProperties format;
  formatProperties(device.physical, kFormat, &format);
  if (!(format.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
    why = device.name + " cannot sample a linear " + formatName + " image";
    return nullptr;
  }

  // Whether this image can be exported, and whether its memory must then be its own.
  VkPhysicalDeviceExternalImageFormatInfo externalQuery{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
      .handleType = device.shareType};
  VkPhysicalDeviceImageFormatInfo2 query{.sType =
                                             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                                         .pNext = &externalQuery,
                                         .format = kFormat,
                                         .type = VK_IMAGE_TYPE_2D,
                                         .tiling = VK_IMAGE_TILING_LINEAR,
                                         .usage = kUsage};
  VkExternalImageFormatProperties externalFound{
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
  VkImageFormatProperties2 found{.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
                                 .pNext = &externalFound};
  if (auto result = imageFormatProperties(device.physical, &query, &found); result != VK_SUCCESS) {
    why = device.name + " refuses a shareable linear " + formatName + " image, with " +
          std::to_string(result);
    return nullptr;
  }
  if (!(externalFound.externalMemoryProperties.externalMemoryFeatures &
        VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT)) {
    why = device.name + " cannot export a linear " + formatName + " image";
    return nullptr;
  }
  if (static_cast<uint32_t>(size.width()) > found.imageFormatProperties.maxExtent.width ||
      static_cast<uint32_t>(size.height()) > found.imageFormatProperties.maxExtent.height) {
    why = "the image is larger than a linear image may be";
    return nullptr;
  }

  auto owned = std::make_unique<VulkanSharedImage::Owned>();
  owned->device = device.device;
  owned->destroyImage = reinterpret_cast<PFN_vkDestroyImage>(deviceProc("vkDestroyImage"));
  owned->freeMemory = reinterpret_cast<PFN_vkFreeMemory>(deviceProc("vkFreeMemory"));
  owned->shareType = device.shareType;
  owned->getMemoryFd = getMemoryFd;

  // Preinitialized, so the first transition keeps what the client wrote before the first draw.
  VkExternalMemoryImageCreateInfo external{
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
      .handleTypes = static_cast<VkExternalMemoryHandleTypeFlags>(device.shareType)};
  VkImageCreateInfo imageInfo{
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &external,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = kFormat,
      .extent = {static_cast<uint32_t>(size.width()), static_cast<uint32_t>(size.height()), 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_LINEAR,
      .usage = kUsage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED};
  if (auto result = createImage(device.device, &imageInfo, nullptr, &owned->image);
      result != VK_SUCCESS) {
    owned->image = VK_NULL_HANDLE;
    why = "creating a shared image failed with " + std::to_string(result);
    return nullptr;
  }

  // System memory the processor caches, which the GPU snoops, where the device has it: a client
  // draws into it on the CPU, and reads its own pixels back while blending.
  VkMemoryRequirements needed;
  requirements(device.device, owned->image, &needed);
  VkPhysicalDeviceMemoryProperties memory;
  memoryProperties(device.physical, &memory);
  auto pick = [&](VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags refused) -> int {
    for (uint32_t index = 0; index < memory.memoryTypeCount; ++index) {
      auto flags = memory.memoryTypes[index].propertyFlags;
      if ((needed.memoryTypeBits & (1u << index)) && (flags & wanted) == wanted &&
          !(flags & refused)) {
        return static_cast<int>(index);
      }
    }
    return -1;
  };
  constexpr auto kVisible =
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  auto type =
      pick(kVisible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (type < 0) {
    type = pick(kVisible, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  }
  if (type < 0) {
    type = pick(kVisible, 0);
  }
  if (type < 0) {
    why = device.name + " has no host-visible memory for a shared image";
    return nullptr;
  }

  // Its own allocation, as exported images require on some drivers, so the memory is exactly the
  // image's.
  VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
                                          .image = owned->image};
  VkExportMemoryAllocateInfo exported{
      .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
      .pNext = &dedicated,
      .handleTypes = static_cast<VkExternalMemoryHandleTypeFlags>(device.shareType)};
  VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .pNext = &exported,
                                  .allocationSize = needed.size,
                                  .memoryTypeIndex = static_cast<uint32_t>(type)};
  if (auto result = allocate(device.device, &allocation, nullptr, &owned->memory);
      result != VK_SUCCESS) {
    owned->memory = VK_NULL_HANDLE;
    why = "allocating a shared image's memory failed with " + std::to_string(result);
    return nullptr;
  }
  if (auto result = bind(device.device, owned->image, owned->memory, 0); result != VK_SUCCESS) {
    why = "binding a shared image's memory failed with " + std::to_string(result);
    return nullptr;
  }

  VkImageSubresource subresource{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT};
  VkSubresourceLayout layout;
  layoutOf(device.device, owned->image, &subresource, &layout);
  if (layout.offset != 0 || layout.rowPitch > UINT32_MAX) {
    why = "the shared image's rows do not start at its memory";
    return nullptr;
  }

  // Graphite moves the image to a sampling layout on its first draw and keeps it there. A client
  // writes it in that layout, which Vulkan defines only for GENERAL and PREINITIALIZED; for a
  // linear image, which has no compression metadata, RADV lays the memory out the same in every
  // layout.
  skgpu::graphite::VulkanTextureInfo textureInfo(
      VK_SAMPLE_COUNT_1_BIT, skgpu::Mipmapped::kNo, 0, kFormat, VK_IMAGE_TILING_LINEAR, kUsage,
      VK_SHARING_MODE_EXCLUSIVE, VK_IMAGE_ASPECT_COLOR_BIT, {});
  auto texture = skgpu::graphite::BackendTextures::MakeVulkan(
      size, textureInfo, VK_IMAGE_LAYOUT_PREINITIALIZED, device.queueFamily, owned->image, {});

  auto shared = std::unique_ptr<VulkanSharedImage>(new VulkanSharedImage());
  shared->size_ = size;
  shared->rowBytes_ = static_cast<uint32_t>(layout.rowPitch);
  shared->memorySize_ = needed.size;
  shared->owned_ = owned.get();

  // Unknown asks Graphite to swizzle sampled alpha to one. Opaque would trust the stored alpha,
  // while an opaque window buffer's top byte is unused and may contain whatever the client left
  // there. A premultiplied one's top byte is its alpha. A plane of samples has no alpha to trust.
  // Graphite owns what was made from here, and calls the release callback even when wrapping
  // fails.
  auto alpha = premultiplied ? kPremul_SkAlphaType : kUnknown_SkAlphaType;
  if (holds != Texels::kPixels) {
    alpha = kOpaque_SkAlphaType;
  }
  shared->image_ = SkImages::WrapTexture(
      &recorder, texture, alpha, nullptr, skgpu::Origin::kTopLeft,
      [](void *context) { delete static_cast<VulkanSharedImage::Owned *>(context); },
      owned.release());
  if (!shared->image_) {
    why = "Graphite could not sample the shared image";
    return nullptr;
  }
  return shared;
}

namespace {
// What importImage made, freed by Graphite's release callback once nothing it submitted samples the
// image, or directly if wrapping it failed.
struct Imported {
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkDestroyImage destroyImage = nullptr;
  PFN_vkFreeMemory freeMemory = nullptr;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;

  ~Imported() {
    if (image) {
      destroyImage(device, image, nullptr);
    }
    if (memory) {
      freeMemory(device, memory, nullptr);
    }
  }
};
} // namespace

sk_sp<SkImage> VulkanContext::importImage(skgpu::graphite::Recorder &recorder, int descriptor,
                                          const VulkanImageLayout &layout, uint64_t available,
                                          std::string &why, bool premultiplied) {
  auto &device = *device_;
  if (!device.importable) {
    why = device.unimportable;
    return nullptr;
  }
  if (layout.size.isEmpty()) {
    why = "the image is empty";
    return nullptr;
  }
  if (layout.tenBits && (premultiplied || (layout.texels != Texels::kPixels))) {
    why = "a ten-bit image is opaque pixels";
    return nullptr;
  }

  auto deviceProc = [&device](const char *name) {
    return device.getDeviceProcAddr(device.device, name);
  };
  auto imageFormatProperties = device.instanceProc<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
      "vkGetPhysicalDeviceImageFormatProperties2");
  auto formatProperties = device.instanceProc<PFN_vkGetPhysicalDeviceFormatProperties2>(
      "vkGetPhysicalDeviceFormatProperties2");
  auto createImage = reinterpret_cast<PFN_vkCreateImage>(deviceProc("vkCreateImage"));
  auto requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
      deviceProc("vkGetImageMemoryRequirements"));
  auto fdProperties =
      reinterpret_cast<PFN_vkGetMemoryFdPropertiesKHR>(deviceProc("vkGetMemoryFdPropertiesKHR"));
  auto allocate = reinterpret_cast<PFN_vkAllocateMemory>(deviceProc("vkAllocateMemory"));
  auto bind = reinterpret_cast<PFN_vkBindImageMemory>(deviceProc("vkBindImageMemory"));
  if (!imageFormatProperties || !formatProperties || !createImage || !requirements ||
      !fdProperties || !allocate || !bind) {
    why = "an entry point for imported images is missing";
    return nullptr;
  }

  std::string formatName;
  const auto format = formatOf(layout.texels, layout.tenBits, formatName);
  constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_SAMPLED_BIT;
  constexpr auto kType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

  // Whether the device samples this layout at this size, imported.
  VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifierQuery{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT,
      .drmFormatModifier = layout.modifier,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
  VkPhysicalDeviceExternalImageFormatInfo externalQuery{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
      .pNext = &modifierQuery,
      .handleType = kType};
  VkPhysicalDeviceImageFormatInfo2 query{.sType =
                                             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                                         .pNext = &externalQuery,
                                         .format = format,
                                         .type = VK_IMAGE_TYPE_2D,
                                         .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
                                         .usage = kUsage};
  VkExternalImageFormatProperties externalFound{
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
  VkImageFormatProperties2 found{.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
                                 .pNext = &externalFound};
  if (auto result = imageFormatProperties(device.physical, &query, &found); result != VK_SUCCESS) {
    why = device.name + " cannot sample a " + formatName + " image in layout " +
          std::to_string(layout.modifier) + ", with " + std::to_string(result);
    return nullptr;
  }
  if (!(externalFound.externalMemoryProperties.externalMemoryFeatures &
        VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) ||
      static_cast<uint32_t>(layout.size.width()) > found.imageFormatProperties.maxExtent.width ||
      static_cast<uint32_t>(layout.size.height()) > found.imageFormatProperties.maxExtent.height) {
    why = device.name + " cannot import such an image";
    return nullptr;
  }

  // The image must be given exactly the memory planes its layout has, the pixels' and those after
  // them. Vulkan leaves any other number undefined, and Mesa asserts against it, so whoever drew
  // the image is not relied on for it.
  VkDrmFormatModifierPropertiesListEXT listed{
      .sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
  VkFormatProperties2 properties{.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &listed};
  formatProperties(device.physical, format, &properties);
  std::vector<VkDrmFormatModifierPropertiesEXT> modifiers(listed.drmFormatModifierCount);
  listed.pDrmFormatModifierProperties = modifiers.data();
  formatProperties(device.physical, format, &properties);
  modifiers.resize(listed.drmFormatModifierCount);
  auto offered = std::ranges::find(modifiers, layout.modifier,
                                   &VkDrmFormatModifierPropertiesEXT::drmFormatModifier);
  if (offered == modifiers.end() ||
      offered->drmFormatModifierPlaneCount != layout.planes.size() + 1) {
    why = "a " + formatName + " image in layout " + std::to_string(layout.modifier) +
          " does not have " + std::to_string(layout.planes.size() + 1) + " memory planes";
    return nullptr;
  }

  auto imported = std::make_unique<Imported>();
  imported->device = device.device;
  imported->destroyImage = reinterpret_cast<PFN_vkDestroyImage>(deviceProc("vkDestroyImage"));
  imported->freeMemory = reinterpret_cast<PFN_vkFreeMemory>(deviceProc("vkFreeMemory"));

  // Every memory plane the modifier has: the pixels, then the planes after them.
  std::vector<VkSubresourceLayout> planes{{.offset = layout.offset, .rowPitch = layout.rowBytes}};
  for (const auto &plane : layout.planes) {
    planes.push_back({.offset = plane.offset, .rowPitch = plane.rowPitch});
  }
  VkImageDrmFormatModifierExplicitCreateInfoEXT explicitLayout{
      .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
      .drmFormatModifier = layout.modifier,
      .drmFormatModifierPlaneCount = static_cast<uint32_t>(planes.size()),
      .pPlaneLayouts = planes.data()};
  VkExternalMemoryImageCreateInfo external{.sType =
                                               VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                                           .pNext = &explicitLayout,
                                           .handleTypes = kType};
  VkImageCreateInfo imageInfo{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                              .pNext = &external,
                              .imageType = VK_IMAGE_TYPE_2D,
                              .format = format,
                              .extent = {static_cast<uint32_t>(layout.size.width()),
                                         static_cast<uint32_t>(layout.size.height()), 1},
                              .mipLevels = 1,
                              .arrayLayers = 1,
                              .samples = VK_SAMPLE_COUNT_1_BIT,
                              .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
                              .usage = kUsage,
                              .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                              .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
  if (auto result = createImage(device.device, &imageInfo, nullptr, &imported->image);
      result != VK_SUCCESS) {
    imported->image = VK_NULL_HANDLE;
    why = "creating an imported image failed with " + std::to_string(result);
    return nullptr;
  }

  // The layout must lie within the memory, or sampling it would read past the end of the mapping
  // and lose the device. `available` comes from the driver, not from whoever drew the image.
  VkMemoryRequirements needed;
  requirements(device.device, imported->image, &needed);
  VkMemoryFdPropertiesKHR memoryFound{.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  if (needed.size > available) {
    why = "the layout needs " + std::to_string(needed.size) + " bytes of a " +
          std::to_string(available) + "-byte buffer";
    return nullptr;
  }
  if (fdProperties(device.device, kType, descriptor, &memoryFound) != VK_SUCCESS ||
      !(memoryFound.memoryTypeBits & needed.memoryTypeBits)) {
    why = "the memory cannot back the image";
    return nullptr;
  }

  // The descriptor is the driver's on success, and stays the caller's on failure.
  VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
                                          .image = imported->image};
  VkImportMemoryFdInfoKHR import{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
                                 .pNext = &dedicated,
                                 .handleType = kType,
                                 .fd = descriptor};
  VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .pNext = &import,
                                  .allocationSize = needed.size,
                                  .memoryTypeIndex = static_cast<uint32_t>(__builtin_ctz(
                                      memoryFound.memoryTypeBits & needed.memoryTypeBits))};
  if (auto result = allocate(device.device, &allocation, nullptr, &imported->memory);
      result != VK_SUCCESS) {
    imported->memory = VK_NULL_HANDLE;
    why = "importing an image's memory failed with " + std::to_string(result);
    return nullptr;
  }
  if (auto result = bind(device.device, imported->image, imported->memory, 0);
      result != VK_SUCCESS) {
    why = "binding an imported image's memory failed with " + std::to_string(result);
    return nullptr;
  }

  // Graphite has no tiling for DRM format modifiers, and uses the tiling only to choose which
  // format features to check, so a tiled layout is described to it as optimal. The image is
  // described as in the general layout, where the producer's writes are kept, rather than as
  // undefined, which would have the driver reset any compression metadata; Graphite then keeps it
  // in a sampling layout. An image only sampled is never written by the driver either, even to
  // change its metadata between layouts: RADV keeps a read-only image compressed in every one.
  auto tiling = (layout.modifier == 0) ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
  skgpu::graphite::VulkanTextureInfo textureInfo(VK_SAMPLE_COUNT_1_BIT, skgpu::Mipmapped::kNo, 0,
                                                 format, tiling, kUsage, VK_SHARING_MODE_EXCLUSIVE,
                                                 VK_IMAGE_ASPECT_COLOR_BIT, {});
  auto texture = skgpu::graphite::BackendTextures::MakeVulkan(
      layout.size, textureInfo, VK_IMAGE_LAYOUT_GENERAL, device.queueFamily, imported->image, {});

  // Unknown asks Graphite to swizzle sampled alpha to one: an opaque window is opaque, whatever
  // its producer left in the alpha channel, eight bits or two. A premultiplied one's top byte is
  // its alpha. A plane of samples has no alpha.
  auto alpha = premultiplied ? kPremul_SkAlphaType : kUnknown_SkAlphaType;
  if (layout.texels != Texels::kPixels) {
    alpha = kOpaque_SkAlphaType;
  }
  auto image = SkImages::WrapTexture(
      &recorder, texture, alpha, nullptr, skgpu::Origin::kTopLeft,
      [](void *context) { delete static_cast<Imported *>(context); }, imported.release());
  if (!image) {
    why = "Graphite could not sample the imported image";
  }
  return image;
}

int VulkanSharedImage::exportMemory() {
  VkMemoryGetFdInfoKHR info{.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
                            .memory = owned_->memory,
                            .handleType = owned_->shareType};
  int descriptor = -1;
  return owned_->getMemoryFd(owned_->device, &info, &descriptor) == VK_SUCCESS ? descriptor : -1;
}

// The Vulkan side of a VulkanDisplay: the surface on the display's plane, the swapchain, and each
// image with the Graphite surface that draws on it.
struct VulkanSwapchain {
  struct Image {
    VkImage image = VK_NULL_HANDLE;
    // Signaled by the frame's rendering and waited on by its present. One per image rather than
    // per frame: a present holds it until the image is acquired again.
    VkSemaphore rendered = VK_NULL_HANDLE;
    // The image as Graphite knows it, whose copies share the layout it is in, and the surface that
    // draws on it.
    skgpu::graphite::BackendTexture texture;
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

  // Present IDs, counted from 1, where the device can wait for them; zero otherwise.
  bool waitable = false;
  uint64_t lastPresent = 0;
  PFN_vkWaitForPresentKHR waitForPresent = nullptr;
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

uint64_t VulkanDisplay::budget(SkISize size) {
  constexpr uint64_t kImages = 4;
  constexpr uint64_t kMinimum = 32 * 1024 * 1024;
  auto image =
      uint64_t{4} * static_cast<uint64_t>(size.width()) * static_cast<uint64_t>(size.height());
  return std::max(kMinimum, kImages * image);
}

std::unique_ptr<VulkanDisplay> VulkanDisplay::open(VulkanContext &context,
                                                   const std::string &connector, std::string &why,
                                                   sk_sp<SkColorSpace> space, bool tenBits) {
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

  // The display named for the connector, or the first, and its first mode: DesktopOS offers one,
  // the mode the output is lit at.
  uint32_t count = 0;
  if (getDisplays(device.physical, &count, nullptr) < 0) {
    count = 0;
  }
  std::vector<VkDisplayPropertiesKHR> displays(count);
  if (count && (getDisplays(device.physical, &count, displays.data()) < 0)) {
    count = 0;
  }
  displays.resize(count);
  auto named = std::ranges::find_if(displays, [&connector](const VkDisplayPropertiesKHR &each) {
    return connector.empty() || (each.displayName && (connector == each.displayName));
  });
  if (named == displays.end()) {
    why = connector.empty() ? "there is no Vulkan display"
                            : "there is no Vulkan display for " + connector;
    return nullptr;
  }
  auto display = *named;

  // The plane that shows it: DesktopOS gives each output one.
  auto getPlaneDisplays = device.instanceProc<PFN_vkGetDisplayPlaneSupportedDisplaysKHR>(
      "vkGetDisplayPlaneSupportedDisplaysKHR");
  auto getPlanes = device.instanceProc<PFN_vkGetPhysicalDeviceDisplayPlanePropertiesKHR>(
      "vkGetPhysicalDeviceDisplayPlanePropertiesKHR");
  uint32_t planes = 0;
  if (getPlanes(device.physical, &planes, nullptr) < 0) {
    planes = 0;
  }
  std::optional<uint32_t> plane;
  for (uint32_t index = 0; (index < planes) && !plane; ++index) {
    uint32_t supported = 0;
    if (getPlaneDisplays(device.physical, index, &supported, nullptr) < 0) {
      continue;
    }
    std::vector<VkDisplayKHR> shown(supported);
    if (supported && (getPlaneDisplays(device.physical, index, &supported, shown.data()) >= 0) &&
        std::ranges::count(shown, display.display)) {
      plane = index;
    }
  }
  if (!plane) {
    why = "no display plane shows " + connector;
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
  if (device.presentWaitable) {
    swapchain->waitForPresent =
        swapchain->deviceProc<PFN_vkWaitForPresentKHR>("vkWaitForPresentKHR");
    swapchain->waitable = swapchain->waitForPresent != nullptr;
  }
  swapchain->timed = context.graphite().supportedGpuStats() & skgpu::GpuStatsFlags::kElapsedTime;

  auto extent = mode.parameters.visibleRegion;
  VkDisplaySurfaceCreateInfoKHR surfaceInfo{.sType =
                                                VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
                                            .displayMode = mode.displayMode,
                                            .planeIndex = *plane,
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
  auto offers = [&](VkFormat wanted) {
    return std::find_if(formats.begin(), formats.end(),
                        [wanted](const auto &offered) { return offered.format == wanted; });
  };
  auto format = tenBits ? offers(VK_FORMAT_A2R10G10B10_UNORM_PACK32) : formats.end();
  if (format == formats.end()) {
    format = offers(VK_FORMAT_B8G8R8A8_UNORM);
  }
  if (format == formats.end()) {
    why = "the display offers no B8G8R8A8_UNORM format";
    return nullptr;
  }

  // Three where the display allows: one shown, one queued to be shown, and one being drawn, so a
  // present never waits and an acquire waits only while two frames are ahead of the screen.
  auto imageCount = std::max(capabilities.minImageCount, 3u);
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
  result->tenBits_ = format->format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
  result->space_ = space ? std::move(space) : SkColorSpace::MakeSRGB();
  auto recorderOptions = VulkanContext::recorderOptions();
  recorderOptions.fGpuBudgetInBytes = budget(size);
  auto uploads = sk_make_sp<VulkanUploads>();
  result->uploads_ = uploads.get();
  recorderOptions.fImageProvider = std::move(uploads);
  result->recorder_ = context.graphite().makeRecorder(recorderOptions);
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
    entry.texture = skgpu::graphite::BackendTextures::MakeVulkan(
        size, textureInfo, VK_IMAGE_LAYOUT_UNDEFINED, device.queueFamily, image, {});
    // Tagged with the space the screen composes in, so images in other spaces are converted to it
    // and images in none are taken as sRGB.
    entry.surface = SkSurfaces::WrapBackendTexture(result->recorder_.get(), entry.texture,
                                                   result->space_, nullptr);
    if (!entry.surface) {
      why = "Graphite could not draw on the display's images";
      return nullptr;
    }
  }

  return result;
}

VulkanDisplay::~VulkanDisplay() {
  // The finished callbacks destroy the acquire semaphores, and the swapchain's own objects must not
  // be in use, so everything submitted finishes first. A lost device runs nothing more, and RADV
  // dereferenced null when Graphite submitted to one again after a failed submission.
  if (!context_.graphite().isDeviceLost()) {
    context_.graphite().submit(skgpu::graphite::SyncToCpu::kYes);
    if (swapchain_) {
      swapchain_->waitIdle(context_.device_->device);
    }
  }
  swapchain_.reset();
  recorder_.reset();
}

bool VulkanDisplay::setSpace(sk_sp<SkColorSpace> space) {
  if (swapchain_->current >= 0) {
    return false;
  }
  if (!space) {
    space = SkColorSpace::MakeSRGB();
  }
  std::vector<sk_sp<SkSurface>> surfaces;
  for (auto &image : swapchain_->images) {
    surfaces.push_back(
        SkSurfaces::WrapBackendTexture(recorder_.get(), image.texture, space, nullptr));
    if (!surfaces.back()) {
      return false;
    }
  }
  for (size_t index = 0; index < surfaces.size(); ++index) {
    swapchain_->images[index].surface = std::move(surfaces[index]);
  }
  space_ = std::move(space);
  return true;
}

uint32_t VulkanDisplay::imageCount() const {
  return static_cast<uint32_t>(swapchain_->images.size());
}

bool VulkanDisplay::timesFrames() const { return swapchain_->timed; }

VulkanDisplay::FinishedFrames VulkanDisplay::finishedFrames() const { return swapchain_->finished; }

SkSurface *VulkanDisplay::acquire(bool wait, bool *busy) {
  auto &swapchain = *swapchain_;
  if (busy) {
    *busy = false;
  }
  if (swapchain.current >= 0) {
    return nullptr;
  }

  swapchain.acquired = swapchain.makeSemaphore();
  if (!swapchain.acquired) {
    return nullptr;
  }

  uint32_t index = 0;
  auto result =
      swapchain.acquireNextImage(context_.device_->device, swapchain.swapchain,
                                 wait ? UINT64_MAX : 0, swapchain.acquired, VK_NULL_HANDLE, &index);
  if ((result != VK_SUCCESS) && (result != VK_SUBOPTIMAL_KHR)) {
    if (busy) {
      *busy = (result == VK_NOT_READY) || (result == VK_TIMEOUT);
    }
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

  // Named, where the device can say when a present reaches the screen.
  auto id = swapchain.lastPresent + 1;
  VkPresentIdKHR named{
      .sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .swapchainCount = 1, .pPresentIds = &id};
  VkPresentInfoKHR presentInfo{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                               .pNext = swapchain.waitable ? &named : nullptr,
                               .waitSemaphoreCount = 1,
                               .pWaitSemaphores = &image.rendered,
                               .swapchainCount = 1,
                               .pSwapchains = &swapchain.swapchain,
                               .pImageIndices = &index};
  auto result = swapchain.queuePresent(device.queue, &presentInfo);
  if (swapchain.waitable) {
    swapchain.lastPresent = id;
  }

  // Graphite learns of finished work only when asked, which is when the acquire semaphores are
  // released.
  context_.checkFinished();
  return (result == VK_SUCCESS) || (result == VK_SUBOPTIMAL_KHR);
}
bool VulkanDisplay::waitsForPresents() const { return swapchain_->waitable; }

uint64_t VulkanDisplay::lastPresent() const { return swapchain_->lastPresent; }

VulkanDisplay::Wait VulkanDisplay::waitForPresent(uint64_t id, uint64_t timeout) const {
  auto &swapchain = *swapchain_;
  if (!swapchain.waitable || !id) {
    return Wait::kFailed;
  }
  switch (swapchain.waitForPresent(context_.device_->device, swapchain.swapchain, id, timeout)) {
  case VK_SUCCESS:
    return Wait::kShown;
  case VK_TIMEOUT:
    return Wait::kTimedOut;
  default:
    return Wait::kFailed;
  }
}

void VulkanDisplay::checkFinished() { context_.checkFinished(); }

VulkanDisplay::Memory VulkanDisplay::memory() const {
  Memory memory;
  memory.swapchain = uint64_t{4} * static_cast<uint64_t>(size_.width()) *
                     static_cast<uint64_t>(size_.height()) * imageCount();
  memory.recorder = {recorder_->currentBudgetedBytes(), recorder_->currentPurgeableBytes(),
                     recorder_->maxBudgetedBytes()};
  memory.uploads = uploads_->bytes();
  memory.uploadCount = uploads_->count();
  return memory;
}

void VulkanDisplay::trim(std::chrono::milliseconds unused) {
  // An upload let go of is a texture nothing uses, which Graphite counts as used when this cleanup
  // learns of it, so a later trim frees it.
  uploads_->trim();
  recorder_->performDeferredCleanup(unused);
}

void VulkanDisplay::freeUnused() {
  uploads_->clear();
  recorder_->freeGpuResources();
}
} // namespace desktop::drawing
