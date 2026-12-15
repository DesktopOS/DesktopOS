/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   vkspeed
 *   Desktop Graphics Utilities
 **********************************************************/
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <vector>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

// Measures what drawing on the GPU costs, for comparing Linux's programs with the host's on one
// computer: it uses only the C++ library and Vulkan, so the same file is built in Linux (see
// services/vms.md, Testing the GPU). It prints:
//
// - round trips: submissions that do nothing, each waited for before the next, so the time is all
//   in reaching the GPU and hearing back.
// - light frames: one 1920x1080 image scaled to another each, kFramesInFlight ahead of the GPU, so
//   the time is mostly in submitting.
// - heavy frames: kHeavyBlits 3840x2160 images scaled each, so the time is all the GPU's.
// - writes and reads of the GPU's memory by the processor, where it maps, in MB of a million bytes.
//
// Each is repeated until it has run for `milliseconds` (1000 by default, or the first argument).
//
// Exits 0 when all ran, 2 when there is no Vulkan device, and 1 on any failure.
namespace {
using Clock = std::chrono::steady_clock;

constexpr int kNoDevice = 2;
constexpr uint32_t kFramesInFlight = 2;
constexpr uint32_t kHeavyBlits = 32;
constexpr uint64_t kPatience = 10'000'000'000;
constexpr VkDeviceSize kMapped = 64 << 20;

PFN_vkGetInstanceProcAddr getInstanceProcAddr;
VkInstance instance;
PFN_vkGetDeviceProcAddr getDeviceProcAddr;
VkDevice device;

// Calls a function by name: one of the instance's, or one of the device's.
#define VK_INSTANCE(name) reinterpret_cast<PFN_##name>(getInstanceProcAddr(instance, #name))
#define VK_DEVICE(name) reinterpret_cast<PFN_##name>(getDeviceProcAddr(device, #name))

void check(VkResult result, const char *what) {
  if (result != VK_SUCCESS) {
    fprintf(stderr, "vkspeed: %s failed: %d\n", what, static_cast<int>(result));
    exit(1);
  }
}

// How many times a second `call` runs, over at least `least`.
template <typename Call> double rate(std::chrono::milliseconds least, Call call) {
  uint64_t calls = 0;
  auto start = Clock::now();
  auto elapsed = Clock::duration::zero();
  do {
    call();
    ++calls;
    elapsed = Clock::now() - start;
  } while (elapsed < least);
  return static_cast<double>(calls) / std::chrono::duration<double>(elapsed).count();
}

struct Gpu {
  VkPhysicalDeviceMemoryProperties memory;
  VkQueue queue = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;

  // The first kind of memory `allowed` names with all of `wanted`, or none.
  bool findMemory(uint32_t allowed, VkMemoryPropertyFlags wanted, uint32_t &type) const {
    for (type = 0; type < memory.memoryTypeCount; ++type) {
      if ((allowed & (1u << type)) &&
          ((memory.memoryTypes[type].propertyFlags & wanted) == wanted)) {
        return true;
      }
    }
    return false;
  }

  VkDeviceMemory allocate(const VkMemoryRequirements &needs, VkMemoryPropertyFlags wanted) const {
    uint32_t type = 0;
    if (!findMemory(needs.memoryTypeBits, wanted, type)) {
      return VK_NULL_HANDLE;
    }
    VkMemoryAllocateInfo info{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                              .allocationSize = needs.size,
                              .memoryTypeIndex = type};
    VkDeviceMemory allocated = VK_NULL_HANDLE;
    check(VK_DEVICE(vkAllocateMemory)(device, &info, nullptr, &allocated), "vkAllocateMemory");
    return allocated;
  }

  VkImage image(VkExtent3D extent) const {
    VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                           .imageType = VK_IMAGE_TYPE_2D,
                           .format = VK_FORMAT_R8G8B8A8_UNORM,
                           .extent = extent,
                           .mipLevels = 1,
                           .arrayLayers = 1,
                           .samples = VK_SAMPLE_COUNT_1_BIT,
                           .tiling = VK_IMAGE_TILING_OPTIMAL,
                           .usage =
                               VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkImage made = VK_NULL_HANDLE;
    check(VK_DEVICE(vkCreateImage)(device, &info, nullptr, &made), "vkCreateImage");
    VkMemoryRequirements needs;
    VK_DEVICE(vkGetImageMemoryRequirements)(device, made, &needs);
    check(VK_DEVICE(vkBindImageMemory)(device, made, allocate(needs, 0), 0), "vkBindImageMemory");
    return made;
  }

