/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The test GPU as Intel's
 *   Desktop Drivers
 **********************************************************/
#include "xe.h"
#include "../gpuservice/vdrm.h"
#include "../intelgpu/gt_registers.h"
#include "../intelgpu/queries.h"
#include "memory.h"

#include <algorithm>
#include <base/log.h>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <gpu/xe_native.h>
#include <map>
#include <vector>
// clang-format off
#include <virtio/virtio-gpu/drm_hw.h>
// clang-format on
#include <drm-uapi/drm_fourcc.h>
#include <drm-uapi/xe_drm.h>

namespace desktop::testgpu {
namespace {

namespace gt = intel_gpu::gt;
namespace xe = intel_gpu::xe;

constexpr uint64_t kPageSize = 4096;
constexpr uint16_t kDevice = 0xfd80;
constexpr uint8_t kRevision = 1;
constexpr uint32_t kTimestampHz = 19200000;
// The driver's own (intelgpu/native.h).
constexpr uint32_t kTimelines = 64;
constexpr uint32_t kPresentTimeline = kTimelines - 1;
constexpr uint32_t kSystemPlacement = 1u << 0;
constexpr uint64_t kAddressLimit = uint64_t{1} << 48;

template <typename T> const T &as(const uint8_t *command) {
  return *reinterpret_cast<const T *>(command);
}

// A hardware configuration table with one entry, which Mesa reads past: what it needs of this GPU
// it knows.
constexpr uint32_t kHwconfig[] = {1, 1, 1};

// The fuses the XPS 13 has, which the driver reads from its registers.
xe::Description describe(uint64_t used) {
  xe::Description description;
  description.deviceId = kDevice;
  description.revision = kRevision;
  description.referenceClock = kTimestampHz;
  description.facts = {gt::Facts{.version = 3003,
                                 .revision = 1,
                                 .geometryDss = {3, 0, 0},
                                 .computeDss = {3, 0, 0},
                                 .fuse3 = 0x100f0,
                                 .fuse4 = 0x11231,
                                 .l3BankEnable = 3,
                                 .dssPerGroup = 2},
                       gt::Facts{.media = true, .version = 3002, .mediaFuse = 0x10001}};
  description.euMask = 0xff;
  description.engines = {{DRM_XE_ENGINE_CLASS_RENDER, 0, 0},
                         {DRM_XE_ENGINE_CLASS_COPY, 0, 0},
                         {DRM_XE_ENGINE_CLASS_COMPUTE, 0, 0},
                         {DRM_XE_ENGINE_CLASS_VIDEO_DECODE, 0, 1},
                         {DRM_XE_ENGINE_CLASS_VIDEO_ENHANCE, 0, 1}};
  description.memoryTotal = kMostMemory;
  description.memoryUsed = used;
  description.hwconfig = kHwconfig;
  description.submissionVersion = (1 << 16) | (46 << 8);
  description.hucVersion = (10 << 16) | (3 << 8) | 3;
  description.maxPriority = 1;
  description.compression = true;
  return description;
}

struct Object : gpuservice::BackendObject {
  uint64_t size() const override { return memory->size; }
  std::shared_ptr<Memory> memory;
};

struct Queue {
  uint32_t vm = 0;
  uint32_t timeline = 0;
  bool binds = false;
};

class Context final : public gpuservice::VdrmContext {
public:
  explicit Context(const gpuservice::Client &client)
      : payer_(client.payer), owner_(client.owner()) {
    progress_.onLost([this] {
      if (auto *shared = reinterpret_cast<desktop_xe_shared *>(sharedHeader())) {
        __atomic_fetch_add(&shared->async_error, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&shared->banned_timelines, ~uint64_t{0}, __ATOMIC_RELEASE);
      }
    });
  }

  bool start(const char *&reason) { return progress_.allocatePage(reason); }

  const gpuservice::Progress &progress() const override { return progress_; }
  std::string describe() const override { return "with no hardware"; }

