/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The xe native context
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/backend.h"
#include "../gpuservice/server.h"
#include "../gpuservice/vdrm.h"
#include "gt_setup.h"
#include "memory.h"
#include "queries.h"
#include "submission.h"
#include "vm.h"

#include <deque>
#include <gpu/xe_native.h>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace desktop::intel_gpu {

class Gpu;
class XeContext;
struct DisplayTable;

// The Intel GPU's backend of the GPU service: contexts speaking the xe native context
// (<gpu/xe_native.h>, drivers/gpu.md#the-intel-native-context), whose VMs, exec queues and
// buffers are the driver's, their system memory charged to the client, and their buffers presented
// on the panel (README.md#presenting-from-the-gpu).
class XeBackend final : public gpuservice::Backend {
public:
  // The most timelines a context has: an exec queue on each but zero and the last, which presenting
  // completes on.
  static constexpr uint32_t kTimelines = 64;
  static constexpr uint32_t kPresentTimeline = kTimelines - 1;

  XeBackend(Gpu &gpu, gpuservice::Device &device);

  ::GpuProtocol protocol() const override { return ::GpuProtocol::XE_NATIVE; }
  uint32_t capsetVersion() const override { return 0; }
  std::vector<uint8_t> capset() const override;
  uint64_t apertureSize(bool display) const override;
  uint32_t maxTimelines() const override { return kTimelines; }
  std::vector<uint64_t> presentModifiers() const override;
  std::unique_ptr<gpuservice::BackendContext> createContext(const gpuservice::Client &client,
                                                            const char *&reason) override;
  uint32_t presentTimeline() const override { return kPresentTimeline; }
  base::Async<gpuservice::Presented> present(gpuservice::BackendContext &context,
                                             gpuservice::BackendObject &object,
                                             const gpuservice::Presentation &presentation,
                                             std::function<void()> shown) override;

  // Completes what the engines have finished on every context's timelines, and loses contexts
  // whose queues the GuC reset: after any interrupt.
  void retire(gpuservice::Server &server);

  // The client whose context has `queue`, if one of `server`'s clients'.
  std::optional<gpuservice::Client> clientOf(gpuservice::Server &server, const Queue &queue);

  // What one context may hold of system memory: half the machine's, as amdgpu's GTT comes to.
  uint64_t memoryLimit() const { return memoryLimit_; }

  Gpu &gpu() { return gpu_; }
  gpuservice::Device &device() { return device_; }

private:
  Gpu &gpu_;
  gpuservice::Device &device_;
  uint64_t memoryLimit_;
  // The application whose buffers each output last showed and their layout, so a change is logged:
  // the only record of which layouts, compressed or not, are presented.
  struct Shown {
    std::string application;
    uint64_t modifier = 0;
    bool operator==(const Shown &) const = default;
  };
  std::map<uint32_t, Shown> shown_;
};

// One client's xe native context: its buffers, VMs and exec queues, and the commands that make and
// use them.
class XeContext final : public gpuservice::VdrmContext {
public:
  XeContext(XeBackend &backend, gpuservice::Client client);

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

