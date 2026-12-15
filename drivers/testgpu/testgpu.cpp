/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A GPU with no hardware, for tests
 *   Desktop Drivers
 **********************************************************/
#include "../amdgpu/info.h"
#include "../amdgpu/pm4.h"
#include "../amdgpu/protocol.h"
#include "../amdgpu/smu.h"
#include "../gpuservice/connections.h"
#include "../gpuservice/vdrm.h"

#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <deque>
#include <device.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <string_view>
#include <utility>
#include <vector>

// Stands in for the AMD GPU driver where a test machine has none, so that Linux in a virtual
// machine has a GPU to reach. It describes a Picasso and serves Mesa's amdgpu native-context
// protocol through the same service the AMD driver does, with system memory for every buffer and
// the processor for a GPU: the only commands it carries out are writes of data to memory, and it
// skips the rest. Only a virtual machine's connections are served, so no other program finds a GPU
// that draws nothing. See services/vms.md#testing.

namespace desktop::amdgpu {
// What the description reaches of the hardware, which is not there: the graphics engine, always
// awake, and the SMU, which it asks for clocks only where DeviceFacts::maxEngineClock says there
// is one.
void Mmio::awakenGraphics() const {}
Smu::Answer Smu::send(uint16_t, std::optional<uint32_t>) const { return {}; }
bool Smu::Answer::ok() const { return false; }
} // namespace desktop::amdgpu

namespace desktop::testgpu {
namespace {

using amdgpu::kComputeTimeline;
using amdgpu::kGraphicsTimeline;
using amdgpu::kPresentTimeline;
using amdgpu::kTimelines;

constexpr uint64_t kPageSize = 4096;
// The memory one context may have, which is also the largest buffer.
constexpr uint64_t kMostMemory = uint64_t{256} << 20;
constexpr uint32_t kMostQuery = 1u << 20;
// The longest indirect buffer carried out.
constexpr uint32_t kMostIndirect = 4u << 20;

// How long each submission takes, so that a client finds it unfinished and has to wait.
constexpr auto kWorkTime = std::chrono::milliseconds(1);

// The scope only a program that runs a virtual machine declares (drivers/gpuservice).
constexpr std::string_view kGuestScope = "gpu-guest";

// GPU addresses are sign-extended from 48 bits.
constexpr uint64_t kAddressMask = amdgpu::kVaSize - 1;

// A Ryzen 5 PRO 3500U's graphics.
amdgpu::DeviceFacts facts() {
  amdgpu::DeviceFacts facts;
  facts.device = 0x15d8;
  facts.pciRevision = 0xd2;
  facts.chipRevision = 1;
  facts.externalRevision = 0x41;
  facts.layout = {.shaderEngines = 1,
                  .cusPerShaderArray = 11,
                  .shaderArraysPerEngine = 1,
                  .backendsPerEngine = 2,
                  .textureChannelCaches = 4,
                  .gprs = 256,
                  .maxGsThreads = 32,
                  .gsTableDepth = 32,
                  .gsPrimBufferDepth = 1792,
                  .parameterCacheDepth = 1024,
                  .doubleOffchipLdsBuffer = 1,
                  .waveSize = 64};
  facts.cuBitmap[0][0] = 0xff;
  facts.alwaysOnBitmap[0][0] = 0xf;
  facts.activeCus = 8;
  facts.alwaysOnMask = 0xff;
  facts.enabledBackends = 3;
  facts.gbAddrConfig = 0x24000042;
  facts.pcieGen = 3;
  facts.pcieLanes = 16;
  facts.marketingName = "Test GPU";
  return facts;
}

struct Device : gpuservice::Device {
  const amdgpu::DeviceInfo &info;
};

// A buffer's memory, held by every context it is a resource of and by the mappings of it. Its
// clients' views end with it.
struct Memory {
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *bytes = nullptr;
  uint64_t size = 0;