  const base::Pageset *createResponses(uint64_t size) override {
    return mapResponses(size, sizeof(desktop_xe_shared));
  }

  base::Async<std::optional<uint32_t>> execute(std::span<const uint8_t> bytes,
                                               uint32_t timeline) override {
    if (closing_ || lost_ || (timeline >= kPresentTimeline)) {
      co_return std::nullopt;
    }
    std::optional<uint32_t> submitted;
    if (!co_await runCommands(bytes, timeline, submitted)) {
      co_return std::nullopt;
    }
    if (!timeline) {
      submitted = done(0);
    }
    co_return submitted;
  }

  gpuservice::BackendObject *claim(uint64_t blobId, uint64_t size, uint32_t resourceId) override {
    auto found = unclaimed_.find(blobId);
    if ((found == unclaimed_.end()) || (size > found->second->size)) {
      return nullptr;
    }
    auto memory = std::move(found->second);
    unclaimed_.erase(found);
    return keep(std::move(memory), resourceId);
  }

  std::shared_ptr<gpuservice::BackendMemory>
  memory(const gpuservice::BackendObject &object) override {
    return static_cast<const Object &>(object).memory;
  }

  gpuservice::BackendObject *attach(const std::shared_ptr<gpuservice::BackendMemory> &memory,
                                    uint32_t resourceId) override {
    return keep(std::static_pointer_cast<Memory>(memory), resourceId);
  }

  const base::Pageset *view(gpuservice::BackendObject &object, MemoryCache &cache) override {
    cache = MemoryCache::kWriteBack;
    return &static_cast<Object &>(object).memory->pages;
  }

  void release(uint32_t resourceId) override { objects_.erase(resourceId); }

  base::Async<bool> close() override {
    closing_ = true;
    queues_.clear();
    vms_.clear();
    objects_.clear();
    unclaimed_.clear();
    releaseResponses();
    co_return true;
  }

  void lose() override {
    if (!lost_) {
      lost_ = true;
      progress_.lose();
    }
  }

protected:
  uint32_t requestSize(uint32_t command) const override {
    switch (command) {
    case DESKTOP_XE_NOP:
      return sizeof(desktop_xe_request);
    case DESKTOP_XE_DEVICE_QUERY:
      return sizeof(desktop_xe_device_query);
    case DESKTOP_XE_GEM_CREATE:
      return sizeof(desktop_xe_gem_create);
    case DESKTOP_XE_VM_CREATE:
      return sizeof(desktop_xe_vm_create);
    case DESKTOP_XE_VM_DESTROY:
      return sizeof(desktop_xe_vm_destroy);
    case DESKTOP_XE_VM_BIND:
      return sizeof(desktop_xe_vm_bind);
    case DESKTOP_XE_EXEC_QUEUE_CREATE:
      return sizeof(desktop_xe_exec_queue_create);
    case DESKTOP_XE_EXEC_QUEUE_DESTROY:
      return sizeof(desktop_xe_exec_queue_destroy);
    case DESKTOP_XE_EXEC_QUEUE_GET_PROPERTY:
      return sizeof(desktop_xe_exec_queue_get_property);
    case DESKTOP_XE_EXEC:
      return sizeof(desktop_xe_exec);
    default:
      return 0;
    }
  }

