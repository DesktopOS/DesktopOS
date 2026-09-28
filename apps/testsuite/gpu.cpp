#include <atomic>
#include <base/log.h>
#include <cstring>
#include <gpu/native.h>
#include <thread>
#include <vector>

namespace desktop {
namespace {
constexpr uint32_t kMemoryHost3d = 2;
constexpr uint32_t kBlobMappable = 1;
constexpr int kThreads = 4;
constexpr int kRounds = 16;
} // namespace

// Calls libgpu from several threads at once on one context: each creates, maps, writes, unmaps and
// destroys blobs. Calls from different threads overlap rather than take turns (see
// library/gpu/README.md), so this checks each still gets its own answer and none waits forever.
//
// Only with graphics=vulkan: elsewhere there is no GPU service to open, which must be what
// desktop_gpu_open says.
int testGpuThreads(bool accelerated) {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_VENUS);
  if (!gpu) {
    if (accelerated) {
      base::logError("GPU threads: the machine has a Venus device, but it could not be opened.");
      return 1;
    }
    return 0;
  }

  if (!accelerated) {
    desktop_gpu_close(gpu);
    base::logError("GPU threads: a GPU service opened on a machine without a Venus device.");
    return 1;
  }

  desktop_gpu_capabilities capabilities{};
  auto *context = desktop_gpu_get_capabilities(gpu, &capabilities)
                      ? nullptr
                      : desktop_gpu_context_create(gpu, "suite-threads", 1);
  if (!context) {
    desktop_gpu_close(gpu);
    base::logError("GPU threads: no context.");
    return 1;
  }

  std::atomic<int> failures = 0;
  auto size = static_cast<uint64_t>(capabilities.blob_alignment);
  std::vector<std::thread> threads;
  for (auto thread = 0; thread < kThreads; ++thread) {
    threads.emplace_back([&, thread] {
      for (auto round = 0; round < kRounds; ++round) {
        auto *resource =
            desktop_gpu_resource_create(context, kMemoryHost3d, kBlobMappable, 0, size);
        if (!resource) {
          ++failures;
          continue;
        }

        size_t mapped = 0;
        auto *bytes = static_cast<uint8_t *>(desktop_gpu_resource_map(resource, nullptr, &mapped));
        if (!bytes || mapped != size) {
          ++failures;
        } else {
          std::memset(bytes, thread * kRounds + round, mapped);
          failures += bytes[mapped - 1] != static_cast<uint8_t>(thread * kRounds + round);
          failures += desktop_gpu_resource_unmap(resource) != 0;
        }
        desktop_gpu_resource_destroy(resource);
      }
    });
  }

  for (auto &thread : threads) {
    thread.join();
  }

  desktop_gpu_context_destroy(context);
  desktop_gpu_close(gpu);

  base::logInfo("GPU threads: %d threads made %d blob rounds each, %d failure(s).", kThreads,
                kRounds, failures.load());
  return failures;
}
} // namespace desktop