  static std::shared_ptr<Memory> create(uint64_t size, const gpuservice::Payer &payer) {
    auto memory = std::make_shared<Memory>();
    try {
      memory->size = size;
      memory->pages = base::PagesetRef::create(static_cast<size_t>(size), kPagesetRevocable);
      gpuservice::charge(memory->pages, payer);
      memory->pages.alloc(0, static_cast<size_t>(size));
      memory->mapping = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(size));
      memory->bytes = reinterpret_cast<uint8_t *>(memory->mapping.map(
          memory->pages, static_cast<size_t>(size), MemoryPermissions::kReadWrite,
          MemoryCache::kWriteBack, 0, memory->mapping.start()));
    } catch (const std::exception &) {
      return nullptr;
    }
    return memory;
  }

  ~Memory() {
    mapping = {};
    if (pages.valid()) {
      pages.revoke();
    }
  }
};

struct Object : gpuservice::BackendObject {
  uint64_t size() const override { return memory->size; }
  std::shared_ptr<Memory> memory;
  // GEM_NEW's request and SET_METADATA's, which BO_QUERY_INFO reports.
  uint64_t allocated = 0;
  uint64_t alignment = 0;
  uint32_t heap = 0;
  uint64_t flags = 0;
  uint64_t metadataFlags = 0;
  uint64_t tiling = 0;
  std::vector<uint32_t> metadata;
};

// A part of the address space, by where it starts.
struct Mapping {
  std::shared_ptr<Memory> memory;
  uint64_t offset = 0;
  uint64_t size = 0;
  uint32_t resource = 0;
};
using Mappings = std::map<uint64_t, Mapping>;

// What a submission asks for, carried out in the order submitted, in the address space as it was
// then: the client may free a buffer before work that uses it is done.
struct Work {
  struct Buffer {
    uint64_t address;
    uint32_t size;
  };
  uint32_t timeline = 0;
  uint32_t sequence = 0;
  std::vector<Buffer> buffers;
  std::shared_ptr<const Mappings> mappings;
  // Where the sequence is written once the work is done, or null.
  std::shared_ptr<Memory> fenceMemory;
  uint32_t fenceOffset = 0;
};

class Context final : public gpuservice::VdrmContext {
public:
  Context(Device &device, const gpuservice::Client &client)
      : device_(device), payer_(client.payer), owner_(client.owner()),
        timer_(base::Timer::create()) {}

  bool start(const char *&reason) { return progress_.allocatePage(reason); }

  const gpuservice::Progress &progress() const override { return progress_; }
  std::string describe() const override { return "with no hardware"; }

  const base::Pageset *createResponses(uint64_t size) override {
    return mapResponses(size, sizeof(amdvgpu_shmem));
  }

  base::Async<std::optional<uint32_t>> execute(std::span<const uint8_t> bytes,
                                               uint32_t timeline) override {
    if (closing_ || (timeline >= kTimelines)) {
      co_return std::nullopt;
    }
    std::optional<uint32_t> submitted;
    if (!co_await runCommands(bytes, timeline, submitted)) {
      co_return std::nullopt;
    }
    if (!timeline) {
      submitted = progress_.nextSequence(0);
      progress_.complete(0, *submitted);
    }
    co_return submitted;
  }

  gpuservice::BackendObject *claim(uint64_t blobId, uint64_t size, uint32_t resourceId) override {
    auto found = unclaimed_.find(blobId);
    if ((found == unclaimed_.end()) || (size > found->second->size())) {
      return nullptr;
    }
    auto object = std::move(found->second);
    unclaimed_.erase(found);
    return keep(std::move(object), resourceId);
  }

  gpuservice::BackendObject *attach(const gpuservice::BackendContext &,
                                    const gpuservice::BackendObject &foreign,
                                    uint32_t resourceId) override {
    return keep(std::make_unique<Object>(static_cast<const Object &>(foreign)), resourceId);
  }

  const base::Pageset *view(gpuservice::BackendObject &object, MemoryCache &cache) override {
    cache = MemoryCache::kWriteBack;
    return &static_cast<Object &>(object).memory->pages;
  }