  // Completes the finished jobs' sequences, and bans queues the GuC reset, losing the context.
  void retire();

protected:
  uint32_t requestSize(uint32_t command) const override;
  base::Async<int> runCommand(const gpuservice::VdrmRequest &header, const uint8_t *command,
                              uint32_t timeline, std::optional<uint32_t> &submitted) override;
  const std::string &owner() const override { return owner_; }

private:
  // A buffer's memory, shared by the resources naming it (the one createBlob claimed and any
  // attached elsewhere), the channels that keep it once those are gone, and the mappings that keep
  // it until they are unmapped. `vm` is the VM it is private to, if any, which keeps it from being
  // shared.
  struct ClientMemory : gpuservice::BackendMemory {
    ~ClientMemory() override;
    std::unique_ptr<Buffer> buffer;
    uint32_t vm = 0;
    // What the context that made it holds, which it counts in until it is freed. The context may be
    // gone by then.
    std::shared_ptr<uint64_t> counted;
    // Where the display reads it through the GGTT, once it has been presented linear, until it
    // goes.
    Ggtt *ggtt = nullptr;
    uint32_t scanout = 0;
    // The display page table it was last presented tiled through, which each image shown through
    // it also holds.
    std::shared_ptr<DisplayTable> table;
    // Whether it may be compressed (not made with DRM_XE_GEM_CREATE_FLAG_NO_COMPRESSION), and
    // whether its flat CCS has been cleared, as it is before it is first used compressed.
    bool compressible = true;
    bool ccsCleared = false;
  };
  struct Object : gpuservice::BackendObject {
    std::shared_ptr<ClientMemory> memory;
    uint64_t size() const override { return memory->buffer->size(); }
  };
  // A range of a VM: `size` bytes of a buffer from `offset`, or of nothing.
  struct Mapping {
    uint64_t size = 0;
    uint64_t offset = 0;
    std::shared_ptr<ClientMemory> memory;
  };
  struct VmEntry {
    std::unique_ptr<Vm> vm;
    // Mappings by their start, which never overlap.
    std::map<uint64_t, Mapping> mappings;
  };
  struct QueueEntry {
    uint32_t vm = 0;
    uint32_t timeline = 0;
    // Null for a queue of the bind class, whose submissions are binds the driver carries out.
    std::unique_ptr<Queue> queue;
    // Each job's sequence on the queue, and on the timeline, oldest first.
    std::deque<std::pair<uint32_t, uint32_t>> pending;
    bool banned = false;
  };

  desktop_xe_shared *shared() const;
  void ban(QueueEntry &entry);
  xe::Description description() const;
  std::optional<std::pair<unsigned, const gt::Engine *>>
  engine(const desktop_xe_engine &named) const;
  int32_t engineCycles(std::span<const uint8_t> in, std::vector<uint8_t> &out);

  int deviceQuery(const gpuservice::VdrmRequest &header, const uint8_t *command);
  int gemCreate(const uint8_t *command);
  int vmCreate(const uint8_t *command);
  base::Async<int> vmDestroy(const uint8_t *command);
  base::Async<int> vmBind(const gpuservice::VdrmRequest &header, const uint8_t *command,
                          uint32_t timeline, std::optional<uint32_t> &submitted);
  int execQueueCreate(const gpuservice::VdrmRequest &header, const uint8_t *command);
  base::Async<int> execQueueDestroy(const uint8_t *command);
  int execQueueGetProperty(const uint8_t *command);
  base::Async<int> exec(const uint8_t *command, uint32_t timeline,
                        std::optional<uint32_t> &submitted);

  // Unmaps whatever lies in [address, address + size) in `entry`'s VM, keeping the parts of
  // mappings that straddle its ends, after the VM's work so far. -errno, or 0.
  base::Async<int> unmapRange(VmEntry &entry, uint64_t address, uint64_t size);
  base::Async<int> retireQueue(QueueEntry &entry);

  XeBackend &backend_;
  Gpu &gpu_;
  gpuservice::Client client_;
  // Whose work the context's is (Client::owner).
  std::string owner_;
  gpuservice::Progress progress_;
  std::map<uint32_t, std::shared_ptr<ClientMemory>> unclaimed_;
  std::map<uint32_t, std::unique_ptr<Object>> objects_;
  std::map<uint32_t, VmEntry> vms_;
  std::map<uint32_t, QueueEntry> queues_;
  uint32_t nextVm_ = 1;
  uint32_t nextQueue_ = 1;
  // How much memory the context made that is not yet freed, which memoryLimit bounds.
  std::shared_ptr<uint64_t> used_ = std::make_shared<uint64_t>(0);
  bool closing_ = false;
  bool lost_ = false;

  friend class XeBackend;
};
} // namespace desktop::intel_gpu
