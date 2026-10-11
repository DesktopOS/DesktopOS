#include <atomic>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <gpu/native.h>
#include <string>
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
// Every gpu device is the GPU of a display, presented by that display's driver: it has the same
// driver and firmware name as a display device. With graphics=vulkan there is one. See
// drivers/gpu.md#gpu-devices.
int testGpuDevices(bool accelerated) {
  struct Described {
    std::string name;
    std::string driver;
    std::string firmware;
  };
  std::vector<Described> gpus;
  std::vector<Described> displays;
  bool described = false;

  base::Executor executor;
  if (!executor.valid()) {
    base::logError("GPU devices: no executor.");
    return 1;
  }
  executor.spawn([](base::Executor &executor, std::vector<Described> &gpus,
                    std::vector<Described> &displays, bool &described) -> base::Task {
    auto opened = co_await base::openService(executor, "devices");
    if (opened.ok()) {
      base::rpc::Client transport(executor, opened.handles.service.take(),
                                  rpc::DeviceRegistry::kInterfaceId);
      rpc::DeviceRegistry::Client devices(transport);
      transport.start();
      described = true;
      for (auto *into : {&gpus, &displays}) {
        auto request = devices.describeRequest();
        request.setClass(into == &gpus ? "gpu" : "display");
        auto answer = co_await request.send();
        described = described && answer.ok();
        if (answer.ok()) {
          for (auto device : answer.results().getDevices()) {
            into->push_back({device.getName().cStr(), device.getDriver().cStr(),
                             device.getFirmwareName().cStr()});
          }
        }
      }
      transport.stop();
    }
    executor.stop();
  }(executor, gpus, displays, described));
  executor.run();

  if (!described) {
    base::logError("GPU devices: the device registry could not describe gpu and display devices.");
    return 1;
  }
  int failures = 0;
  for (const auto &gpu : gpus) {
    auto paired = false;
    for (const auto &display : displays) {
      paired = paired || ((display.driver == gpu.driver) && (display.firmware == gpu.firmware));
    }
    if (!paired) {
      base::logError("GPU devices: %s (%s, %s) is no display's.", gpu.name.c_str(),
                     gpu.driver.c_str(), gpu.firmware.c_str());
      ++failures;
    }
  }
  if (accelerated && gpus.empty()) {
    base::logError("GPU devices: the machine has a Venus device, but no gpu device.");
    ++failures;
  }
  return failures;
}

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

  // Opened as a gpu device, its resources cannot be shown on the screen, which is the display's.
  if (auto *shown = desktop_gpu_resource_create(context, kMemoryHost3d, kBlobMappable, 0, size)) {
    desktop_gpu_presentation presentation{1, 1, DESKTOP_GPU_FORMAT_B8G8R8X8, 4, 0};
    uint32_t timeline = 0;
    uint64_t completion = 0;
    if (!desktop_gpu_resource_present(shown, &presentation, &timeline, &completion)) {
      base::logError("GPU threads: a gpu device's resource was presented.");
      ++failures;
    }
    desktop_gpu_resource_destroy(shown);
  }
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