  void release(uint32_t resourceId) override {
    if (objects_.erase(resourceId)) {
      std::erase_if(changing(), [resourceId](const auto &entry) {
        return entry.second.resource == resourceId;
      });
    }
  }

  base::Async<bool> close() override {
    closing_ = true;
    while (working_) {
      co_await device_.retired;
    }
    mappings_->clear();
    objects_.clear();
    unclaimed_.clear();
    revokeResponses();
    co_return true;
  }

  void lose() override {
    if (!lost_) {
      lost_ = true;
      reportError();
      progress_.lose();
      device_.retired.notify();
    }
  }

protected:
  uint32_t requestSize(uint32_t command) const override {
    switch (command) {
    case AMDGPU_CCMD_QUERY_INFO:
      return sizeof(amdgpu_ccmd_query_info_req);
    case AMDGPU_CCMD_GEM_NEW:
      return sizeof(amdgpu_ccmd_gem_new_req);
    case AMDGPU_CCMD_BO_VA_OP:
      return sizeof(amdgpu_ccmd_bo_va_op_req);
    case AMDGPU_CCMD_CS_SUBMIT:
      return sizeof(amdgpu_ccmd_cs_submit_req);
    case AMDGPU_CCMD_SET_METADATA:
      return sizeof(amdgpu_ccmd_set_metadata_req);
    case AMDGPU_CCMD_BO_QUERY_INFO:
      return sizeof(amdgpu_ccmd_bo_query_info_req);
    case AMDGPU_CCMD_CREATE_CTX:
      return sizeof(amdgpu_ccmd_create_ctx_req);
    default:
      return 0;
    }
  }

  base::Async<int> runCommand(const gpuservice::VdrmRequest &header, const uint8_t *command,
                              uint32_t timeline, std::optional<uint32_t> &submitted) override {
    switch (header.cmd) {
    case AMDGPU_CCMD_QUERY_INFO:
      co_return queryInfo(*reinterpret_cast<const amdgpu_ccmd_query_info_req *>(command));
    case AMDGPU_CCMD_GEM_NEW:
      co_return gemNew(*reinterpret_cast<const amdgpu_ccmd_gem_new_req *>(command));
    case AMDGPU_CCMD_BO_VA_OP:
      co_return bufferVaOp(*reinterpret_cast<const amdgpu_ccmd_bo_va_op_req *>(command));
    case AMDGPU_CCMD_CS_SUBMIT:
      co_return submit(command, header.len, timeline, submitted);
    case AMDGPU_CCMD_SET_METADATA:
      co_return setMetadata(*reinterpret_cast<const amdgpu_ccmd_set_metadata_req *>(command),
                            header.len);
    case AMDGPU_CCMD_BO_QUERY_INFO:
      co_return bufferQueryInfo(*reinterpret_cast<const amdgpu_ccmd_bo_query_info_req *>(command));
    case AMDGPU_CCMD_CREATE_CTX: {
      const auto &request = *reinterpret_cast<const amdgpu_ccmd_create_ctx_req *>(command);
      auto &answer = this->answer<amdgpu_ccmd_create_ctx_rsp>();
      if (!(request.flags & AMDGPU_CCMD_CREATE_CTX_DESTROY)) {
        answer.ctx_id = ++contexts_;
      }
      co_return 0;
    }
    default:
      co_return -EINVAL;
    }
  }

  const std::string &owner() const override { return owner_; }

private:
  // The address space to change, which is a copy where work still needs it as it is.
  Mappings &changing() {
    if (mappings_.use_count() > 1) {
      mappings_ = std::make_shared<Mappings>(*mappings_);
    }
    return *mappings_;
  }

  void reportError() {
    if (auto *shared = reinterpret_cast<amdvgpu_shmem *>(sharedHeader())) {
      __atomic_fetch_add(&shared->async_error, 1u, __ATOMIC_RELEASE);
    }
  }

  gpuservice::BackendObject *keep(std::unique_ptr<Object> object, uint32_t resourceId) {
    object->resourceId = resourceId;
    auto *kept = object.get();
    objects_[resourceId] = std::move(object);
    return kept;
  }

