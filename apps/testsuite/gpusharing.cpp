/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sharing GPU memory
 *   Desktop Test Suite
 **********************************************************/
#include "../../drivers/gpuservice/connections.h"
#include "../../drivers/gpuservice/server.h"

#include <atomic>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/rpc/client.h>
#include <chrono>
#include <functional>
#include <future>
#include <gpu.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <thread>
#include <utility>

namespace desktop {
namespace {
constexpr uint32_t kMemoryHost3d = 2;
constexpr uint32_t kBlobMappable = 1;
constexpr uint64_t kSize = 0x3000;

// How many of the backend's buffers have not been freed.
std::atomic<int> live = 0;

struct Memory final : gpuservice::BackendMemory {
  explicit Memory(uint64_t size) : size(size) { ++live; }
  ~Memory() override { --live; }
  const uint64_t size;
};

struct Object final : gpuservice::BackendObject {
  uint64_t size() const override { return memory->size; }
  std::shared_ptr<Memory> memory;
};

// A context whose buffers are only counted: createBlob makes one, whatever blob ID it names, and no
// command does anything.
class Context final : public gpuservice::BackendContext {
public:
  bool start(const char *&reason) { return progress_.allocatePage(reason); }

  const gpuservice::Progress &progress() const override { return progress_; }
  std::string describe() const override { return "in the test suite"; }
  const base::Pageset *createResponses(uint64_t) override { return nullptr; }
  const base::Pageset *responsePages() const override { return nullptr; }
  void releaseResponses() override {}
  base::Async<std::optional<uint32_t>> execute(std::span<const uint8_t>, uint32_t) override {
    co_return std::nullopt;
  }

  gpuservice::BackendObject *claim(uint64_t, uint64_t size, uint32_t resourceId) override {
    return keep(std::make_shared<Memory>(size), resourceId);
  }
  std::shared_ptr<gpuservice::BackendMemory>
  memory(const gpuservice::BackendObject &object) override {
    return static_cast<const Object &>(object).memory;
  }
  gpuservice::BackendObject *attach(const std::shared_ptr<gpuservice::BackendMemory> &memory,
                                    uint32_t resourceId) override {
    return keep(std::static_pointer_cast<Memory>(memory), resourceId);
  }

  const base::Pageset *view(gpuservice::BackendObject &, MemoryCache &) override { return nullptr; }
  void release(uint32_t resourceId) override { objects_.erase(resourceId); }
  base::Async<bool> close() override {
    objects_.clear();
    co_return true;
  }
  void lose() override { progress_.lose(); }

private:
  gpuservice::BackendObject *keep(std::shared_ptr<Memory> memory, uint32_t resourceId) {
    auto &object = objects_[resourceId];
    object.memory = std::move(memory);
    object.resourceId = resourceId;
    return &object;
  }

  gpuservice::Progress progress_;
  std::map<uint32_t, Object> objects_;
};

class Backend final : public gpuservice::Backend {
public:
  ::GpuProtocol protocol() const override { return ::GpuProtocol::AMDGPU_NATIVE; }
  uint32_t capsetVersion() const override { return 0; }
  std::vector<uint8_t> capset() const override { return {}; }
  uint64_t apertureSize(bool) const override { return 0; }
  uint32_t maxTimelines() const override { return 1; }
  std::vector<uint64_t> presentModifiers() const override { return {}; }
  uint32_t presentTimeline() const override { return 1; }
  std::unique_ptr<gpuservice::BackendContext> createContext(const gpuservice::Client &,
                                                            const char *&reason) override {
    auto context = std::make_unique<Context>();
    return context->start(reason) ? std::move(context) : nullptr;
  }
  base::Async<gpuservice::Presented> present(gpuservice::BackendContext &,
                                             gpuservice::BackendObject &,
                                             const gpuservice::Presentation &,
                                             std::function<void()>) override {
    co_return {SystemCallError::kInvalid};
  }
};

// The GPU drivers' service over that backend, on a thread of its own.
class Service {
public:
  Service() {
    auto pair = base::Channel::create();
    channel_ = std::move(pair.second);
    std::promise<base::Executor *> started;
    auto running = started.get_future();
    thread_ = std::thread([served = std::move(pair.first), &started]() mutable {
      base::Executor executor;
      gpuservice::Device device{executor};
      Backend backend;
      gpuservice::Server server(device, backend, "Suite GPU");
      gpuservice::Connections connections(executor);
      connections.gate().open(&server);
      auto front = connections.accelerate(nullptr);
      rpc::Gpu::Server connection(executor, std::move(served), *front);
      connection.start();
      executor.post([&] { started.set_value(&executor); });
      executor.run();
    });
    executor_ = running.get();
  }

  ~Service() {
    executor_->stop();
    thread_.join();
  }

  Service(const Service &) = delete;
  Service &operator=(const Service &) = delete;