  // A command buffer that may be submitted any number of times, for `record` to fill.
  template <typename Record> VkCommandBuffer commands(Record record) const {
    VkCommandBufferAllocateInfo info{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                     .commandBufferCount = 1};
    VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT};
    VkCommandBuffer made = VK_NULL_HANDLE;
    check(VK_DEVICE(vkAllocateCommandBuffers)(device, &info, &made), "vkAllocateCommandBuffers");
    check(VK_DEVICE(vkBeginCommandBuffer)(made, &begin), "vkBeginCommandBuffer");
    record(made);
    check(VK_DEVICE(vkEndCommandBuffer)(made), "vkEndCommandBuffer");
    return made;
  }

  VkFence fence() const {
    VkFenceCreateInfo info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                           .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    VkFence made = VK_NULL_HANDLE;
    check(VK_DEVICE(vkCreateFence)(device, &info, nullptr, &made), "vkCreateFence");
    return made;
  }
};

// Submits work, each submission on the fence of one `count` before it, once that has signaled.
class Submitter {
public:
  Submitter(const Gpu &gpu, VkCommandBuffer commands, uint32_t count)
      : gpu_(gpu), commands_(commands), submit_(VK_DEVICE(vkQueueSubmit)),
        wait_(VK_DEVICE(vkWaitForFences)), reset_(VK_DEVICE(vkResetFences)) {
    for (uint32_t index = 0; index < count; ++index) {
      fences_.push_back(gpu.fence());
    }
  }

  // Submissions a second. Timed from when as many are ahead as there will be, so that each waits
  // for one before it, and none has the first's to set up.
  double rate(std::chrono::milliseconds least) {
    for (size_t index = 0; index < 2 * fences_.size(); ++index) {
      submit();
    }
    auto measured = ::rate(least, [this] { submit(); });
    finish();
    return measured;
  }

private:
  void submit() {
    auto &fence = fences_[next_++ % fences_.size()];
    VkSubmitInfo info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                      .commandBufferCount = 1,
                      .pCommandBuffers = &commands_};
    check(wait_(device, 1, &fence, VK_TRUE, kPatience), "waiting for a submission");
    check(reset_(device, 1, &fence), "vkResetFences");
    check(submit_(gpu_.queue, 1, &info, fence), "vkQueueSubmit");
  }

  void finish() {
    check(wait_(device, static_cast<uint32_t>(fences_.size()), fences_.data(), VK_TRUE, kPatience),
          "waiting for the submissions");
  }

  const Gpu &gpu_;
  VkCommandBuffer commands_;
  PFN_vkQueueSubmit submit_;
  PFN_vkWaitForFences wait_;
  PFN_vkResetFences reset_;
  std::vector<VkFence> fences_;
  size_t next_ = 0;
};

// Frames a second that scale half of one image to the whole of another `blits` times.
double frames(const Gpu &gpu, VkExtent3D extent, uint32_t blits, std::chrono::milliseconds least) {
  auto from = gpu.image(extent);
  auto to = gpu.image(extent);
  auto recorded = gpu.commands([&](VkCommandBuffer commands) {
    auto barrier = VK_DEVICE(vkCmdPipelineBarrier);
    auto blit = VK_DEVICE(vkCmdBlitImage);
    auto clear = VK_DEVICE(vkCmdClearColorImage);
    VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier barriers[2];
    uint32_t index = 0;
    for (auto image : {from, to}) {
      barriers[index++] = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                           .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = whole};
    }
    barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
            0, nullptr, 2, barriers);
    VkClearColorValue color{{0.2f, 0.4f, 0.6f, 1.0f}};
    clear(commands, from, VK_IMAGE_LAYOUT_GENERAL, &color, 1, &whole);
    VkMemoryBarrier between{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                            .dstAccessMask =
                                VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    auto right = static_cast<int32_t>(extent.width);
    auto bottom = static_cast<int32_t>(extent.height);
    VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkImageBlit region{.srcSubresource = layers,
                       .srcOffsets = {{0, 0, 0}, {right / 2, bottom / 2, 1}},
                       .dstSubresource = layers,
                       .dstOffsets = {{0, 0, 0}, {right, bottom, 1}}};
    for (uint32_t count = 0; count < blits; ++count) {
      barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
              &between, 0, nullptr, 0, nullptr);
      blit(commands, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &region,
           VK_FILTER_LINEAR);
    }
  });
  Submitter submitter(gpu, recorded, kFramesInFlight);
  return submitter.rate(least);
}