  Object *object(uint32_t resourceId) {
    auto found = objects_.find(resourceId);
    return (found == objects_.end()) ? nullptr : found->second.get();
  }

  uint64_t used() const {
    uint64_t used = 0;
    for (const auto &[blob, object] : unclaimed_) {
      used += object->size();
    }
    for (const auto &[id, object] : objects_) {
      used += object->size();
    }
    return used;
  }

  int queryInfo(const amdgpu_ccmd_query_info_req &request) {
    auto size = request.info.return_size;
    if (size > kMostQuery) {
      return -EINVAL;
    }
    auto bytes = this->answer(sizeof(amdgpu_ccmd_query_info_rsp) + size);
    amdgpu::MemoryReport memory{kMostMemory, 0, kMostMemory, used()};
    reinterpret_cast<amdgpu_ccmd_query_info_rsp *>(bytes.data())->hdr.ret = device_.info.answer(
        request.info, bytes.subspan(sizeof(amdgpu_ccmd_query_info_rsp), size), memory, {});
    return 0;
  }

  int gemNew(const amdgpu_ccmd_gem_new_req &request) {
    auto size = (request.r.alloc_size + kPageSize - 1) & ~(kPageSize - 1);
    auto refused = [this](int error) {
      reportError();
      return error;
    };
    if (!request.blob_id || unclaimed_.contains(request.blob_id) || !request.r.alloc_size ||
        (request.r.alloc_size > kMostMemory)) {
      return refused(-EINVAL);
    }
    auto memory = (used() + size <= kMostMemory) ? Memory::create(size, payer_) : nullptr;
    if (!memory) {
      return refused(-ENOMEM);
    }
    auto object = std::make_unique<Object>();
    object->memory = std::move(memory);
    object->allocated = request.r.alloc_size;
    object->alignment = request.r.phys_alignment;
    object->heap = request.r.preferred_heap;
    object->flags = request.r.flags;
    unclaimed_[request.blob_id] = std::move(object);
    return 0;
  }

  int bufferVaOp(const amdgpu_ccmd_bo_va_op_req &request) {
    auto &answer = this->answer<amdgpu_ccmd_rsp>();
    auto address = request.va & kAddressMask;
    auto *found = object(request.res_id);
    auto refuse = [&] {
      answer.ret = -EINVAL;
      reportError();
      return 0;
    };
    if (!found || request.flags2 || (address < amdgpu::kVaReservedBottom) ||
        ((address | request.offset) % kPageSize) || !request.vm_map_size ||
        (request.vm_map_size > kMostMemory)) {
      return refuse();
    }
    auto size = (request.vm_map_size + kPageSize - 1) & ~(kPageSize - 1);
    if (request.op == AMDGPU_VA_OP_UNMAP) {
      auto &mappings = changing();
      auto mapping = mappings.find(address);
      if ((mapping == mappings.end()) || (mapping->second.resource != request.res_id)) {
        return refuse();
      }
      mappings.erase(mapping);
      return 0;
    }
    if ((request.op != AMDGPU_VA_OP_MAP) || (request.offset > found->size()) ||
        (size > found->size() - request.offset)) {
      return refuse();
    }
    auto &mappings = changing();
    auto after = mappings.lower_bound(address);
    if ((after != mappings.end()) && (after->first < address + size)) {
      return refuse();
    }
    if (after != mappings.begin()) {
      auto before = std::prev(after);
      if (before->first + before->second.size > address) {
        return refuse();
      }
    }
    mappings[address] = {found->memory, request.offset, size, request.res_id};
    return 0;
  }

  int setMetadata(const amdgpu_ccmd_set_metadata_req &request, uint32_t length) {
    auto &answer = this->answer<amdgpu_ccmd_rsp>();
    auto *found = object(request.res_id);
    if (!found || (request.size_metadata > 64 * sizeof(uint32_t)) || (request.size_metadata % 4) ||
        (sizeof(request) + request.size_metadata > length)) {
      return answer.ret = -EINVAL;
    }
    found->metadataFlags = request.flags;
    found->tiling = request.tiling_info;
    found->metadata.resize(request.size_metadata / sizeof(uint32_t));
    memcpy(found->metadata.data(), request.umd_metadata, request.size_metadata);
    return 0;
  }

