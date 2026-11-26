/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU native contexts
 *   Desktop Drivers
 **********************************************************/
#include "native.h"

#include "display.h"

#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <exception>

namespace desktop::amdgpu {
namespace {

// virglrenderer's limit on a QUERY_INFO answer.
constexpr uint32_t kMaxQuerySize = 1u << 20;

// Commands and their answers are 8-byte aligned (drm_context_init's ccmd_alignment).
constexpr uint32_t kCommandAlignment = 8;

// The largest response memory a client may ask for; virglrenderer allows up to 4 GB.
constexpr uint64_t kMaxResponseSize = 16ull << 20;

// The GPU addresses a client names: sign-extended 48-bit addresses, of which the hardware uses the
// low 48 bits (AMDGPU_GMC_HOLE_MASK).
constexpr uint64_t kVaMask = kVaSize - 1;

// The GEM_NEW and BO_VA_OP flags this driver accepts.
constexpr uint32_t kKnownDomains = AMDGPU_GEM_DOMAIN_VRAM | AMDGPU_GEM_DOMAIN_GTT;
constexpr uint64_t kKnownCreateFlags =
    AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED | AMDGPU_GEM_CREATE_NO_CPU_ACCESS |
    AMDGPU_GEM_CREATE_CPU_GTT_USWC | AMDGPU_GEM_CREATE_VRAM_CLEARED |
    AMDGPU_GEM_CREATE_VRAM_CONTIGUOUS | AMDGPU_GEM_CREATE_VM_ALWAYS_VALID |
    AMDGPU_GEM_CREATE_EXPLICIT_SYNC | AMDGPU_GEM_CREATE_VRAM_WIPE_ON_RELEASE |
    AMDGPU_GEM_CREATE_DISCARDABLE | AMDGPU_GEM_CREATE_COHERENT | AMDGPU_GEM_CREATE_UNCACHED |
    AMDGPU_GEM_CREATE_EXT_COHERENT;
constexpr uint64_t kKnownVaFlags = AMDGPU_VM_DELAY_UPDATE | AMDGPU_VM_PAGE_READABLE |
                                   AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE |
                                   AMDGPU_VM_MTYPE_MASK | AMDGPU_VM_PAGE_NOALLOC;
// PREEMPT asks for mid-command-buffer preemption, which the rings do not offer, so it changes
// nothing; TC_WB_NOT_INVALIDATE only relaxes the fence's cache actions.
constexpr uint32_t kKnownIbFlags = AMDGPU_IB_FLAG_PREEMPT | AMDGPU_IB_FLAG_TC_WB_NOT_INVALIDATE;
// A buffer's alignment is a power of two up to this.
constexpr uint64_t kMaxAlignment = 1ull << 30;

// amdgpu_vm.h's MTYPE field in a GMC 9 page table entry, and the values vega10_enum.h gives.
constexpr unsigned kMtypeShift = 57;
constexpr uint64_t kMtypeWc = 1;
constexpr uint64_t kMtypeCc = 2;
constexpr uint64_t kMtypeUc = 3;

// The timeline a CS_SUBMIT chunk's IP type and ring run on, or zero. Whether the device serves that
// ring is the device's rings to say.
uint32_t timelineOf(uint32_t ipType, uint32_t ring) {
  switch (ipType) {
  case AMDGPU_HW_IP_GFX:
    return ring ? 0 : kGraphicsTimeline;
  case AMDGPU_HW_IP_COMPUTE:
    return ring ? 0 : kComputeTimeline;
  case AMDGPU_HW_IP_VCN_DEC:
    return ring ? 0 : kVideoDecodeTimeline;
  case AMDGPU_HW_IP_VCN_ENC:
    return (ring < kVideoEncodeRings) ? kVideoEncodeTimeline + ring : 0;
  default:
    return 0;
  }
}

// Whether a ring's timeline is one of the video engine's, whose rings take no user fence.
bool isVideo(uint32_t timeline) {
  return (timeline >= kVideoDecodeTimeline) &&
         (timeline < kVideoEncodeTimeline + kVideoEncodeRings);
}

bool reached(uint32_t completed, uint32_t sequence) {
  return static_cast<int32_t>(completed - sequence) >= 0;
}

template <typename T> const T &as(const uint8_t *command) {
  return *reinterpret_cast<const T *>(command);
}

// gmc_v9_0_get_vm_pte and gmc_v9_0_get_coherence_flags on GC 9.1: the permissions asked for, the
// memory type asked for unless the buffer was made uncached or coherent, which forces UC, and
// system memory snooped.
uint64_t pageFlags(uint64_t vaFlags, const NativeContext::Object &object) {
  uint64_t flags = PageTables::kValid;
  if (vaFlags & AMDGPU_VM_PAGE_READABLE) {
    flags |= PageTables::kReadable;
  }
  if (vaFlags & AMDGPU_VM_PAGE_WRITEABLE) {
    flags |= PageTables::kWritable;
  }
  if (vaFlags & AMDGPU_VM_PAGE_EXECUTABLE) {
    flags |= PageTables::kExecutable;
  }

  uint64_t mtype = 0;
  switch (vaFlags & AMDGPU_VM_MTYPE_MASK) {
  case AMDGPU_VM_MTYPE_WC:
  case AMDGPU_VM_MTYPE_RW:
    mtype = kMtypeWc;
    break;
  case AMDGPU_VM_MTYPE_CC:
    mtype = kMtypeCc;
    break;
  case AMDGPU_VM_MTYPE_UC:
    mtype = kMtypeUc;
    break;
  default:
    break;
  }
  if (object.flags &
      (AMDGPU_GEM_CREATE_UNCACHED | AMDGPU_GEM_CREATE_COHERENT | AMDGPU_GEM_CREATE_EXT_COHERENT)) {
    mtype = kMtypeUc;
  }
  flags |= mtype << kMtypeShift;

  if (object.buffer->heap() == Buffer::Heap::kGtt) {
    flags |= PageTables::kSystem | PageTables::kSnooped;
  }
  return flags;
}

// The request sizes of amdgpu_renderer.c's dispatch table, by command. A shorter request is
// zero-extended, as virglrenderer does for an older client.
uint32_t requestSize(uint32_t command) {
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
  case AMDGPU_CCMD_RESERVE_VMID:
    return sizeof(amdgpu_ccmd_reserve_vmid_req);
  case AMDGPU_CCMD_SET_PSTATE:
    return sizeof(amdgpu_ccmd_set_pstate_req);
  case AMDGPU_CCMD_CS_QUERY_FENCE_STATUS:
    return sizeof(amdgpu_ccmd_cs_query_fence_status_req);
  default:
    return 0;
  }
}
} // namespace