  base::Async<int> runCommand(const gpuservice::VdrmRequest &header, const uint8_t *command,
                              uint32_t timeline, std::optional<uint32_t> &submitted) override {
    // Only binds and batches run on a queue's timeline.
    if (timeline && (header.cmd != DESKTOP_XE_VM_BIND) && (header.cmd != DESKTOP_XE_EXEC)) {
      co_return -EINVAL;
    }
    switch (header.cmd) {
    case DESKTOP_XE_NOP:
      co_return 0;
    case DESKTOP_XE_DEVICE_QUERY:
      co_return deviceQuery(header, command);
    case DESKTOP_XE_GEM_CREATE:
      co_return gemCreate(as<desktop_xe_gem_create>(command));
    case DESKTOP_XE_VM_CREATE: {
      auto &response = answer<desktop_xe_vm_create_response>();
      response.vm_id = nextVm_++;
      vms_[response.vm_id];
      co_return 0;
    }
    case DESKTOP_XE_VM_DESTROY: {
      auto vm = as<desktop_xe_vm_destroy>(command).vm_id;
      auto used = std::any_of(queues_.begin(), queues_.end(),
                              [vm](const auto &queue) { return queue.second.vm == vm; });
      answer<desktop_xe_result>().ret = used ? -EBUSY : vms_.erase(vm) ? 0 : -ENOENT;
      co_return 0;
    }
    case DESKTOP_XE_VM_BIND:
      co_return vmBind(header, as<desktop_xe_vm_bind>(command), timeline, submitted);
    case DESKTOP_XE_EXEC_QUEUE_CREATE:
      co_return queueCreate(header, as<desktop_xe_exec_queue_create>(command));
    case DESKTOP_XE_EXEC_QUEUE_DESTROY:
      answer<desktop_xe_result>().ret =
          queues_.erase(as<desktop_xe_exec_queue_destroy>(command).exec_queue_id) ? 0 : -ENOENT;
      co_return 0;
    case DESKTOP_XE_EXEC_QUEUE_GET_PROPERTY:
      answer<desktop_xe_exec_queue_get_property_response>().value = lost_;
      co_return 0;
    case DESKTOP_XE_EXEC:
      co_return exec(as<desktop_xe_exec>(command), timeline, submitted);
    default:
      co_return -EINVAL;
    }
  }

  const std::string &owner() const override { return owner_; }

private:
  struct Mapping {
    uint64_t size = 0;
    std::shared_ptr<Memory> memory;
  };
  using Mappings = std::map<uint64_t, Mapping>;

  // Completes a submission on `timeline` at once, and returns its sequence.
  uint32_t done(uint32_t timeline) {
    auto sequence = progress_.nextSequence(timeline);
    progress_.complete(timeline, sequence);
    return sequence;
  }

  gpuservice::BackendObject *keep(std::shared_ptr<Memory> memory, uint32_t resourceId) {
    auto object = std::make_unique<Object>();
    object->memory = std::move(memory);
    object->resourceId = resourceId;
    auto *kept = object.get();
    objects_[resourceId] = std::move(object);
    return kept;
  }

  uint64_t used() const {
    uint64_t used = 0;
    for (const auto &[blob, memory] : unclaimed_) {
      used += memory->size;
    }
    for (const auto &[id, object] : objects_) {
      used += object->size();
    }
    return used;
  }

  // An engine's timestamp, which is the clock the query asks for at the GPU's rate.
  static int32_t engineCycles(std::span<const uint8_t> in, std::vector<uint8_t> &out) {
    drm_xe_query_engine_cycles cycles{};
    timespec now{};
    if (in.size() < sizeof(cycles)) {
      return -EINVAL;
    }
    memcpy(&cycles, in.data(), sizeof(cycles));
    if (clock_gettime(cycles.clockid, &now)) {
      return -EINVAL;
    }
    auto nanoseconds = static_cast<uint64_t>(now.tv_sec) * 1000000000 + now.tv_nsec;
    cycles.engine_cycles = static_cast<uint64_t>(now.tv_sec) * kTimestampHz +
                           static_cast<uint64_t>(now.tv_nsec) * kTimestampHz / 1000000000;
    cycles.cpu_timestamp = nanoseconds;
    cycles.cpu_delta = 1;
    cycles.width = 64;
    const auto *bytes = reinterpret_cast<const uint8_t *>(&cycles);
    out.assign(bytes, bytes + sizeof(cycles));
    return 0;
  }

