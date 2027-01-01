/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An Apple GPU's native context
 *   Desktop Drivers
 **********************************************************/
#include "native.h"

#include "gpu.h"

#include <algorithm>
#include <base/log.h>
#include <base/system/system.h>
#include <cerrno>
#include <cstring>
#include <exception>
// clang-format off
#include <virtio/virtio-gpu/drm_hw.h>
#include <asahi/lib/asahi_proto.h>
// clang-format on

namespace desktop::apple_gpu {
namespace {
// The protocol as virglrenderer has it.
constexpr uint32_t kContextType = 4;
constexpr uint32_t kWireFormat = 2;
constexpr uint32_t kCommandAlignment = 4;

// What a context may hold where the machine's memory is unknown.
constexpr uint64_t kFallbackLimit = uint64_t{2} << 30;

// The M1 Pro's.
constexpr uint32_t kChip = 0x6000;
constexpr uint32_t kHighestFrequency = 1296000; // in kHz

constexpr size_t kLongestPayload = 128;

template <typename Type> const Type &as(const uint8_t *command) {
  return *reinterpret_cast<const Type *>(command);
}

// What DRM_ASAHI_BIND_READ and DRM_ASAHI_BIND_WRITE ask for, or nothing for neither or for more.
std::optional<Protection> protectionOf(uint32_t flags) {
  switch (flags) {
  case DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE:
    return protection::kGpu;
  case DRM_ASAHI_BIND_READ:
    return protection::kGpuRead;
  case DRM_ASAHI_BIND_WRITE:
    return protection::kGpuWrite;
  default:
    return std::nullopt;
  }
}

// The time as the GPU has it: what its timer, which is the processor's, counts, in nanoseconds.
uint64_t gpuTime() {
  uint64_t count = 0;
  uint64_t frequency = 0;
  asm volatile("isb\n"
               "mrs %0, cntvct_el0\n"
               "mrs %1, cntfrq_el0"
               : "=r"(count), "=r"(frequency));
  constexpr uint64_t kSecond = 1000000000;
  return count / frequency * kSecond + count % frequency * kSecond / frequency;
}
} // namespace

AgxBackend::AgxBackend(Gpu &gpu, gpuservice::Device &device)
    : gpu_(gpu), device_(device), memoryLimit_(kFallbackLimit) {
  SystemMemoryInfo memory{};
  if (base::systemMemoryInfo(&memory) == SystemCallError::kSuccess) {
    memoryLimit_ = memory.totalPages * memory.pageSize / 2;
  }
}

std::vector<uint8_t> AgxBackend::capset() const {
  virgl_renderer_capset_drm capset{};
  capset.wire_format_version = kWireFormat;
  capset.context_type = kContextType;
  auto *bytes = reinterpret_cast<const uint8_t *>(&capset);
  return {bytes, bytes + sizeof(capset)};
}

uint64_t AgxBackend::apertureSize(bool) const { return memoryLimit_; }

std::unique_ptr<gpuservice::BackendContext>
AgxBackend::createContext(const gpuservice::Client &client, const char *&reason) {
  auto context = std::make_unique<AgxContext>(*this, client);
  return context->start(reason) ? std::move(context) : nullptr;
}

// The displays are another driver's.
base::Async<gpuservice::Presented> AgxBackend::present(gpuservice::BackendContext &,
                                                       gpuservice::BackendObject &,
                                                       const gpuservice::Presentation &,
                                                       std::function<void()>) {
  co_return gpuservice::Presented{.error = SystemCallError::kNoCall};
}

AgxContext::AgxContext(AgxBackend &backend, gpuservice::Client client)
    : VdrmContext(kCommandAlignment), backend_(backend), client_(std::move(client)),
      owner_(client_.owner()) {
  progress_.onLost([this] { failed(); });
}

std::string AgxContext::describe() const {
  return "with " + std::to_string(spaces_.size()) + " address spaces and " +
         std::to_string(queues_.size()) + " queues";
}

// Tells the client that something it did not wait for failed.
void AgxContext::failed() {
  if (auto *shared = reinterpret_cast<asahi_shmem *>(sharedHeader())) {
    __atomic_fetch_add(&shared->async_error, 1u, __ATOMIC_RELEASE);
  }
}

const base::Pageset *AgxContext::createResponses(uint64_t size) {
  const auto *pages = mapResponses(size, sizeof(asahi_shmem));
  if (pages && lost_) {
    failed();
  }
  return pages;
}

base::Async<std::optional<uint32_t>> AgxContext::execute(std::span<const uint8_t> bytes,
                                                         uint32_t timeline) {
  if (closing_ || (timeline >= AgxBackend::kTimelines)) {
    co_return std::nullopt;
  }
  std::optional<uint32_t> submitted;
  if (!co_await runCommands(bytes, timeline, submitted)) {
    co_return std::nullopt;
  }
  if (!timeline) {
    auto sequence = progress_.nextSequence(0);
    progress_.complete(0, sequence);
    co_return sequence;
  }
  co_return submitted;
}

uint32_t AgxContext::requestSize(uint32_t command) const {
  switch (command) {
  case ASAHI_CCMD_NOP:
    return sizeof(asahi_ccmd_nop_req);
  case ASAHI_CCMD_IOCTL_SIMPLE:
    return sizeof(asahi_ccmd_ioctl_simple_req);
  case ASAHI_CCMD_GET_PARAMS:
    return sizeof(asahi_ccmd_get_params_req);
  case ASAHI_CCMD_GEM_NEW:
    return sizeof(asahi_ccmd_gem_new_req);
  case ASAHI_CCMD_VM_BIND:
    return sizeof(asahi_ccmd_vm_bind_req);
  case ASAHI_CCMD_SUBMIT:
    return sizeof(asahi_ccmd_submit_req);
  case ASAHI_CCMD_GEM_BIND_OBJECT:
    return sizeof(asahi_ccmd_gem_bind_object_req);
  default:
    return 0;
  }
}

base::Async<int> AgxContext::runCommand(const gpuservice::VdrmRequest &header,
                                        const uint8_t *command, uint32_t timeline,
                                        std::optional<uint32_t> &submitted) {
  if (timeline && (header.cmd != ASAHI_CCMD_SUBMIT) && (header.cmd != ASAHI_CCMD_NOP)) {
    co_return -EINVAL;
  }
  // The client hears of what has no answer of its own by the count of what failed.
  auto counted = [this](int error) {
    if (error) {
      base::logWarning("%s: a GPU command failed with %d.",
                       owner_.empty() ? "a client" : owner_.c_str(), error);
      failed();
    }
    return 0;
  };
  switch (header.cmd) {
  case ASAHI_CCMD_NOP:
    co_return 0;
  case ASAHI_CCMD_IOCTL_SIMPLE:
    co_return co_await ioctl(header, command);
  case ASAHI_CCMD_GET_PARAMS:
    co_return getParameters(command);
  case ASAHI_CCMD_GEM_NEW:
    co_return counted(newBuffer(command));
  case ASAHI_CCMD_VM_BIND:
    co_return counted(bind(header, command));
  case ASAHI_CCMD_SUBMIT:
    co_return co_await submit(header, command, timeline, submitted);
  case ASAHI_CCMD_GEM_BIND_OBJECT:
    co_return bindObject(command);
  default:
    co_return -EINVAL;
  }
}

base::Async<int> AgxContext::ioctl(const gpuservice::VdrmRequest &header, const uint8_t *command) {
  const auto &request = as<asahi_ccmd_ioctl_simple_req>(command);
  size_t size = _IOC_SIZE(request.cmd);
  if ((size > kLongestPayload) || (header.len < sizeof(request) + size)) {
    co_return -EINVAL;
  }
  alignas(8) std::array<uint8_t, kLongestPayload> payload{};
  std::memcpy(payload.data(), request.payload, size);
  auto error = 0;
  switch (request.cmd) {
  case DRM_IOCTL_ASAHI_GET_TIME: {
    auto &time = *reinterpret_cast<drm_asahi_get_time *>(payload.data());
    time.gpu_timestamp = gpuTime();
    error = time.flags ? -EINVAL : 0;
    break;
  }
  case DRM_IOCTL_ASAHI_VM_CREATE: {
    auto &create = *reinterpret_cast<drm_asahi_vm_create *>(payload.data());
    if (((create.kernel_start | create.kernel_end) % kPage) ||
        (create.kernel_start < kClientStart) || (create.kernel_end > kClientEnd) ||
        (create.kernel_start >= create.kernel_end) ||
        (create.kernel_end - create.kernel_start < ClientSpace::kLeastOwn)) {
      error = -EINVAL;
      break;
    }
    try {
      auto space = std::make_shared<ClientSpace>(backend_.gpu(), create.kernel_start,
                                                 create.kernel_end, client_.payer);
      create.vm_id = nextId_++;
      spaces_[create.vm_id] = std::move(space);
    } catch (const std::exception &) {
      error = -ENOMEM;
    }
    break;
  }
  case DRM_IOCTL_ASAHI_VM_DESTROY:
    error = spaces_.erase(as<drm_asahi_vm_destroy>(payload.data()).vm_id) ? 0 : -ENOENT;
    break;
  case DRM_IOCTL_ASAHI_QUEUE_CREATE: {
    auto &create = *reinterpret_cast<drm_asahi_queue_create *>(payload.data());
    auto space = spaces_.find(create.vm_id);
    auto highest = client_.display ? DRM_ASAHI_PRIORITY_REALTIME : DRM_ASAHI_PRIORITY_MEDIUM;
    if (space == spaces_.end()) {
      error = -ENOENT;
    } else if (create.flags || (create.priority > DRM_ASAHI_PRIORITY_REALTIME)) {
      error = -EINVAL;
    } else if (create.priority > static_cast<uint32_t>(highest)) {
      error = -EPERM;
    } else if (lost_) {
      error = -EIO;
    } else {
      try {
        auto queue = std::make_unique<Queue>(backend_.gpu(), space->second,
                                             DRM_ASAHI_PRIORITY_REALTIME - create.priority,
                                             create.usc_exec_base);
        create.queue_id = nextId_++;
        queues_[create.queue_id] = {.queue = std::move(queue), .timeline = create.priority + 1};
      } catch (const std::exception &) {
        error = -ENOMEM;
      }
    }
    break;
  }
  case DRM_IOCTL_ASAHI_QUEUE_DESTROY: {
    auto queue = queues_.find(as<drm_asahi_queue_destroy>(payload.data()).queue_id);
    if (queue == queues_.end()) {
      error = -ENOENT;
      break;
    }
    (void)co_await queue->second.queue->close();
    queues_.erase(queue);
    break;
  }
  default:
    co_return -EINVAL;
  }
  auto out = (_IOC_DIR(request.cmd) & _IOC_READ) ? size : 0;
  auto bytes = answer(sizeof(asahi_ccmd_ioctl_simple_rsp) + out);
  auto *response = reinterpret_cast<asahi_ccmd_ioctl_simple_rsp *>(bytes.data());
  response->ret = error;
  if (out) {
    std::memcpy(response->payload, payload.data(), out);
  }
  co_return 0;
}

int AgxContext::getParameters(const uint8_t *command) {
  const auto &request = as<asahi_ccmd_get_params_req>(command);
  const auto &identity = backend_.gpu().identity();
  drm_asahi_params_global parameters{};
  parameters.features = backend_.gpu().softFaults() ? DRM_ASAHI_FEATURE_SOFT_FAULTS : 0;
  parameters.gpu_generation = identity.generation;
  parameters.gpu_variant = 'S';
  parameters.gpu_revision = identity.revision;
  parameters.chip_id = kChip;
  parameters.num_dies = 1;
  parameters.num_clusters_total = identity.clusters;
  parameters.num_cores_per_cluster = identity.coresPerCluster;
  parameters.max_frequency_khz = kHighestFrequency;
  for (uint32_t cluster = 0; cluster < identity.clusters; ++cluster) {
    parameters.core_masks[cluster] = identity.clusterMask(cluster);
  }
  parameters.vm_start = kClientStart;
  parameters.vm_end = kClientEnd;
  parameters.vm_kernel_min_size = ClientSpace::kLeastOwn;
  parameters.max_commands_per_submission = Queue::kMostJobs;
  parameters.max_attachments = std::size(firmware::Attachments{}.list);
  parameters.command_timestamp_frequency_hz = 1000000000;

  auto size = std::min<uint64_t>(request.params.size, sizeof(parameters));
  auto bytes = answer(sizeof(asahi_ccmd_get_params_rsp) + size);
  auto *response = reinterpret_cast<asahi_ccmd_get_params_rsp *>(bytes.data());
  response->ret = request.params.param_group ? -EINVAL : 0;
  std::memcpy(response->payload, &parameters, size);
  return 0;
}

int AgxContext::newBuffer(const uint8_t *command) {
  const auto &request = as<asahi_ccmd_gem_new_req>(command);
  constexpr uint32_t kFlags = DRM_ASAHI_GEM_WRITEBACK | DRM_ASAHI_GEM_VM_PRIVATE;
  auto limit = backend_.memoryLimit();
  if (!request.blob_id || unclaimed_.contains(request.blob_id) || !request.size ||
      (request.size > limit) || (request.flags & ~kFlags)) {
    return -EINVAL;
  }
  auto size = wholePages(request.size);
  if (*used_ + size > limit) {
    base::logWarning("No %llu KB GPU buffer for %s: it holds %llu of the %llu MB it may.",
                     static_cast<unsigned long long>(size >> 10),
                     owner_.empty() ? "a client" : owner_.c_str(),
                     static_cast<unsigned long long>(*used_ >> 20),
                     static_cast<unsigned long long>(limit >> 20));
    return -ENOMEM;
  }
  auto memory = std::make_shared<ClientMemory>();
  try {
    memory->buffer = std::make_shared<Buffer>(backend_.gpu().device(), size, Buffer::Use::kClient,
                                              client_.payer.get());
  } catch (const std::exception &) {
    return -ENOMEM;
  }
  memory->counted = used_;
  memory->shareable = !(request.flags & DRM_ASAHI_GEM_VM_PRIVATE);
  *used_ += size;
  if (request.addr) {
    auto space = spaces_.find(request.vm_id);
    auto protection = protectionOf(request.bind_flags);
    if ((space == spaces_.end()) || !protection ||
        !space->second->map(request.addr, size, memory->buffer, 0, *protection, false)) {
      return -EINVAL;
    }
  }
  unclaimed_[request.blob_id] = std::move(memory);
  return 0;
}

int AgxContext::bindOne(ClientSpace &space, const uint8_t *from, size_t size) {
  drm_asahi_gem_bind_op op{};
  std::memcpy(&op, from, std::min(size, sizeof(op)));
  if (op.flags & DRM_ASAHI_BIND_UNBIND) {
    return ((op.flags == DRM_ASAHI_BIND_UNBIND) && !op.offset && !op.handle &&
            space.unmap(op.addr, op.range))
               ? 0
               : -EINVAL;
  }
  auto onePage = (op.flags & DRM_ASAHI_BIND_SINGLE_PAGE) != 0;
  auto protection = protectionOf(op.flags & ~uint32_t{DRM_ASAHI_BIND_SINGLE_PAGE});
  auto object = objects_.find(op.handle);
  if (object == objects_.end()) {
    return -ENOENT;
  }
  return (protection && space.map(op.addr, op.range, object->second->memory->buffer, op.offset,
                                  *protection, onePage))
             ? 0
             : -EINVAL;
}

int AgxContext::bind(const gpuservice::VdrmRequest &header, const uint8_t *command) {
  const auto &request = as<asahi_ccmd_vm_bind_req>(command);
  if (!request.stride || (header.len - sizeof(request)) / request.stride < request.count) {
    return -EINVAL;
  }
  auto space = spaces_.find(request.vm_id);
  if (space == spaces_.end()) {
    return -ENOENT;
  }
  for (uint32_t i = 0; i < request.count; ++i) {
    if (auto error =
            bindOne(*space->second, request.payload + size_t{i} * request.stride, request.stride)) {
      return error;
    }
  }
  return 0;
}

// Only taking one away has no answer.
int AgxContext::bindObject(const uint8_t *command) {
  auto bind = as<asahi_ccmd_gem_bind_object_req>(command).bind;
  if (bind.op == DRM_ASAHI_BIND_OBJECT_OP_UNBIND) {
    times_.erase(bind.object_handle);
    return 0;
  }
  auto &response = answer<asahi_ccmd_gem_bind_object_rsp>();
  auto object = objects_.find(bind.handle);
  if (object == objects_.end()) {
    response.ret = -ENOENT;
    return 0;
  }
  const auto &buffer = object->second->memory->buffer;
  if ((bind.op != DRM_ASAHI_BIND_OBJECT_OP_BIND) || bind.vm_id ||
      (bind.flags != DRM_ASAHI_BIND_OBJECT_USAGE_TIMESTAMPS) ||
      ((bind.offset | bind.range) % kPage) || !bind.range || (bind.offset > buffer->size()) ||
      (bind.range > buffer->size() - bind.offset)) {
    response.ret = -EINVAL;
    return 0;
  }
  try {
    auto times = std::make_shared<TimeBuffer>(backend_.gpu(), buffer, bind.offset, bind.range);
    response.object_handle = nextId_++;
    times_[response.object_handle] = std::move(times);
  } catch (const std::exception &) {
    response.ret = -ENOMEM;
  }
  return 0;
}

base::Async<int> AgxContext::submit(const gpuservice::VdrmRequest &header, const uint8_t *command,
                                    uint32_t timeline, std::optional<uint32_t> &submitted) {
  const auto &request = as<asahi_ccmd_submit_req>(command);
  auto queue = queues_.find(request.queue_id);
  if ((request.cmdbuf_size > header.len - sizeof(request)) || request.flags ||
      (queue == queues_.end()) || (queue->second.timeline != timeline)) {
    co_return -EINVAL;
  }
  if (lost_) {
    co_return -EIO;
  }
  // Other calls wait for this one, so the queue stays. The sequence is in order with those of the
  // other queues on the timeline, which are submitted here too.
  auto sequence = progress_.nextSequence(timeline);
  pending_[timeline].push_back({sequence, false});
  submitted = sequence;
  auto error = co_await queue->second.queue->submit(
      {request.payload, request.cmdbuf_size}, times_,
      [this, timeline, sequence](Outcome outcome) { ended(timeline, sequence, outcome); });
  if (error) {
    base::logWarning("%s: GPU work could not be submitted (%d).",
                     owner_.empty() ? "a client" : owner_.c_str(), error);
    ended(timeline, sequence, Outcome::kLost);
  }
  co_return 0;
}

void AgxContext::ended(uint32_t timeline, uint32_t sequence, Outcome outcome) {
  auto &pending = pending_[timeline];
  for (auto &[submitted, done] : pending) {
    done = done || (submitted == sequence);
  }
  if (outcome != Outcome::kDone) {
    if ((outcome == Outcome::kFault) || (outcome == Outcome::kTimeout)) {
      base::logWarning("%s: its GPU work could not finish; its context is lost.",
                       owner_.empty() ? "a client" : owner_.c_str());
      if (backend_.server_) {
        backend_.server_->blame(client_);
      }
    }
    lose();
  }
  while (!pending.empty() && pending.front().second) {
    if (lost_) {
      progress_.abandon(timeline, pending.front().first);
    } else {
      progress_.complete(timeline, pending.front().first);
    }
    pending.pop_front();
  }
}

gpuservice::BackendObject *AgxContext::claim(uint64_t blobId, uint64_t size, uint32_t resourceId) {
  auto found = (blobId >> 32) ? unclaimed_.end() : unclaimed_.find(static_cast<uint32_t>(blobId));
  if ((found == unclaimed_.end()) || (size > found->second->buffer->size())) {
    return nullptr;
  }
  auto object = std::make_unique<Object>();
  object->memory = std::move(found->second);
  object->resourceId = resourceId;
  unclaimed_.erase(found);
  return (objects_[resourceId] = std::move(object)).get();
}

std::shared_ptr<gpuservice::BackendMemory>
AgxContext::memory(const gpuservice::BackendObject &object) {
  const auto &memory = static_cast<const Object &>(object).memory;
  return memory->shareable ? memory : nullptr;
}

gpuservice::BackendObject *
AgxContext::attach(const std::shared_ptr<gpuservice::BackendMemory> &memory, uint32_t resourceId) {
  auto object = std::make_unique<Object>();
  object->memory = std::static_pointer_cast<ClientMemory>(memory);
  object->resourceId = resourceId;
  return (objects_[resourceId] = std::move(object)).get();
}

// The GPU goes through the processor's caches.
const base::Pageset *AgxContext::view(gpuservice::BackendObject &object, MemoryCache &cache) {
  cache = MemoryCache::kWriteBack;
  return &static_cast<Object &>(object).memory->buffer->pages();
}

// Mappings of a buffer end with the last resource for it, since Mesa does not take them away
// itself.
void AgxContext::release(uint32_t resourceId) {
  auto object = objects_.find(resourceId);
  if (object == objects_.end()) {
    return;
  }
  auto memory = object->second->memory;
  objects_.erase(object);
  if (std::none_of(objects_.begin(), objects_.end(),
                   [&](const auto &other) { return other.second->memory == memory; })) {
    for (auto &[id, space] : spaces_) {
      space->unmap(*memory->buffer);
    }
  }
}

void AgxContext::lose() {
  if (!lost_) {
    lost_ = true;
    progress_.lose();
  }
}

base::Async<bool> AgxContext::close() {
  closing_ = true;
  for (auto &[id, entry] : queues_) {
    (void)co_await entry.queue->close();
  }
  queues_.clear();
  times_.clear();
  spaces_.clear();
  objects_.clear();
  unclaimed_.clear();
  releaseResponses();
  co_return true;
}
} // namespace desktop::apple_gpu