std::unique_ptr<NativeContext> NativeContext::create(Device &device, bool display,
                                                     base::Process payer, const char *&reason) {
  std::unique_ptr<NativeContext> native(new NativeContext(device));
  auto limits = device.limits;
  if (display) {
    limits.vramReserve = 0;
  }
  native->context_ = Context::create(device.hub, device.videoHub, device.heap, device.vmids, limits,
                                     device.access, std::move(payer), reason);
  if (!native->context_) {
    return nullptr;
  }
  // A ring restarted under the context's work loses it through the Context.
  native->context_->onLost([raw = native.get()] { raw->lose(); });
  return native;
}

NativeContext::~NativeContext() = default;

const base::Pageset *NativeContext::createResponses(uint64_t size) {
  if (shared_ || (size < sizeof(amdvgpu_shmem)) || (size > kMaxResponseSize) ||
      (size % PageTables::kPageSize)) {
    return nullptr;
  }
  try {
    responsePages_ = base::PagesetRef::create(static_cast<size_t>(size), kPagesetRevocable);
    responsePages_.alloc(0, static_cast<size_t>(size));
    responseMapping_ = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(size));
    auto *memory = reinterpret_cast<uint8_t *>(responseMapping_.map(
        responsePages_, static_cast<size_t>(size), MemoryPermissions::kReadWrite,
        MemoryCache::kWriteBack, 0, responseMapping_.start()));
    memset(memory, 0, static_cast<size_t>(size));
    shared_ = reinterpret_cast<amdvgpu_shmem *>(memory);
    // drm_context_get_shmem_blob: answers go after the fixed part, whose size the client learns
    // from here.
    shared_->base.rsp_mem_offset = sizeof(amdvgpu_shmem);
    responseMemory_ = memory + sizeof(amdvgpu_shmem);
    responseSize_ = static_cast<uint32_t>(size - sizeof(amdvgpu_shmem));
  } catch (const std::exception &) {
    responsePages_ = {};
    responseMapping_ = {};
    shared_ = nullptr;
    return nullptr;
  }
  if (lost_) {
    reportAsyncError();
  }
  updateHeaps();
  return &responsePages_;
}

MemoryReport NativeContext::memory() const {
  const auto &limits = context_->limits();
  auto size = device_.heap.size();
  auto available = device_.heap.available();
  auto vram = (size > limits.vramReserve) ? size - limits.vramReserve : 0;
  auto free = (available > limits.vramReserve) ? available - limits.vramReserve : 0;
  return {vram, vram - std::min(free, vram), limits.gtt, context_->used(Buffer::Heap::kGtt)};
}

void NativeContext::logRefusal(uint64_t size, uint32_t domains) const {
  constexpr unsigned kMegabyte = 20;
  auto report = memory();
  char vram[96] = "";
  if (domains & AMDGPU_GEM_DOMAIN_VRAM) {
    snprintf(vram, sizeof(vram),
             "%llu of the %llu MB of frame buffer memory it may take are in use",
             static_cast<unsigned long long>(report.vramUsed >> kMegabyte),
             static_cast<unsigned long long>(report.vramLimit >> kMegabyte));
  }
  char gtt[96] = "";
  if (domains & AMDGPU_GEM_DOMAIN_GTT) {
    const char *joint = *vram ? ", and " : "";
    auto used = static_cast<unsigned long long>(report.gttUsed >> kMegabyte);
    if ((size > report.gttLimit) || (report.gttUsed > report.gttLimit - size)) {
      snprintf(gtt, sizeof(gtt), "%sit holds %llu of the %llu MB of system memory it may", joint,
               used, static_cast<unsigned long long>(report.gttLimit >> kMegabyte));
    } else {
      snprintf(gtt, sizeof(gtt), "%sno system memory was to be had beyond the %llu MB it holds",
               joint, used);
    }
  }
  const auto &owner = context_->owner();
  base::logWarning("No %llu KB GPU buffer for %s: %s%s.",
                   static_cast<unsigned long long>(size >> 10),
                   owner.empty() ? "a client" : owner.c_str(), vram, gtt);
}