  int deviceQuery(const gpuservice::VdrmRequest &header, const uint8_t *command) {
    const auto &request = as<desktop_xe_device_query>(command);
    if (header.len < sizeof(request) + uint64_t{request.in_size}) {
      return -EINVAL;
    }
    std::span<const uint8_t> in(request.in, request.in_size);
    std::vector<uint8_t> payload;
    int32_t error = 0;
    if (request.query == DRM_XE_DEVICE_QUERY_ENGINE_CYCLES) {
      error = engineCycles(in, payload);
    } else if (auto found = xe::answer(testgpu::describe(used()), request.query, in, error)) {
      payload = std::move(*found);
    }
    if (!error && (request.offset > payload.size())) {
      error = -EINVAL;
    }
    auto length = error ? 0 : std::min<size_t>(request.size, payload.size() - request.offset);
    auto bytes = answer(sizeof(desktop_xe_device_query_response) + length);
    auto &response = *reinterpret_cast<desktop_xe_device_query_response *>(bytes.data());
    response.ret = error;
    response.total_size = static_cast<uint32_t>(payload.size());
    response.len = static_cast<uint32_t>(length);
    if (length) {
      memcpy(response.payload, payload.data() + request.offset, length);
    }
    return 0;
  }

  int gemCreate(const desktop_xe_gem_create &request) {
    auto &response = answer<desktop_xe_gem_create_response>();
    auto size = (request.size + kPageSize - 1) & ~(kPageSize - 1);
    if (!request.blob_id || unclaimed_.contains(request.blob_id) || !request.size ||
        (request.size > kMostMemory) || (request.placement != kSystemPlacement)) {
      response.ret = -EINVAL;
      return 0;
    }
    auto memory = (used() + size <= kMostMemory) ? Memory::create(size, payer_) : nullptr;
    if (!memory) {
      response.ret = -ENOMEM;
      return 0;
    }
    unclaimed_[request.blob_id] = std::move(memory);
    response.size = size;
    return 0;
  }

  // Forgets what is mapped in [address, address + size), keeping what mappings have outside it.
  static void unmap(Mappings &mappings, uint64_t address, uint64_t size) {
    auto end = address + size;
    auto at = mappings.upper_bound(address);
    if ((at != mappings.begin()) && (std::prev(at)->first + std::prev(at)->second.size > address)) {
      --at;
    }
    while ((at != mappings.end()) && (at->first < end)) {
      auto start = at->first;
      auto mapping = std::move(at->second);
      mappings.erase(at);
      if (start < address) {
        mappings[start] = {address - start, mapping.memory};
      }
      if (start + mapping.size > end) {
        mappings[end] = {start + mapping.size - end, mapping.memory};
      }
      at = mappings.lower_bound(address);
      if ((at != mappings.end()) && (at->first == end)) {
        break;
      }
    }
  }

  // Warns once of memory mapped both compressed and not: on the real GPU, whoever maps it
  // uncompressed reads what the other wrote as noise. Nothing else shows it, as nothing is drawn.
  void checkCompression(Memory &memory, bool compressed) {
    if (memory.mapper.empty()) {
      memory.mapper = owner_;
      memory.compressed = compressed;
    } else if ((memory.compressed != compressed) && !memory.warned) {
      memory.warned = true;
      base::logWarning("GPU: %s maps a %llu KB buffer %s, which %s maps %s.", owner_.c_str(),
                       static_cast<unsigned long long>(memory.size >> 10),
                       compressed ? "compressed" : "uncompressed", memory.mapper.c_str(),
                       memory.compressed ? "compressed" : "uncompressed");
    }
  }