// Prints how fast the processor fills and reads memory of the GPU's with all of `wanted`.
void mapped(const Gpu &gpu, const char *what, VkMemoryPropertyFlags wanted,
            std::chrono::milliseconds least) {
  VkMemoryRequirements needs{.size = kMapped, .alignment = 1, .memoryTypeBits = ~0u};
  auto memory = gpu.allocate(needs, wanted);
  if (!memory) {
    return;
  }
  void *address = nullptr;
  check(VK_DEVICE(vkMapMemory)(device, memory, 0, VK_WHOLE_SIZE, 0, &address), "vkMapMemory");
  // Called through pointers, so the copies are made.
  void *(*volatile copy)(void *, const void *, size_t) = memcpy;
  std::vector<uint8_t> own(kMapped, 1);
  copy(address, own.data(), kMapped);
  constexpr auto kMegabytes = static_cast<double>(kMapped) / 1e6;
  auto writes = rate(least, [&] { copy(address, own.data(), kMapped); }) * kMegabytes;
  auto reads = rate(least, [&] { copy(own.data(), address, kMapped); }) * kMegabytes;
  printf("%s: writes %.0f MB/s, reads %.0f MB/s\n", what, writes, reads);
}

// Opens the first device with a queue for graphics, or returns false.
bool open(Gpu &gpu) {
  uint32_t count = 1;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VK_INSTANCE(vkEnumeratePhysicalDevices)(instance, &count, &physical);
  if (!physical) {
    return false;
  }
  VkPhysicalDeviceProperties about;
  VK_INSTANCE(vkGetPhysicalDeviceProperties)(physical, &about);
  printf("%s\n", about.deviceName);
  VK_INSTANCE(vkGetPhysicalDeviceMemoryProperties)(physical, &gpu.memory);

  auto getFamilies = VK_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties);
  getFamilies(physical, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  getFamilies(physical, &count, families.data());
  auto found = std::find_if(families.begin(), families.end(), [](const auto &family) {
    return (family.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
  });
  if (found == families.end()) {
    return false;
  }
  auto family = static_cast<uint32_t>(found - families.begin());

  float priority = 1.0f;
  VkDeviceQueueCreateInfo queues{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                 .queueFamilyIndex = family,
                                 .queueCount = 1,
                                 .pQueuePriorities = &priority};
  VkDeviceCreateInfo info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                          .queueCreateInfoCount = 1,
                          .pQueueCreateInfos = &queues};
  check(VK_INSTANCE(vkCreateDevice)(physical, &info, nullptr, &device), "vkCreateDevice");
  getDeviceProcAddr = VK_INSTANCE(vkGetDeviceProcAddr);
  VK_DEVICE(vkGetDeviceQueue)(device, family, 0, &gpu.queue);
  VkCommandPoolCreateInfo pool{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                               .queueFamilyIndex = family};
  check(VK_DEVICE(vkCreateCommandPool)(device, &pool, nullptr, &gpu.pool), "vkCreateCommandPool");
  return true;
}
} // namespace

int main(int argc, char *argv[]) {
  std::chrono::milliseconds least{argc > 1 ? atoi(argv[1]) : 1000};
  if ((argc > 2) || (least.count() <= 0)) {
    fprintf(stderr, "usage: vkspeed [MILLISECONDS]\n");
    return 1;
  }
  // Linux has the second name without its development files.
  auto *loader = dlopen("libvulkan.so", RTLD_NOW);
  if (!loader) {
    loader = dlopen("libvulkan.so.1", RTLD_NOW);
  }
  if (!loader) {
    fprintf(stderr, "vkspeed: the Vulkan loader could not be opened: %s\n", dlerror());
    return 1;
  }
  getInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                .pApplicationName = "vkspeed",
                                .apiVersion = VK_API_VERSION_1_1};
  VkInstanceCreateInfo info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                            .pApplicationInfo = &application};
  auto result = VK_INSTANCE(vkCreateInstance)(&info, nullptr, &instance);
  Gpu gpu;
  if ((result == VK_ERROR_INCOMPATIBLE_DRIVER) || ((result == VK_SUCCESS) && !open(gpu))) {
    printf("No Vulkan device.\n");
    return kNoDevice;
  }
  check(result, "vkCreateInstance");

  Submitter empty(gpu, gpu.commands([](VkCommandBuffer) {}), 1);
  printf("Round trips: %.0f a second\n", empty.rate(least));
  printf("Light frames: %.0f a second\n", frames(gpu, {1920, 1080, 1}, 1, least));
  printf("Heavy frames: %.1f a second\n", frames(gpu, {3840, 2160, 1}, kHeavyBlits, least));
  mapped(gpu, "Memory for writing",
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, least);
  mapped(gpu, "Memory for reading",
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, least);
  // The device's memory and the rest end with the program.
  return 0;
}
