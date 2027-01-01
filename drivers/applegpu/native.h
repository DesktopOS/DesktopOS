/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An Apple GPU's native context
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/backend.h"
#include "../gpuservice/server.h"
#include "../gpuservice/vdrm.h"
#include "client.h"

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace desktop::apple_gpu {
class AgxContext;
class Gpu;

// The GPU service's backend for a Mac's GPU, whose contexts speak Mesa's native context for it. See
// drivers/gpu.md#the-apple-native-context.
class AgxBackend final : public gpuservice::Backend {
public:
  // Zero, and one for each priority a queue can have.
  static constexpr uint32_t kTimelines = 5;

  AgxBackend(Gpu &gpu, gpuservice::Device &device);

  ::GpuProtocol protocol() const override { return ::GpuProtocol::ASAHI_NATIVE; }
  uint32_t capsetVersion() const override { return 0; }
  std::vector<uint8_t> capset() const override;
  uint64_t apertureSize(bool display) const override;
  uint32_t maxTimelines() const override { return kTimelines; }
  std::vector<uint64_t> presentModifiers() const override { return {}; }
  std::unique_ptr<gpuservice::BackendContext> createContext(const gpuservice::Client &client,
                                                            const char *&reason) override;
  uint32_t presentTimeline() const override { return kTimelines; }
  base::Async<gpuservice::Presented> present(gpuservice::BackendContext &context,
                                             gpuservice::BackendObject &object,
                                             const gpuservice::Presentation &presentation,
                                             std::function<void()> shown) override;

  // Who a hang is counted against.
  void serve(gpuservice::Server &server) { server_ = &server; }

  Gpu &gpu() { return gpu_; }
  gpuservice::Device &device() { return device_; }
  // The most memory a context may hold: half the machine's.
  uint64_t memoryLimit() const { return memoryLimit_; }

private:
  friend class AgxContext;
  Gpu &gpu_;
  gpuservice::Device &device_;
  gpuservice::Server *server_ = nullptr;
  uint64_t memoryLimit_;
};

// One client's context: its buffers, address spaces and queues.
class AgxContext final : public gpuservice::VdrmContext {
public:
  AgxContext(AgxBackend &backend, gpuservice::Client client);

  bool start(const char *&reason) { return progress_.allocatePage(reason); }

  const gpuservice::Progress &progress() const override { return progress_; }
  std::string describe() const override;
  const base::Pageset *createResponses(uint64_t size) override;
  base::Async<std::optional<uint32_t>> execute(std::span<const uint8_t> bytes,
                                               uint32_t timeline) override;
  gpuservice::BackendObject *claim(uint64_t blobId, uint64_t size, uint32_t resourceId) override;
  std::shared_ptr<gpuservice::BackendMemory>
  memory(const gpuservice::BackendObject &object) override;
  gpuservice::BackendObject *attach(const std::shared_ptr<gpuservice::BackendMemory> &memory,
                                    uint32_t resourceId) override;
  const base::Pageset *view(gpuservice::BackendObject &object, MemoryCache &cache) override;
  void release(uint32_t resourceId) override;
  base::Async<bool> close() override;
  void lose() override;

protected:
  uint32_t requestSize(uint32_t command) const override;
  base::Async<int> runCommand(const gpuservice::VdrmRequest &header, const uint8_t *command,
                              uint32_t timeline, std::optional<uint32_t> &submitted) override;
  const std::string &owner() const override { return owner_; }

private:
  // A buffer, which lasts while a resource, a channel or a mapping has it. The context that made it
  // may be gone before it is, and counts it until then.
  struct ClientMemory : gpuservice::BackendMemory {
    ~ClientMemory() override {
      if (counted) {
        *counted -= buffer->size();
      }
    }
    std::shared_ptr<Buffer> buffer;
    std::shared_ptr<uint64_t> counted;
    bool shareable = true;
  };
  struct Object : gpuservice::BackendObject {
    std::shared_ptr<ClientMemory> memory;
    uint64_t size() const override { return memory->buffer->size(); }
  };
  struct QueueEntry {
    std::unique_ptr<Queue> queue;
    uint32_t timeline = 0;
  };
  // What was submitted on a timeline, oldest first, and whether it has ended. Queues of one
  // priority share a timeline, so one can end before another submitted first.
  using Pending = std::deque<std::pair<uint32_t, bool>>;

  void failed();
  void ended(uint32_t timeline, uint32_t sequence, Outcome outcome);

  base::Async<int> ioctl(const gpuservice::VdrmRequest &header, const uint8_t *command);
  int getParameters(const uint8_t *command);
  int newBuffer(const uint8_t *command);
  int bind(const gpuservice::VdrmRequest &header, const uint8_t *command);
  int bindOne(ClientSpace &space, const uint8_t *from, size_t size);
  int bindObject(const uint8_t *command);
  base::Async<int> submit(const gpuservice::VdrmRequest &header, const uint8_t *command,
                          uint32_t timeline, std::optional<uint32_t> &submitted);

  AgxBackend &backend_;
  gpuservice::Client client_;
  std::string owner_;
  gpuservice::Progress progress_;
  std::map<uint32_t, std::shared_ptr<ClientMemory>> unclaimed_; // by blob
  std::map<uint32_t, std::unique_ptr<Object>> objects_;
  std::map<uint32_t, std::shared_ptr<ClientSpace>> spaces_;
  std::map<uint32_t, QueueEntry> queues_;
  TimeBuffers times_;
  std::array<Pending, AgxBackend::kTimelines> pending_;
  uint32_t nextId_ = 1;
  std::shared_ptr<uint64_t> used_ = std::make_shared<uint64_t>(0);
  bool closing_ = false;
  bool lost_ = false;
};
} // namespace desktop::apple_gpu
