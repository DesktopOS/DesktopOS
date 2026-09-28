/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU contexts
 *   Desktop Drivers
 **********************************************************/
#include "context.h"

#include <algorithm>
#include <base/process.h>
#include <cstring>
#include <exception>

namespace desktop::amdgpu {
namespace {

constexpr uint32_t kProcessVmids = 16;

uint64_t alignUp(uint64_t value, uint64_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace

std::optional<uint32_t> VmidPool::take() {
  for (uint32_t vmid = 1; vmid < kProcessVmids; ++vmid) {
    if (!(used_ & (1u << vmid))) {
      used_ |= 1u << vmid;
      return vmid;
    }
  }
  return std::nullopt;
}

void VmidPool::give(uint32_t vmid) { used_ &= ~(1u << vmid); }

Context::Context(MemoryHub &hub, CarveOutHeap &heap, VmidPool &vmids, const Limits &limits)
    : hub_(hub), heap_(heap), vmids_(vmids), limits_(limits), tables_(heap) {}

std::unique_ptr<Context> Context::create(MemoryHub &hub, CarveOutHeap &heap, VmidPool &vmids,
                                         const Limits &limits, const char *&reason) {
  std::unique_ptr<Context> context(new Context(hub, heap, vmids, limits));
  if (!context->tables_.valid()) {
    reason = "the frame buffer heap has no page for its root table";
    return nullptr;
  }
  auto vmid = vmids.take();
  if (!vmid) {
    reason = "every VMID is in use";
    return nullptr;
  }

  context->vmid_ = *vmid;
  hub.enableContext(context->vmid_, context->tables_.root());
  if (!context->flush()) {
    reason = "the hub did not acknowledge the VMID's flush";
    return nullptr;
  }
  return context;
}

Context::~Context() {
  if (vmid_) {
    hub_.disableContext(vmid_);
    (void)hub_.flush(vmid_);
    vmids_.give(vmid_);
  }
  for (auto &buffer : buffers_) {
    if (buffer.heap_ == Buffer::Heap::kVram) {
      heap_.free(buffer.vram_);
    }
  }
}

Buffer *Context::allocate(Buffer::Heap heap, size_t size) {
  if (!size) {
    return nullptr;
  }
  size = alignUp(size, PageTables::kPageSize);
  auto &used = (heap == Buffer::Heap::kVram) ? vramUsed_ : gttUsed_;
  auto limit = (heap == Buffer::Heap::kVram) ? limits_.vram : limits_.gtt;
  if ((size > limit) || (used > limit - size)) {
    return nullptr;
  }

  Buffer buffer;
  buffer.heap_ = heap;
  buffer.size_ = size;
  if (heap == Buffer::Heap::kVram) {
    auto range = heap_.allocate(size);
    if (!range) {
      return nullptr;
    }
    memset(const_cast<uint8_t *>(range->cpu), 0, size);
    publish();
    buffer.vram_ = *range;
    buffer.cpu_ = range->cpu;
  } else {
    // Scatter pages are resident at fixed addresses for their lifetime, and come zeroed.
    try {
      std::vector<uintptr_t> addresses(size / PageTables::kPageSize);
      buffer.pages_ =
          base::PagesetRef::createScatter(base::systemHandle(), size, 0, addresses.data());
      buffer.frames_.assign(addresses.begin(), addresses.end());
      buffer.mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
      buffer.cpu_ = reinterpret_cast<volatile uint8_t *>(
          buffer.mapping_.map(buffer.pages_, size, MemoryPermissions::kReadWrite,
                              MemoryCache::kWriteBack, 0, buffer.mapping_.start()));
    } catch (const std::exception &) {
      return nullptr;
    }
  }

  used += size;
  buffers_.push_back(std::move(buffer));
  return &buffers_.back();
}

void Context::release(Buffer *buffer) {
  std::vector<Mapping> gone;
  for (const auto &mapping : mappings_) {
    if (mapping.buffer == buffer) {
      gone.push_back(mapping);
    }
  }
  for (const auto &mapping : gone) {
    unmap(mapping.address, mapping.size);
  }
  // The GPU must not reach the memory through a stale translation once it is reused.
  if (!gone.empty()) {
    (void)flush();
  }

  auto found = std::find_if(buffers_.begin(), buffers_.end(),
                            [buffer](const Buffer &candidate) { return &candidate == buffer; });
  if (found == buffers_.end()) {
    return;
  }
  if (found->heap_ == Buffer::Heap::kVram) {
    heap_.free(found->vram_);
    vramUsed_ -= found->size_;
  } else {
    gttUsed_ -= found->size_;
  }
  buffers_.erase(found);
}

bool Context::map(uint64_t address, const Buffer &buffer, uint64_t offset, uint64_t size,
                  uint64_t flags) {
  constexpr auto kPage = PageTables::kPageSize;
  if ((address % kPage) || (offset % kPage) || (size % kPage) || !size || (offset > buffer.size_) ||
      (size > buffer.size_ - offset)) {
    return false;
  }

  bool mapped = false;
  if (buffer.heap_ == Buffer::Heap::kVram) {
    auto pages = buffer.vram_;
    pages.physical += offset;
    pages.size = size;
    mapped = tables_.map(address, pages, flags ? flags : PageTables::kReadWrite);
  } else {
    mapped = tables_.map(
        address, std::span<const uint64_t>(buffer.frames_).subspan(offset / kPage, size / kPage),
        flags ? flags : PageTables::kSystemReadWrite);
  }
  if (mapped) {
    mappings_.push_back({address, size, &buffer});
  }
  return mapped;
}

void Context::unmap(uint64_t address, uint64_t size) {
  tables_.unmap(address, size);
  std::erase_if(mappings_, [&](const Mapping &mapping) {
    return (mapping.address >= address) && (mapping.address + mapping.size <= address + size);
  });
}

bool Context::flush() { return hub_.flush(vmid_); }
} // namespace desktop::amdgpu