void NativeContext::updateHeaps() {
  if (shared_) {
    device_.info.heaps(memory(), shared_->vram, shared_->vis_vram, shared_->gtt);
  }
}

void NativeContext::reportAsyncError() {
  if (shared_) {
    __atomic_fetch_add(&shared_->async_error, 1u, __ATOMIC_RELEASE);
  }
}

bool NativeContext::writeResponse() {
  if (response_.empty()) {
    return true;
  }
  // drm_context_submit_cmd_dispatch: bounds checked against the response memory, and no longer
  // than the client said it would read, which it wrote in the answer's header.
  uint32_t length = static_cast<uint32_t>(response_.size());
  if (!shared_ || (responseOffset_ > responseSize_) || (length > responseSize_ - responseOffset_)) {
    return false;
  }
  auto *target = responseMemory_ + responseOffset_;
  uint32_t expected = 0;
  memcpy(&expected, target, sizeof(expected));
  length = std::min(length, expected);
  memcpy(target, response_.data(), length);
  memcpy(target, &length, sizeof(length));
  return true;
}

base::Async<std::optional<uint32_t>> NativeContext::execute(std::span<const uint8_t> bytes,
                                                            uint32_t timeline) {
  if (closing_ || (timeline >= kTimelines)) {
    co_return std::nullopt;
  }

  // Ranges unmapped earlier whose submissions have since completed, so a client that uses a freed
  // address faults rather than reading what was there.
  context_->clearUnmapped();

  std::optional<uint32_t> submitted;
  std::vector<uint8_t> command;
  size_t offset = 0;
  while (bytes.size() - offset >= sizeof(vdrm_ccmd_req)) {
    vdrm_ccmd_req header;
    memcpy(&header, bytes.data() + offset, sizeof(header));
    if ((header.len > bytes.size() - offset) || (header.len < sizeof(header)) ||
        (header.len % kCommandAlignment) || (header.rsp_off % kCommandAlignment)) {
      base::logWarning("GPU context: a command of %u bytes is malformed.", header.len);
      co_return std::nullopt;
    }
    auto expected = requestSize(header.cmd);
    if (!expected) {
      base::logWarning("GPU context: unknown command %u.", header.cmd);
      co_return std::nullopt;
    }

    // A copy, zero-extended to the size this driver knows, so the client cannot change it while
    // it is read.
    command.assign(std::max<size_t>(expected, header.len), 0);
    memcpy(command.data(), bytes.data() + offset, header.len);
    response_.clear();

    int result = 0;
    switch (header.cmd) {
    case AMDGPU_CCMD_QUERY_INFO:
      result = queryInfo(command.data());
      break;
    case AMDGPU_CCMD_GEM_NEW:
      result = gemNew(command.data());
      break;
    case AMDGPU_CCMD_BO_VA_OP:
      result = bufferVaOp(command.data());
      break;
    case AMDGPU_CCMD_CS_SUBMIT: {
      uint32_t sequence = 0;
      result = co_await submit(command.data(), header.len, timeline, sequence);
      if (!result) {
        submitted = sequence;
      }
      break;
    }
    case AMDGPU_CCMD_SET_METADATA:
      result = setMetadata(command.data(), header.len);
      break;
    case AMDGPU_CCMD_BO_QUERY_INFO:
      result = bufferQueryInfo(command.data());
      break;
    case AMDGPU_CCMD_CREATE_CTX:
      result = createContext(command.data());
      break;
    case AMDGPU_CCMD_RESERVE_VMID:
      result = reserveVmid(command.data());
      break;
    case AMDGPU_CCMD_SET_PSTATE:
      result = setPstate(command.data());
      break;
    case AMDGPU_CCMD_CS_QUERY_FENCE_STATUS:
      result = queryFenceStatus(command.data());
      break;
    default:
      break;
    }

    if (result) {
      const auto &owner = context_->owner();
      base::logWarning("GPU context for %s: command %u failed with %d.",
                       owner.empty() ? "a client" : owner.c_str(), header.cmd, result);
      co_return std::nullopt;
    }
    if (!writeResponse()) {
      base::logWarning("GPU context: command %u's answer does not fit the response memory.",
                       header.cmd);
      co_return std::nullopt;
    }
    if (shared_) {
      __atomic_store_n(&shared_->base.seqno, header.seqno, __ATOMIC_RELEASE);
    }
    offset += header.len;
  }
  if (offset != bytes.size()) {
    co_return std::nullopt;
  }

  if (!timeline) {
    auto sequence = context_->nextSequence(0);
    context_->complete(0, sequence);
    co_return sequence;
  }
  co_return submitted;
}

int NativeContext::queryInfo(const uint8_t *command) {
  const auto &request = as<amdgpu_ccmd_query_info_req>(command);
  auto size = request.info.return_size;
  if (size > kMaxQuerySize) {
    return -EINVAL;
  }
  response_.assign(sizeof(amdgpu_ccmd_query_info_rsp) + size, 0);
  responseOffset_ = request.hdr.rsp_off;
  auto &answer = *reinterpret_cast<amdgpu_ccmd_query_info_rsp *>(response_.data());
  answer.hdr.base.len = static_cast<uint32_t>(response_.size());
  answer.hdr.ret = device_.info.answer(
      request.info, std::span<uint8_t>(response_.data() + sizeof(answer), size), memory(), fault_);
  return 0;
}