  int bufferQueryInfo(const amdgpu_ccmd_bo_query_info_req &request) {
    auto &answer = this->answer<amdgpu_ccmd_bo_query_info_rsp>();
    auto *found = object(request.res_id);
    if (!found) {
      answer.hdr.ret = -EINVAL;
      return 0;
    }
    auto &info = answer.info;
    info.alloc_size = found->allocated;
    info.phys_alignment = found->alignment;
    info.preferred_heap = found->heap;
    info.alloc_flags = found->flags;
    info.metadata.flags = found->metadataFlags;
    info.metadata.tiling_info = found->tiling;
    info.metadata.size_metadata = static_cast<uint32_t>(found->metadata.size() * sizeof(uint32_t));
    memcpy(info.metadata.umd_metadata, found->metadata.data(), info.metadata.size_metadata);
    return 0;
  }

  int submit(const uint8_t *command, uint32_t length, uint32_t timeline,
             std::optional<uint32_t> &submitted) {
    const auto &request = *reinterpret_cast<const amdgpu_ccmd_cs_submit_req *>(command);
    auto &answer = this->answer<amdgpu_ccmd_rsp>();
    auto refuse = [&](int error, const char *why) {
      base::logWarning("GPU context for %s: a submission was refused: %s.", owner_.c_str(), why);
      reportError();
      return answer.ret = error;
    };
    if (lost_) {
      return refuse(-ECANCELED, "the context is lost");
    }
    if ((request.ring_idx != timeline) ||
        ((timeline != kGraphicsTimeline) && (timeline != kComputeTimeline)) || !request.ctx_id ||
        (request.ctx_id > contexts_)) {
      return refuse(-EINVAL, "it names no ring or context of this context's");
    }
    struct Descriptor {
      uint16_t chunk;
      uint16_t dwords;
      uint32_t offset;
    };
    auto start = sizeof(request) + size_t{request.num_chunks} * sizeof(Descriptor);
    if ((request.num_chunks > AMDGPU_CCMD_CS_SUBMIT_MAX_NUM_CHUNKS) || (start > length)) {
      return refuse(-EINVAL, "its chunks run past it");
    }
    Work work{.timeline = timeline};
    for (uint32_t index = 0; index < request.num_chunks; ++index) {
      Descriptor descriptor;
      memcpy(&descriptor, request.payload + index * sizeof(descriptor), sizeof(descriptor));
      auto size = size_t{descriptor.dwords} * 4;
      if ((start + descriptor.offset > length) || (size > length - start - descriptor.offset)) {
        return refuse(-EINVAL, "a chunk runs past it");
      }
      const auto *data = command + start + descriptor.offset;
      if (descriptor.chunk == AMDGPU_CHUNK_ID_IB) {
        drm_amdgpu_cs_chunk_ib buffer;
        if (size != sizeof(buffer)) {
          return refuse(-EINVAL, "an indirect buffer is malformed");
        }
        memcpy(&buffer, data, sizeof(buffer));
        if (!buffer.ib_bytes || (buffer.ib_bytes % 4) || (buffer.ib_bytes > kMostIndirect)) {
          return refuse(-EINVAL, "an indirect buffer has no size it can have");
        }
        work.buffers.push_back({buffer.va_start & kAddressMask, buffer.ib_bytes});
      } else if (descriptor.chunk == AMDGPU_CHUNK_ID_FENCE) {
        drm_amdgpu_cs_chunk_fence fence;
        if (size < sizeof(fence)) {
          return refuse(-EINVAL, "its user fence is malformed");
        }
        memcpy(&fence, data, sizeof(fence));
        auto *found = object(fence.handle);
        if (!found || (fence.offset % sizeof(uint64_t)) ||
            (uint64_t{fence.offset} + sizeof(uint64_t) > found->size())) {
          return refuse(-EINVAL, "its user fence is in no buffer");
        }
        work.fenceMemory = found->memory;
        work.fenceOffset = fence.offset;
      } else if (descriptor.chunk == AMDGPU_CHUNK_ID_BO_HANDLES) {
        for (size_t at = 0; at + sizeof(drm_amdgpu_bo_list_entry) <= size;
             at += sizeof(drm_amdgpu_bo_list_entry)) {
          drm_amdgpu_bo_list_entry entry;
          memcpy(&entry, data + at, sizeof(entry));
          if (!object(entry.bo_handle)) {
            return refuse(-EINVAL, "its buffer list names an unknown buffer");
          }
        }
      }
      // Dependencies are on earlier work, which has always run.
    }
    if (work.buffers.empty()) {
      return refuse(-EINVAL, "it has no indirect buffer");
    }
    work.sequence = progress_.nextSequence(timeline);
    work.mappings = mappings_;
    submitted = work.sequence;
    queue_.push_back(std::move(work));
    if (!working_) {
      working_ = true;
      device_.executor.spawn(carryOut());
    }
    return 0;
  }