  int32_t bind(Mappings &mappings, const desktop_xe_bind_op &op) {
    if (op.op == DRM_XE_VM_BIND_OP_UNMAP_ALL) {
      auto object = objects_.find(op.res_id);
      if (object == objects_.end()) {
        return -ENOENT;
      }
      std::erase_if(mappings, [&object](const auto &entry) {
        return entry.second.memory == object->second->memory;
      });
      return 0;
    }
    if (!op.range || ((op.addr | op.range | op.obj_offset) % kPageSize) ||
        (op.addr >= kAddressLimit) || (op.range > kAddressLimit - op.addr)) {
      return -EINVAL;
    }
    if (op.op == DRM_XE_VM_BIND_OP_UNMAP) {
      unmap(mappings, op.addr, op.range);
      return 0;
    }
    if (op.op != DRM_XE_VM_BIND_OP_MAP) {
      return -EINVAL;
    }
    std::shared_ptr<Memory> memory;
    if (!(op.flags & DRM_XE_VM_BIND_FLAG_NULL)) {
      auto object = objects_.find(op.res_id);
      if (object == objects_.end()) {
        return -ENOENT;
      }
      memory = object->second->memory;
      // The PAT indices the driver takes (intelgpu/README.md#page-tables).
      if ((op.obj_offset > memory->size) || (op.range > memory->size - op.obj_offset) ||
          ((op.pat_index != 1) && (op.pat_index != gt::kPatCompressedCoherent))) {
        return -EINVAL;
      }
      checkCompression(*memory, op.pat_index == gt::kPatCompressedCoherent);
    }
    unmap(mappings, op.addr, op.range);
    mappings[op.addr] = {op.range, std::move(memory)};
    return 0;
  }

  int vmBind(const gpuservice::VdrmRequest &header, const desktop_xe_vm_bind &request,
             uint32_t timeline, std::optional<uint32_t> &submitted) {
    if (header.len < sizeof(request) + uint64_t{request.num_binds} * sizeof(desktop_xe_bind_op)) {
      return -EINVAL;
    }
    auto &response = answer<desktop_xe_result>();
    auto vm = vms_.find(request.vm_id);
    if (vm == vms_.end()) {
      response.ret = -ENOENT;
      return 0;
    }
    auto queue = queues_.find(request.exec_queue_id);
    if (request.exec_queue_id
            ? (queue == queues_.end()) || !queue->second.binds ||
                  (queue->second.timeline != timeline) || (queue->second.vm != request.vm_id)
            : timeline != 0) {
      return -EINVAL;
    }
    for (uint32_t index = 0; (index < request.num_binds) && !response.ret; ++index) {
      response.ret = bind(vm->second, request.ops[index]);
    }
    if (response.ret) {
      base::logWarning("GPU context for %s: a binding was refused (%d).", owner_.c_str(),
                       response.ret);
    }
    if (timeline) {
      submitted = done(timeline);
    }
    return 0;
  }

  int queueCreate(const gpuservice::VdrmRequest &header,
                  const desktop_xe_exec_queue_create &request) {
    if (header.len <
        sizeof(request) + uint64_t{request.num_placements} * sizeof(desktop_xe_engine)) {
      return -EINVAL;
    }
    auto &response = answer<desktop_xe_exec_queue_create_response>();
    if (!vms_.contains(request.vm_id)) {
      response.ret = -ENOENT;
      return 0;
    }
    auto binds = request.num_placements &&
                 (request.instances[0].engine_class == DRM_XE_ENGINE_CLASS_VM_BIND);
    auto engines = testgpu::describe(0).engines;
    auto offered = [&](const desktop_xe_engine &named) {
      return std::any_of(engines.begin(), engines.end(), [&named](const auto &engine) {
        return (engine.engineClass == named.engine_class) &&
               (engine.instance == named.engine_instance) && (engine.gt == named.gt_id);
      });
    };
    if ((request.width != 1) || !request.num_placements || request.flags ||
        (!binds &&
         std::none_of(request.instances, request.instances + request.num_placements, offered))) {
      response.ret = -EINVAL;
      return 0;
    }
    uint32_t timeline = 1;
    while (std::any_of(queues_.begin(), queues_.end(), [timeline](const auto &queue) {
      return queue.second.timeline == timeline;
    })) {
      ++timeline;
    }
    if (timeline >= kPresentTimeline) {
      response.ret = -ENOSPC;
      return 0;
    }
    auto id = nextQueue_++;
    queues_[id] = {request.vm_id, timeline, binds};
    response.exec_queue_id = id;
    response.timeline = timeline;
    return 0;
  }