int NativeContext::gemNew(const uint8_t *command) {
  const auto &request = as<amdgpu_ccmd_gem_new_req>(command);
  const auto &r = request.r;
  auto domains = r.preferred_heap;
  auto alignment = std::max<uint64_t>(r.phys_alignment, PageTables::kPageSize);
  int error = 0;
  if (r.__pad || !request.blob_id || (request.blob_id >> 32) ||
      unclaimed_.contains(static_cast<uint32_t>(request.blob_id))) {
    error = -EINVAL;
  } else if (!r.alloc_size || !(domains & kKnownDomains) || (domains & ~kKnownDomains) ||
             (r.flags & ~kKnownCreateFlags) || (alignment & (alignment - 1)) ||
             (alignment > kMaxAlignment)) {
    error = -EINVAL;
  }

  Buffer *buffer = nullptr;
  if (!error) {
    // amdgpu places a buffer in the first of its domains with room: VRAM, then GTT.
    if (domains & AMDGPU_GEM_DOMAIN_VRAM) {
      buffer = context_->allocate(Buffer::Heap::kVram, r.alloc_size, alignment);
    }
    if (!buffer && (domains & AMDGPU_GEM_DOMAIN_GTT)) {
      buffer = context_->allocate(Buffer::Heap::kGtt, r.alloc_size);
    }
    if (!buffer) {
      error = -ENOMEM;
      logRefusal(r.alloc_size, domains);
    }
  }
  if (error) {
    // amdgpu_ccmd_gem_new: the client learns of it from async_error, and when claiming the blob.
    reportAsyncError();
    return error;
  }

  auto object = std::make_unique<Object>();
  object->blobId = static_cast<uint32_t>(request.blob_id);
  object->buffer = buffer;
  object->allocSize = r.alloc_size;
  object->alignment = r.phys_alignment;
  object->preferredHeap = r.preferred_heap;
  object->flags = r.flags;
  unclaimed_[object->blobId] = std::move(object);
  updateHeaps();
  return 0;
}

NativeContext::Object *NativeContext::claim(uint64_t blobId, uint64_t size) {
  if (blobId >> 32) {
    return nullptr;
  }
  auto found = unclaimed_.find(static_cast<uint32_t>(blobId));
  if ((found == unclaimed_.end()) || (size > found->second->buffer->size())) {
    return nullptr;
  }
  auto object = std::move(found->second);
  unclaimed_.erase(found);
  object->resourceId = nextResourceId_++;
  auto *claimed = object.get();
  objects_[claimed->resourceId] = std::move(object);
  return claimed;
}

NativeContext::Object *NativeContext::attach(const NativeContext &owner, const Object &foreign) {
  auto buffer = owner.context_->share(foreign.buffer);
  if (!buffer) {
    return nullptr;
  }
  auto object = std::make_unique<Object>();
  object->resourceId = nextResourceId_++;
  object->buffer = context_->adopt(std::move(buffer));
  object->attached = true;
  object->allocSize = foreign.allocSize;
  object->alignment = foreign.alignment;
  object->preferredHeap = foreign.preferredHeap;
  object->flags = foreign.flags;
  object->metadataFlags = foreign.metadataFlags;
  object->tilingInfo = foreign.tilingInfo;
  object->metadataSize = foreign.metadataSize;
  memcpy(object->metadata, foreign.metadata, sizeof(object->metadata));
  auto *attached = object.get();
  objects_[attached->resourceId] = std::move(object);
  return attached;
}

NativeContext::Object *NativeContext::object(uint32_t resourceId) {
  auto found = objects_.find(resourceId);
  return (found == objects_.end()) ? nullptr : found->second.get();
}

volatile uint8_t *NativeContext::fenceAt(const drm_amdgpu_cs_chunk_fence &fence) {
  auto *found = object(fence.handle);
  if (!found || (fence.offset % sizeof(uint64_t)) ||
      (uint64_t{fence.offset} + sizeof(uint64_t) > found->buffer->size())) {
    return nullptr;
  }
  return found->buffer->cpu() + fence.offset;
}

const base::Pageset *NativeContext::view(Object &object, MemoryCache &cache) {
  const auto &buffer = *object.buffer;
  if (buffer.heap() == Buffer::Heap::kGtt) {
    // Write-back even for AMDGPU_GEM_CREATE_CPU_GTT_USWC: the kernel maps RAM only write-back,
    // since its direct map covers the same pages, and the GPU snoops every GTT page (see
    // pageFlags), so the processor's caches stay coherent with it.
    cache = MemoryCache::kWriteBack;
    return &buffer.pages();
  }
  if (!object.view.valid()) {
    try {
      object.view =
          device_.carveOut.createView(buffer.physical(0) - device_.carveOutBase, buffer.size(),
                                      MemoryCache::kWriteCombining, kPagesetRevocable);
    } catch (const std::exception &) {
      return nullptr;
    }
  }
  cache = MemoryCache::kWriteCombining;
  return &object.view;
}