  // Carries out what is submitted, one submission at a time, until there is none.
  base::Task carryOut() {
    while (!queue_.empty()) {
      timer_.setAfter(kWorkTime);
      (void)co_await base::Awaitable(device_.executor, timer_.handle());
      auto work = std::move(queue_.front());
      queue_.pop_front();
      for (const auto &buffer : work.buffers) {
        if (!lost_ && !run(*work.mappings, buffer)) {
          base::logWarning("GPU context for %s: its work at %llx faulted, so it is lost.",
                           owner_.c_str(), static_cast<unsigned long long>(buffer.address));
          lose();
        }
      }
      if (lost_) {
        progress_.abandon(work.timeline, work.sequence);
      } else {
        if (work.fenceMemory) {
          __atomic_store_n(reinterpret_cast<uint64_t *>(work.fenceMemory->bytes + work.fenceOffset),
                           uint64_t{work.sequence}, __ATOMIC_RELEASE);
        }
        progress_.complete(work.timeline, work.sequence);
      }
      device_.retired.notify();
    }
    working_ = false;
    device_.retired.notify();
  }

  // Copies `size` bytes between `bytes` and the memory mapped at `address`. False if any of it is
  // not mapped.
  static bool transfer(const Mappings &mappings, uint64_t address, void *bytes, size_t size,
                       bool writes) {
    auto *at = static_cast<uint8_t *>(bytes);
    while (size) {
      auto after = mappings.upper_bound(address);
      if (after == mappings.begin()) {
        return false;
      }
      const auto &[start, mapping] = *std::prev(after);
      if (address - start >= mapping.size) {
        return false;
      }
      auto count = static_cast<size_t>(std::min<uint64_t>(size, mapping.size - (address - start)));
      auto *memory = mapping.memory->bytes + mapping.offset + (address - start);
      if (writes) {
        memcpy(memory, at, count);
      } else {
        memcpy(at, memory, count);
      }
      at += count;
      address += count;
      size -= count;
    }
    return true;
  }

  // Carries out the packets of one indirect buffer. False if it reaches memory that is not mapped,
  // or is not packets.
  static bool run(const Mappings &mappings, const Work::Buffer &buffer) {
    std::vector<uint32_t> words(buffer.size / 4);
    if (!transfer(mappings, buffer.address, words.data(), buffer.size, false)) {
      return false;
    }
    for (size_t at = 0; at < words.size();) {
      auto header = words[at++];
      auto type = header >> 30;
      if ((type == 2) || (header == amdgpu::pm4::kNop)) {
        continue;
      }
      size_t count = ((header >> 16) & 0x3fff) + 1;
      if ((type != 3) || (count > words.size() - at)) {
        return false;
      }
      auto *body = &words[at];
      if ((((header >> 8) & 0xff) == amdgpu::pm4::kOpWriteData) && (count > 3) &&
          ((body[0] & (0xfu << 8)) == amdgpu::pm4::kWriteDataDstMemory)) {
        auto address = (uint64_t{body[1]} | (uint64_t{body[2]} << 32)) & kAddressMask;
        if (!transfer(mappings, address, body + 3, (count - 3) * 4, true)) {
          return false;
        }
      }
      at += count;
    }
    return true;
  }