  base::Channel take() { return std::move(channel_); }

private:
  base::Channel channel_;
  base::Executor *executor_ = nullptr;
  std::thread thread_;
};

// The client's end of a context or a resource, closed when it is destroyed.
using End = std::unique_ptr<base::rpc::Client>;

End opened(base::Channel channel, uint64_t interfaceId) {
  return channel.valid() ? std::make_unique<base::rpc::Client>(std::move(channel), interfaceId)
                         : nullptr;
}

End makeContext(base::rpc::Client &gpu) {
  auto request = rpc::Gpu::Client(gpu).createContextRequest();
  request.setName("suite");
  request.setTimelines(1);
  auto made = request.send().wait();
  return made.ok() ? opened(made.handles.context.take(), rpc::GpuContext::kInterfaceId) : nullptr;
}

End makeBlob(base::rpc::Client &context) {
  auto request = rpc::GpuContext::Client(context).createBlobRequest();
  request.setMemory(kMemoryHost3d);
  request.setFlags(kBlobMappable);
  request.setBlobId(1);
  request.setSize(kSize);
  auto made = request.send().wait();
  return made.ok() ? opened(made.handles.resource.take(), rpc::GpuResource::kInterfaceId) : nullptr;
}

base::Channel share(base::rpc::Client &resource) {
  auto shared = rpc::GpuResource::Client(resource).shareRequest().send().wait();
  return shared.ok() ? shared.handles.resource.take() : base::Channel();
}

// Attaches what `resource` leads to, which is consumed.
End attach(base::rpc::Client &context, base::Channel resource, SystemCallError &error) {
  auto request = rpc::GpuContext::Client(context).attachRequest();
  request.handles.resource = std::move(resource);
  auto attached = request.send().wait();
  error = attached.status();
  return attached.ok() ? opened(attached.handles.resource.take(), rpc::GpuResource::kInterfaceId)
                       : nullptr;
}

bool destroyResource(base::rpc::Client &resource) {
  return rpc::GpuResource::Client(resource).destroyRequest().send().wait().ok();
}

// The command ID a resource says it has, or nothing if it is gone or is not kSize long.
std::optional<uint32_t> commandId(base::rpc::Client &resource) {
  auto answer = rpc::GpuResource::Client(resource).infoRequest().send().wait();
  if (!answer.ok() || (answer.results().getSize() != kSize)) {
    return std::nullopt;
  }
  return answer.results().getCommandId();
}

// Waits for `count` buffers to be left: the service learns that a channel has closed some time
// after it does.
bool leaves(int count) {
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while ((live != count) && (std::chrono::steady_clock::now() < until)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return live == count;
}
} // namespace

// How long the GPU service keeps a buffer (drivers/gpu.md#sharing-memory-between-contexts), over a
// backend that only counts them. A share keeps the memory once the context that made it has
// destroyed the resource or closed, and can still be attached, as a dma-buf is imported whatever
// became of its exporter: Chromium first draws some frames of a video after their decoder has gone.
int testGpuMemorySharing() {
  int failures = 0;
  auto check = [&](bool condition, const char *what) {
    if (!condition) {
      base::logError("GPU memory sharing: %s.", what);
      ++failures;
    }
    return condition;
  };

  Service service;
  base::rpc::Client gpu(service.take(), rpc::Gpu::kInterfaceId);
  auto maker = makeContext(gpu);
  auto user = makeContext(gpu);
  if (!check(maker && user, "the service made no contexts")) {
    return failures;
  }
  auto error = SystemCallError::kSuccess;

  // With no share, destroying a resource frees it, though its own channel is still open.
  auto alone = makeBlob(*maker);
  check(alone && (live == 1), "createBlob did not make a buffer");
  check(alone && destroyResource(*alone) && leaves(0), "a destroyed resource was not freed");
  check(alone && !commandId(*alone), "a destroyed resource still answers");

  // A share keeps it. It names nothing in the context that made it by then, and cannot be mapped,
  // but can be shared again and attached.
  auto made = makeBlob(*maker);
  auto kept = made ? opened(share(*made), rpc::GpuResource::kInterfaceId) : nullptr;
  if (check(made && kept, "a resource could not be shared")) {
    check(destroyResource(*made), "a shared resource could not be destroyed");
    made.reset();
    check(commandId(*kept) == 0u, "a share does not outlast the resource");
    check(rpc::GpuResource::Client(*kept).mapRequest().send().wait().status() ==
              SystemCallError::kCanceled,
          "a share of a destroyed resource could be mapped");
    auto attached = attach(*user, share(*kept), error);
    check(attached && commandId(*attached).value_or(0),
          "a share of a destroyed resource could not be attached");
    check(live == 1, "attaching a share did not attach its memory");

    // The attachment holds the memory alone, then the share does.
    attached.reset();
    check(attach(*user, share(*kept), error) != nullptr, "a share could be attached only once");
    kept.reset();
    check(leaves(0), "memory outlasted its last share and attachment");
  }

  // The same when the context closes, whose other resources go.
  auto lost = makeBlob(*maker);
  made = makeBlob(*maker);
  kept = made ? opened(share(*made), rpc::GpuResource::kInterfaceId) : nullptr;
  if (check(lost && made && kept, "a second resource could not be shared")) {
    maker.reset();
    check(leaves(1), "closing a context did not free what is not shared");
    check(!commandId(*lost), "a closed context's resource still answers");
    auto attached = attach(*user, share(*kept), error);
    check(attached != nullptr, "a share could not be attached once its context had closed");
    kept.reset();
    check(attached && commandId(*attached).value_or(0) && (live == 1),
          "an attachment does not outlast the share it came from");
    attached.reset();
    check(leaves(0), "memory outlasted its last attachment");
  }

  // What leads to no resource is still refused.
  auto pair = base::Channel::create();
  check(!attach(*user, std::move(pair.first), error) && (error == SystemCallError::kNotFound),
        "a channel to something else was attached");
  if (!failures) {
    base::logInfo("GPU memory sharing: checked.");
  }
  return failures;
}
} // namespace desktop