int NativeContext::bufferVaOp(const uint8_t *command) {
  const auto &request = as<amdgpu_ccmd_bo_va_op_req>(command);
  auto &answer = this->answer<amdgpu_ccmd_rsp>(request.hdr);
  if (request.flags2 & ~uint64_t{AMDGPU_CCMD_BO_VA_OP_SPARSE_BO}) {
    answer.ret = -EINVAL;
    return -EINVAL;
  }

  // amdgpu_gem_va_ioctl's checks, then its address with the sign extension removed.
  auto address = request.va;
  auto size = request.vm_map_size;
  uint64_t end = 0;
  if ((address < kVaReservedBottom) || ((address >= kVaHoleStart) && (address < kVaHoleEnd)) ||
      __builtin_add_overflow(address & kVaMask, size, &end) || (end > kVaSize - kVaReservedTop) ||
      (request.flags & ~kKnownVaFlags)) {
    base::logWarning("GPU context in VMID %u: a mapping operation on resource %u (%llu bytes) at "
                     "%llx was refused: the range is reserved or the flags %llx are unknown.",
                     context_->vmid(), request.res_id, static_cast<unsigned long long>(size),
                     static_cast<unsigned long long>(address),
                     static_cast<unsigned long long>(request.flags));
    answer.ret = -EINVAL;
    reportAsyncError();
    return 0;
  }
  address &= kVaMask;

  // Sparse buffers, and partly-resident mappings (AMDGPU_VM_PAGE_PRT), need PRT support in the
  // hub, which the driver does not set up; so do CLEAR and REPLACE, which only sparse binding uses.
  auto *object = this->object(request.res_id);
  if ((request.flags2 & AMDGPU_CCMD_BO_VA_OP_SPARSE_BO) || !object ||
      ((request.op != AMDGPU_VA_OP_MAP) && (request.op != AMDGPU_VA_OP_UNMAP))) {
    base::logWarning("GPU context in VMID %u: mapping operation %u on resource %u at %llx was "
                     "refused: %s.",
                     context_->vmid(), request.op, request.res_id,
                     static_cast<unsigned long long>(address),
                     !object ? "the resource is unknown" : "sparse binding is not offered");
    answer.ret = -EINVAL;
    reportAsyncError();
    return 0;
  }

  auto mapping = request.op == AMDGPU_VA_OP_MAP;
  bool done = mapping ? context_->map(address, *object->buffer, request.offset, size,
                                      pageFlags(request.flags, *object), object->resourceId)
                      : context_->unmap(address, *object->buffer, object->resourceId);
  remember(mapping ? (done ? Change::kMapped : Change::kMapRefused)
                   : (done ? Change::kUnmapped : Change::kUnmapRefused),
           object->resourceId, address, size);
  if (!done) {
    // The client learns of it only by asking whether its context was reset, so a buffer it goes on
    // to use faults with no other sign of why.
    base::logWarning("GPU context in VMID %u: %s resource %u (%llu bytes) at %llx failed: %s.",
                     context_->vmid(), mapping ? "mapping" : "unmapping", object->resourceId,
                     static_cast<unsigned long long>(size),
                     static_cast<unsigned long long>(address),
                     mapping ? context_->refusal(address, *object->buffer, request.offset, size)
                             : "it is not mapped there");
    answer.ret = mapping ? -EINVAL : -ENOENT;
    reportAsyncError();
  }
  return 0;
}