  Device &device_;
  const gpuservice::Payer payer_;
  const std::string owner_;
  base::Timer timer_;
  gpuservice::Progress progress_;
  std::map<uint64_t, std::unique_ptr<Object>> unclaimed_;
  std::map<uint32_t, std::unique_ptr<Object>> objects_;
  std::shared_ptr<Mappings> mappings_ = std::make_shared<Mappings>();
  // CREATE_CTX's contexts, which are numbered from 1.
  uint32_t contexts_ = 0;
  std::deque<Work> queue_;
  bool working_ = false;
  bool lost_ = false;
  bool closing_ = false;
};

class Backend final : public gpuservice::Backend {
public:
  explicit Backend(Device &device) : device_(device) {}

  ::GpuProtocol protocol() const override { return ::GpuProtocol::AMDGPU_NATIVE; }
  uint32_t capsetVersion() const override { return 0; }
  std::vector<uint8_t> capset() const override { return device_.info.capset(); }
  uint64_t apertureSize(bool) const override { return kMostMemory; }
  uint32_t maxTimelines() const override { return kTimelines; }
  std::vector<uint64_t> presentModifiers() const override { return {}; }
  uint32_t presentTimeline() const override { return kPresentTimeline; }

  std::unique_ptr<gpuservice::BackendContext> createContext(const gpuservice::Client &client,
                                                            const char *&reason) override {
    auto context = std::make_unique<Context>(device_, client);
    return context->start(reason) ? std::move(context) : nullptr;
  }

  base::Async<gpuservice::Presented> present(gpuservice::BackendContext &,
                                             gpuservice::BackendObject &,
                                             const gpuservice::Presentation &,
                                             std::function<void()>) override {
    co_return {SystemCallError::kInvalid};
  }

private:
  Device &device_;
};

class Driver final : public rpc::Provider::Service,
                     public rpc::DriverProvider::Service,
                     public rpc::DeviceProvider::Service {
public:
  explicit Driver(base::Executor &executor)
      : executor_(executor), info_(registers_, facts()), device_{{executor}, info_},
        backend_(device_), connections_(executor) {}

  // The Device Manager, as a client of driver.testgpu.
  base::rpc::Handled connect(rpc::Provider::Service::ConnectContext context) override {
    managers_.push_back(std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), *this));
    managers_.back()->start();
    context.reply();
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    if (server_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    server_ = std::make_unique<gpuservice::Server>(device_, backend_,
                                                   context.params().getDevice().getName().cStr());
    connections_.gate().open(server_.get());
    auto pair = base::Channel::create();
    provider_ =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), *this);
    provider_->start();
    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

  // A program opening the GPU.
  base::rpc::Handled connect(rpc::DeviceProvider::Service::ConnectContext context) override {
    auto scopes = context.params().getScopes();
    if (std::none_of(scopes.begin(), scopes.end(),
                     [](auto scope) { return std::string_view(scope.cStr()) == kGuestScope; })) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    connections_.connect(context);
    co_return;
  }

private:
  base::Executor &executor_;
  // No registers: each reads as zero.
  amdgpu::Mmio registers_{nullptr, 0, amdgpu::kVega10Bases};
  amdgpu::DeviceInfo info_;
  Device device_;
  Backend backend_;
  gpuservice::Connections connections_;
  std::unique_ptr<gpuservice::Server> server_;
  std::unique_ptr<rpc::DeviceProvider::Server> provider_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> managers_;
};
} // namespace
} // namespace desktop::testgpu

int main() {
  using namespace desktop;

  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }
  testgpu::Driver driver(executor);
  rpc::Provider::Server server(executor, base::Channel(provider), driver);
  server.start();
  executor.run();
  base::logError("Executor returned unexpectedly.");
  return 1;
}