  int exec(const desktop_xe_exec &request, uint32_t timeline, std::optional<uint32_t> &submitted) {
    auto queue = queues_.find(request.exec_queue_id);
    if ((queue == queues_.end()) || queue->second.binds || (queue->second.timeline != timeline) ||
        (request.num_batch_buffer > 1)) {
      return -EINVAL;
    }
    if (request.num_batch_buffer) {
      // What the GPU would fault on.
      const auto &mappings = vms_[queue->second.vm];
      auto address = request.address & (kAddressLimit - 1);
      auto after = mappings.upper_bound(address);
      if ((after == mappings.begin()) || !std::prev(after)->second.memory ||
          (address - std::prev(after)->first >= std::prev(after)->second.size)) {
        base::logWarning("GPU context for %s: its batch at %llx faulted, so it is lost.",
                         owner_.c_str(), static_cast<unsigned long long>(request.address));
        lose();
        return -ECANCELED;
      }
    }
    submitted = done(timeline);
    return 0;
  }

  const gpuservice::Payer payer_;
  const std::string owner_;
  gpuservice::Progress progress_;
  std::map<uint64_t, std::shared_ptr<Memory>> unclaimed_;
  std::map<uint32_t, std::unique_ptr<Object>> objects_;
  std::map<uint32_t, Mappings> vms_;
  std::map<uint32_t, Queue> queues_;
  uint32_t nextVm_ = 1;
  uint32_t nextQueue_ = 1;
  bool lost_ = false;
  bool closing_ = false;
};

class Backend final : public gpuservice::Backend {
public:
  ::GpuProtocol protocol() const override { return ::GpuProtocol::XE_NATIVE; }
  uint32_t capsetVersion() const override { return 0; }
  std::vector<uint8_t> capset() const override {
    virgl_renderer_capset_drm capset{};
    capset.version_major = DESKTOP_XE_VERSION_MAJOR;
    capset.version_minor = DESKTOP_XE_VERSION_MINOR;
    capset.context_type = DESKTOP_XE_CONTEXT_TYPE;
    desktop_xe_capset described{.pci_dev = 2,
                                .pci_revision_id = kRevision,
                                .pci_device_id = kDevice,
                                .version =
                                    (DESKTOP_XE_VERSION_MAJOR << 16) | DESKTOP_XE_VERSION_MINOR,
                                .max_queues = kPresentTimeline - 1,
                                .compressed_pat = gt::kPatCompressedCoherent};
    static_assert(sizeof(described) <= sizeof(capset.u));
    memcpy(&capset.u, &described, sizeof(described));
    const auto *bytes = reinterpret_cast<const uint8_t *>(&capset);
    return {bytes, bytes + sizeof(capset)};
  }
  uint64_t apertureSize(bool) const override { return kMostMemory; }
  uint32_t maxTimelines() const override { return kTimelines; }
  // The driver's own (intelgpu/native.cpp), so that Linux's windows are drawn on the GPU.
  std::vector<uint64_t> presentModifiers() const override {
    return {I915_FORMAT_MOD_4_TILED_LNL_CCS, I915_FORMAT_MOD_4_TILED};
  }
  uint32_t presentTimeline() const override { return kPresentTimeline; }

  std::unique_ptr<gpuservice::BackendContext> createContext(const gpuservice::Client &client,
                                                            const char *&reason) override {
    auto context = std::make_unique<Context>(client);
    return context->start(reason) ? std::move(context) : nullptr;
  }

  base::Async<gpuservice::Presented> present(gpuservice::BackendContext &,
                                             gpuservice::BackendObject &,
                                             const gpuservice::Presentation &,
                                             std::function<void()>) override {
    co_return {SystemCallError::kInvalid};
  }
};
} // namespace

gpuservice::Backend &xeBackend() {
  static Backend backend;
  return backend;
}
} // namespace desktop::testgpu