base::Async<int> NativeContext::submit(const uint8_t *command, uint32_t length, uint32_t timeline,
                                       uint32_t &sequence) {
  const auto &request = as<amdgpu_ccmd_cs_submit_req>(command);
  auto &answer = this->answer<amdgpu_ccmd_rsp>(request.hdr);
  // Each refusal is logged with its reason, since the client learns only that the command failed.
  auto fail = [&](int error, const char *why) {
    base::logWarning("GPU context in VMID %u: a submission on timeline %u was refused: %s.",
                     context_->vmid(), timeline, why);
    answer.ret = error;
    reportAsyncError();
    return error;
  };

  // amdgpu_ccmd_cs_submit's checks. A submission names the ring of the timeline it is made on.
  if ((request.num_chunks > AMDGPU_CCMD_CS_SUBMIT_MAX_NUM_CHUNKS) ||
      (request.ring_idx != timeline) || !timeline || (timeline >= kTimelines) ||
      !device_.rings[timeline] ||
      (std::find(contexts_.begin(), contexts_.end(), request.ctx_id) == contexts_.end())) {
    co_return fail(-EINVAL, "its ring, timeline or context is not one this context has");
  }

  struct Descriptor {
    uint16_t chunk;
    uint16_t dwords;
    uint32_t offset;
  };
  size_t descriptorsEnd = offsetof(amdgpu_ccmd_cs_submit_req, payload) +
                          size_t{request.num_chunks} * sizeof(Descriptor);
  if (descriptorsEnd > length) {
    co_return fail(-EINVAL, "its chunk descriptors run past the command");
  }

  std::vector<IndirectBuffer> buffers;
  std::vector<std::pair<uint32_t, uint32_t>> dependencies;
  std::optional<drm_amdgpu_cs_chunk_fence> userFence;
  bool listed = false;
  for (uint32_t index = 0; index < request.num_chunks; ++index) {
    Descriptor descriptor;
    memcpy(&descriptor, request.payload + index * sizeof(Descriptor), sizeof(descriptor));
    size_t at = descriptorsEnd + descriptor.offset;
    size_t size = size_t{descriptor.dwords} * 4;
    if ((at > length) || (size > length - at) || (at % 4)) {
      co_return fail(-EINVAL, "a chunk runs past the command or is unaligned");
    }
    const auto *data = command + at;

    switch (descriptor.chunk) {
    case AMDGPU_CHUNK_ID_IB: {
      drm_amdgpu_cs_chunk_ib ib;
      if (size != sizeof(ib)) {
        co_return fail(-EINVAL, "an indirect buffer's chunk has the wrong size");
      }
      memcpy(&ib, data, sizeof(ib));
      if ((timelineOf(ib.ip_type, ib.ring) != timeline) || ib.ip_instance ||
          (ib.flags & ~kKnownIbFlags) || !ib.ib_bytes || (ib.ib_bytes % 4) ||
          (buffers.size() == kMaxIndirectBuffers)) {
        co_return fail(-EINVAL, "an indirect buffer names another ring, unknown flags or no "
                                "dwords, or there are too many");
      }
      buffers.push_back({ib.va_start & kVaMask, ib.ib_bytes / 4});
      break;
    }
    case AMDGPU_CHUNK_ID_BO_HANDLES: {
      // Every buffer stays resident, so the list only has to name real buffers.
      if (listed || (size % sizeof(drm_amdgpu_bo_list_entry))) {
        co_return fail(-EINVAL, "its buffer list is repeated or malformed");
      }
      listed = true;
      for (size_t entry = 0; entry < size / sizeof(drm_amdgpu_bo_list_entry); ++entry) {
        drm_amdgpu_bo_list_entry listing;
        memcpy(&listing, data + entry * sizeof(listing), sizeof(listing));
        if (!object(listing.bo_handle)) {
          co_return fail(-EINVAL, "its buffer list names an unknown buffer");
        }
      }
      break;
    }
    case AMDGPU_CHUNK_ID_FENCE: {
      // The user fence: the submission's sequence, written to the buffer when it completes, as
      // amdgpu writes it after the ring's own fence. The video engine's rings take none, as
      // amdgpu's do not (no_user_fence).
      drm_amdgpu_cs_chunk_fence fence;
      if ((size < sizeof(fence)) || isVideo(timeline)) {
        co_return fail(-EINVAL, "it asks for a user fence on a ring that takes none, or the "
                                "fence's chunk is too small");
      }
      memcpy(&fence, data, sizeof(fence));
      if (!fenceAt(fence)) {
        co_return fail(-EINVAL, "its user fence is not in a buffer of this context");
      }
      userFence = fence;
      break;
    }
    case AMDGPU_CHUNK_ID_DEPENDENCIES: {
      if (size % sizeof(drm_amdgpu_cs_chunk_dep)) {
        co_return fail(-EINVAL, "its dependencies are malformed");
      }
      for (size_t entry = 0; entry < size / sizeof(drm_amdgpu_cs_chunk_dep); ++entry) {
        drm_amdgpu_cs_chunk_dep dependency;
        memcpy(&dependency, data + entry * sizeof(dependency), sizeof(dependency));
        auto on = timelineOf(dependency.ip_type, dependency.ring);
        if (!on || !device_.rings[on] || dependency.ip_instance ||
            (std::find(contexts_.begin(), contexts_.end(), dependency.ctx_id) == contexts_.end()) ||
            (dependency.handle > context_->issued(on))) {
          co_return fail(-EINVAL, "it depends on work that was never submitted");
        }
        dependencies.emplace_back(on, static_cast<uint32_t>(dependency.handle));
      }
      break;
    }
    default:
      co_return fail(-EINVAL, "it has a chunk of an unknown kind");
    }
  }
  if (buffers.empty()) {
    co_return fail(-EINVAL, "it has no indirect buffer");
  }

  // Work on another ring this depends on is waited for here, before the ring is given anything,
  // so the ring never stalls on it.
  auto &ring = *device_.rings[timeline];
  for (;;) {
    if (lost_) {
      co_return fail(-ECANCELED, "the context is lost");
    }
    bool waiting = std::any_of(dependencies.begin(), dependencies.end(), [&](const auto &entry) {
      return !reached(progress().completed[entry.first], entry.second);
    });
    if (!waiting && ring.hasRoom(buffers.size())) {
      break;
    }
    co_await device_.retired;
  }

  // The fence's buffer is found again past the last wait. A release meanwhile, which a resource's
  // destroy makes without the command lock, waits only for work already issued, which this
  // submission is not, so the buffer may be gone. Nothing waits from here to ring.submit, so a
  // later release counts this submission and keeps the memory until it completes, after the fence
  // is written.
  volatile uint8_t *at = nullptr;
  if (userFence && !(at = fenceAt(*userFence))) {
    co_return fail(-EINVAL, "its user fence's buffer was released");
  }

  auto written = std::make_shared<uint32_t>(0);
  std::function<void()> retired;
  if (at) {
    retired = [at, written] {
      *reinterpret_cast<volatile uint64_t *>(at) = *written;
      publish();
    };
  }
  auto result = ring.submit(*context_, timeline, buffers, std::move(retired));
  if (result.refused != Submitter::Refused::kNone) {
    co_return fail(-EINVAL, Submitter::describe(result.refused));
  }
  *written = result.sequence;
  sequence = result.sequence;
  co_return 0;
}

int NativeContext::setMetadata(const uint8_t *command, uint32_t length) {
  const auto &request = as<amdgpu_ccmd_set_metadata_req>(command);
  auto &answer = this->answer<amdgpu_ccmd_rsp>(request.hdr);
  auto *found = object(request.res_id);
  if (!found || (request.size_metadata > sizeof(found->metadata)) ||
      (offsetof(amdgpu_ccmd_set_metadata_req, umd_metadata) + size_t{request.size_metadata} >
       length)) {
    answer.ret = -EINVAL;
    return -EINVAL;
  }
  found->metadataFlags = request.flags;
  found->tilingInfo = request.tiling_info;
  found->metadataSize = request.size_metadata;
  memset(found->metadata, 0, sizeof(found->metadata));
  memcpy(found->metadata, request.umd_metadata, request.size_metadata);
  return 0;
}

int NativeContext::bufferQueryInfo(const uint8_t *command) {
  const auto &request = as<amdgpu_ccmd_bo_query_info_req>(command);
  auto &answer = this->answer<amdgpu_ccmd_bo_query_info_rsp>(request.hdr);
  if (request.pad) {
    answer.hdr.ret = -EINVAL;
    return -EINVAL;
  }
  auto *found = object(request.res_id);
  if (!found) {
    answer.hdr.ret = -EINVAL;
    return 0;
  }
  auto &info = answer.info;
  info.alloc_size = found->allocSize;
  info.phys_alignment = found->alignment;
  info.preferred_heap = found->preferredHeap;
  info.alloc_flags = found->flags;
  info.metadata.flags = found->metadataFlags;
  info.metadata.tiling_info = found->tilingInfo;
  info.metadata.size_metadata = found->metadataSize;
  memcpy(info.metadata.umd_metadata, found->metadata, found->metadataSize);
  return 0;
}

int NativeContext::createContext(const uint8_t *command) {
  const auto &request = as<amdgpu_ccmd_create_ctx_req>(command);
  auto &answer = this->answer<amdgpu_ccmd_create_ctx_rsp>(request.hdr);
  if (request.flags & ~uint32_t{AMDGPU_CCMD_CREATE_CTX_DESTROY}) {
    answer.hdr.ret = -EINVAL;
    return -EINVAL;
  }

  if (request.flags & AMDGPU_CCMD_CREATE_CTX_DESTROY) {
    std::erase(contexts_, request.id);
    return 0;
  }

  // amdgpu_ctx_priority_permit: above normal needs a privilege no client has here.
  auto priority = request.priority;
  if ((priority != AMDGPU_CTX_PRIORITY_UNSET) &&
      ((priority < AMDGPU_CTX_PRIORITY_VERY_LOW) || (priority > AMDGPU_CTX_PRIORITY_VERY_HIGH))) {
    answer.hdr.ret = -EINVAL;
    return 0;
  }
  if (priority > AMDGPU_CTX_PRIORITY_NORMAL) {
    answer.hdr.ret = -EACCES;
    return 0;
  }
  answer.ctx_id = nextContextId_++;
  contexts_.push_back(answer.ctx_id);
  return 0;
}

int NativeContext::reserveVmid(const uint8_t *command) {
  // The client's context holds a VMID for its whole life already.
  const auto &request = as<amdgpu_ccmd_reserve_vmid_req>(command);
  auto &answer = this->answer<amdgpu_ccmd_rsp>(request.hdr);
  if (request.flags & ~uint64_t{AMDGPU_CCMD_RESERVE_VMID_UNRESERVE}) {
    answer.ret = -EINVAL;
    return -EINVAL;
  }
  return 0;
}

int NativeContext::setPstate(const uint8_t *command) {
  // The clocks stay as the SMU runs them: GET reports no stable power state, and SET is refused.
  const auto &request = as<amdgpu_ccmd_set_pstate_req>(command);
  auto &answer = this->answer<amdgpu_ccmd_set_pstate_rsp>(request.hdr);
  if (request.pad ||
      (std::find(contexts_.begin(), contexts_.end(), request.ctx_id) == contexts_.end())) {
    answer.hdr.ret = -EINVAL;
    return -EINVAL;
  }
  answer.hdr.ret = (request.op == AMDGPU_CTX_OP_GET_STABLE_PSTATE) ? 0 : -EINVAL;
  answer.out_flags = AMDGPU_CTX_STABLE_PSTATE_NONE;
  return 0;
}

int NativeContext::queryFenceStatus(const uint8_t *command) {
  // Answered at once: the timeout is not waited out, so a client waiting polls.
  const auto &request = as<amdgpu_ccmd_cs_query_fence_status_req>(command);
  auto &answer = this->answer<amdgpu_ccmd_cs_query_fence_status_rsp>(request.hdr);
  auto timeline = timelineOf(request.ip_type, request.ring);
  if ((std::find(contexts_.begin(), contexts_.end(), request.ctx_id) == contexts_.end())) {
    answer.hdr.ret = -EINVAL;
    return -EINVAL;
  }
  if (!timeline || !device_.rings[timeline] || request.ip_instance ||
      (request.fence > context_->issued(timeline))) {
    answer.hdr.ret = -EINVAL;
    return 0;
  }
  if (lost_) {
    answer.hdr.ret = -ECANCELED;
    return 0;
  }
  answer.expired =
      reached(progress().completed[timeline], static_cast<uint32_t>(request.fence)) ? 1 : 0;
  return 0;
}

base::Async<bool> NativeContext::waitForIssued(std::array<uint32_t, kTimelines> issued) {
  // Always true. A context that is lost may have work that never completes. Its memory is then held
  // until the ring is restarted, as by a reset, which is better than handing out memory the GPU may
  // still write.
  for (;;) {
    bool waiting = false;
    for (uint32_t timeline = 1; timeline < kTimelines; ++timeline) {
      waiting = waiting || !reached(context_->finished(timeline), issued[timeline]);
    }
    if (!waiting) {
      co_return true;
    }
    co_await device_.retired;
  }
}

void NativeContext::free(Object &object) {
  // The client's view of frame buffer memory goes, then the memory, once no other context holds it.
  // System memory's pages are the client's view, and the Buffer revokes them as it is freed.
  if (object.view.valid()) {
    object.view.revoke();
  }
  context_->release(object.buffer, object.resourceId);
  object.buffer = nullptr;
}

void NativeContext::release(uint32_t resourceId) {
  auto found = objects_.find(resourceId);
  if (found == objects_.end()) {
    return;
  }
  auto object = std::move(found->second);
  objects_.erase(found);

  // amdgpu_gem_object_close: the mappings go now, their entries once the submissions so far have
  // completed, and the memory then too.
  auto ranges = context_->unmapAll(*object->buffer, object->resourceId);
  for (auto range : ranges) {
    remember(Change::kReleased, object->resourceId, range.address, range.size);
  }
  if (!ranges.empty()) {
    (void)context_->flush();
  }
  std::array<uint32_t, kTimelines> issued{};
  for (uint32_t timeline = 1; timeline < kTimelines; ++timeline) {
    issued[timeline] = context_->issued(timeline);
  }
  ++freeing_;
  device_.executor.spawn([](NativeContext &native, std::unique_ptr<Object> object,
                            std::array<uint32_t, kTimelines> issued) -> base::Task {
    co_await native.waitForIssued(issued);
    // The display may be reading it too, and a presentation completes only once it has stopped.
    const auto &buffer = *object->buffer;
    if ((buffer.heap() == Buffer::Heap::kVram) && native.device_.display) {
      for (auto *presenter : native.device_.display->presenters()) {
        co_await presenter->release(native.context_.get(), buffer.gpu(),
                                    buffer.gpu() + buffer.size());
      }
    }
    native.free(*object);
    --native.freeing_;
    native.updateHeaps();
    native.device_.retired.notify();
  }(*this, std::move(object), issued));
}

base::Async<bool> NativeContext::close() {
  closing_ = true;
  // Nothing the context presented stays on the screen once its memory goes.
  if (device_.display) {
    for (auto *presenter : device_.display->presenters()) {
      co_await presenter->release(context_.get());
    }
  }
  std::array<uint32_t, kTimelines> issued{};
  for (uint32_t timeline = 1; timeline < kTimelines; ++timeline) {
    issued[timeline] = context_->issued(timeline);
  }
  co_await waitForIssued(issued);
  while (freeing_) {
    co_await device_.retired;
  }

  // Nothing runs now, so everything left goes at once; the Context unmaps and frees its buffers
  // when it is destroyed.
  for (auto *table : {&objects_, &unclaimed_}) {
    for (auto &[id, object] : *table) {
      free(*object);
    }
    table->clear();
  }
  if (responsePages_.valid()) {
    shared_ = nullptr;
    responseMapping_ = {};
    responsePages_.revoke();
  }
  co_return true;
}

void NativeContext::remember(Change change, uint32_t resourceId, uint64_t address, uint64_t size) {
  bool inFlight = false;
  for (uint32_t timeline = 1; timeline < kTimelines; ++timeline) {
    inFlight = inFlight || !reached(context_->finished(timeline), context_->issued(timeline));
  }
  remembered_[changes_++ % kRemembered] = {
      std::chrono::steady_clock::now(), change, inFlight, resourceId, address, size};
}

void NativeContext::reportFault(uint64_t address) const {
  auto page = address & ~uint64_t{PageTables::kPageSize - 1};
  base::logError(
      "  The entry for %llx is %016llx; the address is %s.", static_cast<unsigned long long>(page),
      static_cast<unsigned long long>(context_->entry(page)), context_->describe(page).c_str());

  static constexpr const char *kChanges[] = {"mapped", "map refused", "unmapped", "unmap refused",
                                             "released"};
  auto now = std::chrono::steady_clock::now();
  auto first = changes_ > kRemembered ? changes_ - kRemembered : 0;
  size_t touched = 0;
  for (size_t index = first; index < changes_; ++index) {
    const auto &change = remembered_[index % kRemembered];
    // The changes that covered the page, and the last few whatever they covered.
    auto covers = (page >= change.address) && (page - change.address < change.size);
    if (!covers && (changes_ - index > 8)) {
      continue;
    }
    touched += covers;
    auto ago = std::chrono::duration_cast<std::chrono::microseconds>(now - change.when).count();
    base::logError("  %s%s resource %u at %llx-%llx, %lld us before the report%s.",
                   covers ? "Covering it: " : "", kChanges[static_cast<size_t>(change.change)],
                   change.resourceId, static_cast<unsigned long long>(change.address),
                   static_cast<unsigned long long>(change.address + change.size),
                   static_cast<long long>(ago),
                   change.inFlight ? ", with submissions in flight" : "");
  }
  if (!touched) {
    base::logError("  None of the last %zu changes to the address space covered it.",
                   std::min(changes_, kRemembered));
  }
}

void NativeContext::fault(uint64_t address, uint32_t status, uint32_t hub) {
  if (!lost_) {
    reportFault(address);
  }
  fault_ = {address, status, hub};
  lose();
}

void NativeContext::lose() {
  if (lost_) {
    return;
  }
  lost_ = true;
  context_->lose();
  reportAsyncError();
  device_.retired.notify();
}
} // namespace desktop::amdgpu
